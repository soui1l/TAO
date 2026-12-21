// Clip bot (Settings > Discord): the user's own Discord bot, run by the recorder while it's on. ",p clutch" in a server
// (or a DM with the bot), or "/p clutch" anywhere the app is added (servers, DMs, group chats), posts that clip.
// It posts the clips on this PC, so only the people whose PC this is can use it: the Discord accounts signed in to the
// Discord app here, and the bot's owner. Anyone else is told to get tao for their own clips.
// Gateway (WebSocket) and REST over WinHTTP, both built into Windows. Clips over Discord's upload limit are shrunk by a
// short-lived "TAO.exe --shrink" process, so the recorder never loads video decoders.
#include "common.h"
#include "editor.h"
#include "library.h"
#include <winhttp.h>
#include <wincrypt.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <shlwapi.h>
#include <ctime>
#include <algorithm>
#include <cstring>
#include <cwctype>
#include <map>
#include <random>

HRESULT SaveImage(const std::wstring& path, const uint8_t* bgra, UINT w, UINT h, UINT stride, bool jpeg, UINT max_w);   // src/image.cpp

namespace {
// ---------------------------------------------------------------- text helpers
std::string U8(const std::wstring& w) {
    std::string s(WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), (int)s.size(), nullptr, nullptr);
    return s;
}
std::wstring W(const std::string& s) {
    std::wstring w(MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), (int)w.size());
    return w;
}
std::wstring Low(std::wstring s) { for (auto& c : s) c = towlower(c); return s; }
std::wstring Trim(std::wstring s) { s.erase(0, s.find_first_not_of(L" \t\r\n")); s.erase(s.find_last_not_of(L" \t\r\n") + 1); return s; }
std::string Js(const std::string& u8) {   // quoted JSON string
    std::string o = "\"";
    for (unsigned char c : u8) {
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
        else if (c < 0x20) { char b[8]; snprintf(b, 8, "\\u%04x", c); o += b; }
        else o += (char)c;
    }
    return o + "\"";
}
std::string Jw(const std::wstring& w) { return Js(U8(w)); }
std::wstring Md(const std::wstring& s) {   // Discord markdown: clip names show as typed
    std::wstring o;
    for (wchar_t c : s) { if (wcschr(L"*_~`|>\\", c)) o += L'\\'; o += c; }
    return o;
}
std::wstring N(double x) { return std::to_wstring((long long)x); }
std::wstring F(double x, int digits) { wchar_t b[32]; swprintf(b, 32, L"%.*f", digits, x); return b; }
std::string Url(const std::wstring& w) {   // percent-encoded, for a path or a query
    std::string o;
    for (unsigned char ch : U8(w)) { if (isalnum(ch) || (ch && strchr("-_.~", ch))) o += (char)ch; else { char b[4]; snprintf(b, 4, "%%%02X", ch); o += b; } }
    return o;
}
std::wstring TempFile(const wchar_t* ext) { wchar_t t[MAX_PATH]; GetTempPathW(MAX_PATH, t); return std::wstring(t) + L"tao-bot-" + std::to_wstring(GetTickCount64()) + ext; }
uint64_t FileSize(const std::wstring& p) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    return GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a) ? ((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow : 0;
}

// ---------------------------------------------------------------- JSON (just what Discord sends)
struct J {
    enum T { Null, Bool, Num, Str, Arr, Obj } t = Null;
    std::string s; double n = 0; bool b = false;
    std::vector<J> a;
    std::vector<std::pair<std::string, J>> o;
    static const J& None() { static J z; return z; }
    const J& operator[](const char* k) const { for (auto& kv : o) if (kv.first == k) return kv.second; return None(); }
};
struct Parser {
    const char *p, *e;   // the text is a std::string, so *e is a '\0'
    bool lean = false;   // leave out "rounds" and "kills": most of a Valorant match, never shown
    void Skip() {        // one whole object or array, unread
        for (int depth = 0; p < e;) {
            char ch = *p++;
            if (ch == '"') { while (p < e && *p != '"') p += *p == '\\' ? 2 : 1; p++; }
            else if (ch == '{' || ch == '[') depth++;
            else if ((ch == '}' || ch == ']') && --depth == 0) return;
        }
        p = e;
    }
    void Ws() { while (p < e && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++; }
    bool Lit(const char* w) { size_t n = strlen(w); if ((size_t)(e - p) >= n && !memcmp(p, w, n)) { p += n; return true; } return false; }
    unsigned Hex4() { unsigned v = 0; for (int i = 0; i < 4 && p < e; i++, p++) v = v * 16 + (*p <= '9' ? *p - '0' : (*p | 32) - 'a' + 10); return v; }
    std::string Str() {
        std::string o; p++;
        while (p < e && *p != '"') {
            if (*p != '\\') { o += *p++; continue; }
            if (++p >= e) break;
            char c = *p++;
            if (c == 'n') o += '\n'; else if (c == 't') o += '\t'; else if (c == 'r') o += '\r'; else if (c == 'b') o += '\b'; else if (c == 'f') o += '\f';
            else if (c != 'u') o += c;
            else {
                unsigned u = Hex4();
                if (u >= 0xD800 && u < 0xDC00 && e - p >= 6 && p[0] == '\\' && p[1] == 'u') { p += 2; u = 0x10000 + ((u - 0xD800) << 10) + (Hex4() - 0xDC00); }
                if (u < 0x80) o += (char)u;
                else if (u < 0x800) { o += (char)(0xC0 | u >> 6); o += (char)(0x80 | (u & 63)); }
                else if (u < 0x10000) { o += (char)(0xE0 | u >> 12); o += (char)(0x80 | (u >> 6 & 63)); o += (char)(0x80 | (u & 63)); }
                else { o += (char)(0xF0 | u >> 18); o += (char)(0x80 | (u >> 12 & 63)); o += (char)(0x80 | (u >> 6 & 63)); o += (char)(0x80 | (u & 63)); }
            }
        }
        p++;
        return o;
    }
    J Val(int depth = 0) {
        J v; Ws();
        if (p >= e || depth > 64) return v;
        if (*p == '{') {
            v.t = J::Obj; p++; Ws();
            while (p < e && *p == '"') {
                std::string k = Str(); Ws(); if (*p == ':') p++; Ws();
                if (lean && (*p == '[' || *p == '{') && (k == "rounds" || k == "kills")) Skip(); else v.o.emplace_back(k, Val(depth + 1));
                Ws(); if (*p == ',') p++; Ws();
            }
            p++;
        } else if (*p == '[') {
            v.t = J::Arr; p++; Ws();
            while (p < e && *p != ']') { const char* at = p; v.a.push_back(Val(depth + 1)); Ws(); if (*p == ',') p++; Ws(); if (p == at) break; }
            p++;
        } else if (*p == '"') { v.t = J::Str; v.s = Str(); }
        else if (Lit("true")) { v.t = J::Bool; v.b = true; }
        else if (Lit("false")) v.t = J::Bool;
        else if (Lit("null")) {}
        else { char* end; v.n = strtod(p, &end); v.t = J::Num; p = end > p ? end : p + 1; }
        return v;
    }
};
J ParseJson(const std::string& s, bool lean = false) { Parser ps{s.data(), s.data() + s.size(), lean}; return ps.Val(); }

// ---------------------------------------------------------------- the clips, fresh from disk
struct Clip { std::wstring path, name, game; int64_t mtime = 0; uint64_t size = 0; double dur = 0; bool fav = false; };

std::wstring GameOf(const std::wstring& name) {   // "Roblox 3" -> "Roblox" (tao's names)
    size_t sp = name.find_last_of(L' ');
    if (sp == std::wstring::npos || sp + 1 >= name.size()) return L"";
    for (size_t i = sp + 1; i < name.size(); i++) if (!iswdigit(name[i])) return L"";
    return name.substr(0, sp);
}

// The clips folder as it is right now (a clip renamed or edited in the window counts at once), with favorites,
// games and lengths from the library. Newest first.
std::vector<Clip> Clips() {
    std::map<std::wstring, ClipInfo> lib;
    for (auto& c : Library::Get().All()) lib[Low(c.path)] = c;
    std::vector<Clip> v;
    std::function<void(const std::wstring&, int)> walk = [&](const std::wstring& dir, int depth) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            std::wstring n = fd.cFileName, p = dir + L"\\" + n;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (n != L"." && n != L".." && depth < 3) walk(p, depth + 1); continue; }
            bool img; if (!IsMediaFile(p, &img) || img) continue;
            Clip c; c.path = p; c.name = n.substr(0, n.find_last_of(L'.'));
            c.mtime = ((int64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
            c.size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            auto it = lib.find(Low(p));
            if (it != lib.end()) { c.game = it->second.game; c.fav = it->second.fav; c.dur = it->second.duration; }
            if (c.game.empty()) c.game = GameOf(c.name);
            v.push_back(c);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    };
    if (!Library::Get().clips_root.empty()) walk(Library::Get().clips_root, 0);
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.mtime > b.mtime; });
    return v;
}

std::wstring Dur(double s) { wchar_t b[16]; swprintf(b, 16, L"%d:%02d", (int)s / 60, (int)s % 60); return b; }
std::wstring When(int64_t ft) {
    FILETIME f{(DWORD)ft, (DWORD)(ft >> 32)}, lf; SYSTEMTIME t, now; FileTimeToLocalFileTime(&f, &lf); FileTimeToSystemTime(&lf, &t); GetLocalTime(&now);
    static const wchar_t* mon[] = {L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun", L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec"};
    wchar_t b[32];
    if (t.wYear == now.wYear && t.wMonth == now.wMonth && t.wDay == now.wDay) swprintf(b, 32, L"today %02d:%02d", t.wHour, t.wMinute);
    else swprintf(b, 32, L"%ls %d", mon[(t.wMonth + 11) % 12], t.wDay);
    return b;
}

// ---------------------------------------------------------------- status (Settings > Discord shows it)
std::mutex g_sm;
std::wstring g_status = L"Off";
void SetStatus(const std::wstring& s) { std::lock_guard<std::mutex> l(g_sm); g_status = s; }

std::string Unprotect(const std::wstring& blob) {
    if (blob.rfind(L"dpapi:", 0) != 0) return "";
    DWORD n = 0;
    std::wstring b64 = blob.substr(6);
    if (!CryptStringToBinaryW(b64.c_str(), 0, CRYPT_STRING_BASE64, nullptr, &n, nullptr, nullptr)) return "";
    std::vector<BYTE> raw(n);
    if (!CryptStringToBinaryW(b64.c_str(), 0, CRYPT_STRING_BASE64, raw.data(), &n, nullptr, nullptr)) return "";
    DATA_BLOB in{n, raw.data()}, out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return "";
    std::string t((char*)out.pbData, out.cbData);
    SecureZeroMemory(out.pbData, out.cbData); LocalFree(out.pbData);
    return t;
}

// ---------------------------------------------------------------- one run of the bot (a new one when the token changes)
constexpr const char* kBoundary = "taoClipBot9f3a7c2e";
const wchar_t* kNames[] = {L"p", L"list", L"game", L"fav", L"val", L"roblox", L"music", L"cmds"};

struct Bot {
    std::string token, app, me, owner;
    std::atomic<bool> stop{false}, content{true};
    std::mutex m;                 // ws, owner, lists
    std::condition_variable cv;   // wakes waits when stopping
    HINTERNET ses = nullptr, ws = nullptr;
    std::map<std::string, std::vector<std::wstring>> lists;   // user -> the clips of their last list, for ",p 3"
    std::atomic<double> limit{20e6};   // Discord's upload limit here (learned: drops to 10 MB if Discord says it's smaller)

    void Status(const std::wstring& s) { if (!stop) SetStatus(s); }
    void Wait(int ms) { std::unique_lock<std::mutex> l(m); cv.wait_for(l, std::chrono::milliseconds(ms), [&] { return stop.load(); }); }
    void Stop() { std::lock_guard<std::mutex> l(m); stop = true; if (ws) { WinHttpCloseHandle(ws); ws = nullptr; } cv.notify_all(); }
    bool Allowed(const std::string& user) {
        if (user.empty()) return false;
        { std::lock_guard<std::mutex> l(m); if (user == owner) return true; }
        auto mine = DiscordLocalUsers();
        static std::atomic<int64_t> probed{0};
        if (std::find(mine.begin(), mine.end(), user) == mine.end() && GetTickCount64() - probed > 30000) {   // maybe they just signed in here
            probed = GetTickCount64();
            if (DiscordProbeUser()) mine = DiscordLocalUsers();
        }
        return std::find(mine.begin(), mine.end(), user) != mine.end();
    }
    bool Send(const std::string& msg) {
        std::lock_guard<std::mutex> l(m);
        return ws && WinHttpWebSocketSend(ws, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE, (PVOID)msg.data(), (DWORD)msg.size()) == NO_ERROR;
    }

    // One HTTPS call to discord.com/api. A file is streamed between head and tail (multipart), never held in memory.
    int Rest(const char* method, const std::string& path, const std::string& body, std::string* out = nullptr,
             const std::wstring& file = L"", const std::string& tail = "") {
        for (int attempt = 0; attempt < 2; attempt++) {
            int code = 0; std::string resp;
            HINTERNET c = WinHttpConnect(ses, L"discord.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
            HINTERNET r = c ? WinHttpOpenRequest(c, W(method).c_str(), W("/api/v10" + path).c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
            HANDLE f = file.empty() ? INVALID_HANDLE_VALUE : CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (r && (file.empty() || f != INVALID_HANDLE_VALUE)) {
                WinHttpSetTimeouts(r, 15000, 15000, 120000, 120000);
                std::wstring hdr = W("Authorization: Bot " + token + "\r\nContent-Type: ") +
                                   (file.empty() ? L"application/json" : W(std::string("multipart/form-data; boundary=") + kBoundary)) + L"\r\n";
                uint64_t fsz = file.empty() ? 0 : FileSize(file);
                DWORD total = (DWORD)(body.size() + fsz + tail.size()), n = 0;
                bool ok = WinHttpSendRequest(r, hdr.c_str(), (DWORD)-1, WINHTTP_NO_REQUEST_DATA, 0, total, 0) &&
                          (body.empty() || WinHttpWriteData(r, body.data(), (DWORD)body.size(), &n));
                if (ok && f != INVALID_HANDLE_VALUE) {
                    std::vector<char> buf(256 << 10);
                    for (DWORD got; ok && ReadFile(f, buf.data(), (DWORD)buf.size(), &got, nullptr) && got && !stop;) ok = WinHttpWriteData(r, buf.data(), got, &n);
                }
                ok = ok && (tail.empty() || WinHttpWriteData(r, tail.data(), (DWORD)tail.size(), &n)) && WinHttpReceiveResponse(r, nullptr);
                DWORD st = 0, sl = sizeof st;
                if (ok && WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &st, &sl, WINHTTP_NO_HEADER_INDEX)) code = (int)st;
                char rb[4096];
                for (DWORD got = 0; ok && WinHttpReadData(r, rb, sizeof rb, &got) && got && resp.size() < (1 << 20);) resp.append(rb, got);
            }
            if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
            if (r) WinHttpCloseHandle(r);
            if (c) WinHttpCloseHandle(c);
            if (code == 429 && attempt == 0) { double s = ParseJson(resp)["retry_after"].n; Wait((int)(std::clamp(s, 0.2, 30.0) * 1000)); continue; }
            if (code >= 400) Log("bot: %s %s -> %d %s", method, path.substr(0, path.find('/', 1)).c_str(), code, resp.substr(0, 200).c_str());
            if (out) *out = resp;
            return code;
        }
        return 0;
    }

    // A GET (or a POST of JSON) to another site: Valorant stats, Roblox, songs. to_file: the answer goes there.
    int Web(const std::string& url, std::string* out, const std::string& hdr = "", const std::string& body = "", const std::wstring& to_file = L"") {
        if (out) out->clear();
        size_t h = url.find('/', 8);
        if (url.rfind("https://", 0) != 0 || h == std::string::npos) return 0;
        int code = 0;
        HINTERNET c = WinHttpConnect(ses, W(url.substr(8, h - 8)).c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
        HINTERNET r = c ? WinHttpOpenRequest(c, body.empty() ? L"GET" : L"POST", W(url.substr(h)).c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
        FILE* f = to_file.empty() ? nullptr : _wfopen(to_file.c_str(), L"wb");
        if (r && (to_file.empty() || f)) {
            WinHttpSetTimeouts(r, 10000, 10000, 30000, 30000);
            DWORD dec = WINHTTP_DECOMPRESSION_FLAG_ALL, st = 0, sl = sizeof st;
            WinHttpSetOption(r, WINHTTP_OPTION_DECOMPRESSION, &dec, sizeof dec);   // Valorant matches come about 10x smaller
            std::wstring hd = W(hdr + (body.empty() ? "" : "Content-Type: application/json\r\n"));
            if (WinHttpSendRequest(r, hd.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hd.c_str(), hd.empty() ? 0 : (DWORD)-1, (LPVOID)body.data(), (DWORD)body.size(), (DWORD)body.size(), 0) &&
                WinHttpReceiveResponse(r, nullptr) &&
                WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &st, &sl, WINHTTP_NO_HEADER_INDEX)) {
                code = (int)st;
                char buf[16384]; size_t total = 0;
                for (DWORD got = 0; !stop && WinHttpReadData(r, buf, sizeof buf, &got) && got && (total += got) < (32u << 20);) { if (f) fwrite(buf, 1, got, f); else if (out) out->append(buf, got); }
            }
        }
        if (f) fclose(f);
        if (r) WinHttpCloseHandle(r);
        if (c) WinHttpCloseHandle(c);
        if (code >= 400) Log("bot: %s -> %d", url.substr(0, h).c_str(), code);   // host only: never the key
        return code;
    }

    // A copy of a clip that fits under `bytes`, made by its own short-lived process (one at a time: the game comes first).
    bool Shrink(const std::wstring& in, const std::wstring& out, double bytes) {
        static std::mutex one; std::lock_guard<std::mutex> l(one);
        wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --shrink \"" + in + L"\" \"" + out + L"\" " + std::to_wstring((long long)bytes);
        STARTUPINFOW si{sizeof si}; PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, BELOW_NORMAL_PRIORITY_CLASS, nullptr, nullptr, &si, &pi)) return false;
        DWORD rc = 1;
        if (WaitForSingleObject(pi.hProcess, 300000) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &rc); else TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
        return rc == 0 && FileSize(out) > 0;
    }

    // Post a clip (shrunk first if it's over the limit). json: the message so far, without its closing brace.
    bool Upload(const char* method, const std::string& path, const std::string& json, const Clip& clip, std::wstring* err) {
        for (int pass = 0; pass < 2 && !stop; pass++) {
            std::wstring file = clip.path, tmp;
            if (FileSize(file) > limit) {
                wchar_t t[MAX_PATH]; GetTempPathW(MAX_PATH, t);
                tmp = std::wstring(t) + L"tao-bot-" + std::to_wstring(GetTickCount64()) + L".mp4";
                if (!Shrink(file, tmp, limit * 0.95)) { DeleteFileW(tmp.c_str()); *err = L"couldn't make it small enough for Discord"; return false; }
                file = tmp;
            }
            std::wstring safe = clip.name;
            for (auto& c : safe) if (c < 32 || c == L'"' || c == L'\\') c = L'_';
            std::wstring ext = Low(clip.path.substr(clip.path.find_last_of(L'.') + 1));
            if (ext != L"mp3" && ext != L"png") ext = L"mp4";   // a song preview, a match card, else a clip (shrunk copies are mp4 too)
            std::string fname = Js(U8(safe + L"." + ext));
            std::string head = std::string("--") + kBoundary + "\r\nContent-Disposition: form-data; name=\"payload_json\"\r\nContent-Type: application/json\r\n\r\n" +
                               json + ",\"attachments\":[{\"id\":0,\"filename\":" + fname + "}]}\r\n--" + kBoundary +
                               "\r\nContent-Disposition: form-data; name=\"files[0]\"; filename=" + fname + "\r\nContent-Type: " + (ext == L"mp3" ? "audio/mpeg" : ext == L"png" ? "image/png" : "video/mp4") + "\r\n\r\n";
            std::string resp;
            uint64_t sent = FileSize(file);
            int code = Rest(method, path, head, &resp, file, std::string("\r\n--") + kBoundary + "--\r\n");
            if (!tmp.empty()) DeleteFileW(tmp.c_str());
            if (code >= 200 && code < 300) { Log("bot: posted %ls (%.1f MB)", clip.name.c_str(), sent / 1e6); return true; }
            if ((code == 413 || resp.find("40005") != std::string::npos) && limit > 11e6) { limit = 10e6; continue; }   // a smaller limit here
            *err = code ? L"Discord answered " + std::to_wstring(code) : L"no connection to Discord";
            return false;
        }
        if (err->empty()) *err = L"it's still too big for Discord";
        return false;
    }
};

// ---------------------------------------------------------------- replies: every answer is an embed (a card)
struct Embed { std::wstring author, icon, title, url, desc, thumb, image, footer; std::vector<std::pair<std::wstring, std::wstring>> fields; };
std::string EmbedJson(const Embed& e) {   // within Discord's limits (256 / 4096 / 1024 characters)
    auto cut = [](const std::wstring& s, size_t n) { return Jw(s.size() > n ? s.substr(0, n - 1) + L"\u2026" : s); };
    std::string o;
    auto put = [&](const char* k, const std::string& v) { o += (o.empty() ? "\"" : ",\"") + std::string(k) + "\":" + v; };
    if (!e.author.empty()) put("author", "{\"name\":" + cut(e.author, 256) + (e.icon.empty() ? "" : ",\"icon_url\":" + Jw(e.icon)) + "}");
    if (!e.title.empty()) put("title", cut(e.title, 256));
    if (!e.url.empty()) put("url", Jw(e.url));
    if (!e.desc.empty()) put("description", cut(e.desc, 4096));
    if (!e.thumb.empty()) put("thumbnail", "{\"url\":" + Jw(e.thumb) + "}");
    if (!e.image.empty()) put("image", "{\"url\":" + Jw(e.image) + "}");
    if (!e.footer.empty()) put("footer", "{\"text\":" + cut(e.footer, 2048) + "}");
    std::string f;
    for (auto& [n, v] : e.fields) f += (f.empty() ? "{\"name\":" : ",{\"name\":") + cut(n, 256) + ",\"value\":" + cut(v.empty() ? L"\u2013" : v, 1024) + ",\"inline\":true}";
    if (!f.empty()) put("fields", "[" + f + "]");
    return "{" + o + "}";
}
std::string Msg(const Embed& e) { return "{\"embeds\":[" + EmbedJson(e) + "],\"allowed_mentions\":{\"parse\":[]}"; }   // without its closing brace
std::string Oops(const std::wstring& t) { Embed e; e.desc = t; return Msg(e) + "}"; }

struct Reply { Embed e; Clip clip; bool priv = false, temp = false; };   // clip.path set: post that file (temp: delete it after); priv: only the asker sees it (/ commands)
Reply Say(const std::wstring& t) { Reply r; r.e.desc = t; r.priv = true; return r; }
std::wstring Failed(const wchar_t* what, int code) { return L"Couldn't reach " + std::wstring(what) + (code ? L" (it answered " + N(code) + L")." : std::wstring(L".")); }

// ---------------------------------------------------------------- Valorant (HenrikDev's API: a free key, pasted in Settings), Roblox, songs
std::wstring g_valkey;   // the Valorant key, DPAPI-encrypted (under g_sm)
struct ValStats { int games = 0, wins = 0, losses = 0, k = 0, d = 0, a = 0, score = 0, rounds = 0, dmg = 0, hs = 0, shots = 0; std::map<std::wstring, int> agents; };

// One match, one line (green square "13-6 Bind, Reyna, 17/8/3, 232 ACS, 32% HS, 2 hours ago"), counted into st.
std::wstring ValLine(const J& m, const std::string& puuid, ValStats& st) {
    const J* me = nullptr;
    for (auto& p : m["players"]["all_players"].a) if (p["puuid"].s == puuid) me = &p;
    if (!me) return L"";
    const J &meta = m["metadata"], &s = (*me)["stats"];
    std::string team = (*me)["team"].s;
    for (auto& ch : team) ch = (char)tolower((unsigned char)ch);
    const J& t = m["teams"][team.c_str()];   // not there in deathmatch
    int rounds = std::max(1, (int)meta["rounds_played"].n), shots = (int)(s["headshots"].n + s["bodyshots"].n + s["legshots"].n);
    std::wstring agent = W((*me)["character"].s), mode = W(meta["mode"].s), res = L"\u2b1c ";
    if (t.t == J::Obj) {
        int won = (int)t["rounds_won"].n, lost = (int)t["rounds_lost"].n;
        res = (won == lost ? L"\u2b1c **" : won > lost ? L"\U0001F7E9 **" : L"\U0001F7E5 **") + N(won) + L"\u2013" + N(lost) + L"** ";
        if (won != lost) (won > lost ? st.wins : st.losses)++;
    }
    st.games++; st.k += (int)s["kills"].n; st.d += (int)s["deaths"].n; st.a += (int)s["assists"].n; st.score += (int)s["score"].n; st.rounds += rounds;
    st.dmg += (int)(*me)["damage_made"].n; st.hs += (int)s["headshots"].n; st.shots += shots; st.agents[agent]++;
    return res + W(meta["map"].s) + (mode.empty() || mode == L"Competitive" ? L"" : L" \u00b7 " + mode) + L" \u00b7 " + agent + L" \u00b7 **" + N(s["kills"].n) + L"/" +
           N(s["deaths"].n) + L"/" + N(s["assists"].n) + L"** \u00b7 " + N(s["score"].n / rounds) + L" ACS \u00b7 " + N(shots ? s["headshots"].n * 100 / shots : 0) +
           L"% HS \u00b7 <t:" + N(meta["game_start"].n) + L":R>";
}

// Pictures for the match card (agents, ranks, map banners, the map list): kept for next time, they're small.
std::string Pic(Bot& b, const std::string& url) {
    static std::mutex m; static std::map<std::string, std::string> keep;
    { std::lock_guard<std::mutex> l(m); auto it = keep.find(url); if (it != keep.end()) return it->second; }
    std::string out;
    if (url.empty() || b.Web(url, &out) != 200) return "";
    std::lock_guard<std::mutex> l(m);
    if (out.size() < 300000 && keep.size() < 100) keep[url] = out;
    return out;
}

// ",val match": the match as a picture like the game's scoreboard (map banner, result, both teams by ACS), saved as a
// PNG. *summary: the same in two lines of text for the embed. False: no picture (the summary may still be there).
bool MatchCard(Bot& b, const J& m, const std::string& puuid, const std::wstring& png, std::wstring* summary) {
    struct P { std::wstring name, tag, agent, sub; std::string team, icon, rank; double acs, k, d, a, adr, hs; bool me; };
    const J& meta = m["metadata"];
    double rounds = std::max(1.0, meta["rounds_played"].n), len = meta["game_length"].n;
    if (len > 20000) len /= 1000;   // milliseconds in some answers
    std::vector<P> all;
    std::string myteam;
    for (auto& p : m["players"]["all_players"].a) {
        const J& s = p["stats"];
        double shots = s["headshots"].n + s["bodyshots"].n + s["legshots"].n;
        int tier = (int)p["currenttier"].n;
        std::wstring agent = W(p["character"].s), rank = W(p["currenttier_patched"].s);
        all.push_back({W(p["name"].s), L"#" + W(p["tag"].s), agent, agent + (rank.empty() ? L"" : L" \u00b7 " + rank), p["team"].s, p["assets"]["agent"]["small"].s,
                       tier >= 3 ? "https://media.valorant-api.com/competitivetiers/03621f52-342b-cf4e-4f86-9350a49c6d04/" + std::to_string(tier) + "/smallicon.png" : "",
                       s["score"].n / rounds, s["kills"].n, s["deaths"].n, s["assists"].n, p["damage_made"].n / rounds, shots ? s["headshots"].n * 100 / shots : 0, p["puuid"].s == puuid});
        if (all.back().me) myteam = p["team"].s;
    }
    if (myteam.empty()) return false;
    std::stable_sort(all.begin(), all.end(), [](auto& x, auto& y) { return x.acs > y.acs; });
    std::string lt = myteam;
    for (auto& ch : lt) ch = (char)tolower((unsigned char)ch);
    const J& mine = m["teams"][lt.c_str()];
    bool teams = mine.t == J::Obj;   // not in deathmatch
    int won = (int)mine["rounds_won"].n, lost = (int)mine["rounds_lost"].n;
    std::wstring result = !teams ? W(meta["mode"].s) : won > lost ? L"Victory" : won < lost ? L"Defeat" : L"Draw", score = N(won) + L" \u2013 " + N(lost);
    std::vector<P> side[2];
    size_t place = 0;
    for (size_t i = 0; i < all.size(); i++) {
        if (all[i].me) place = i + 1;
        auto& v = side[!teams || all[i].team == myteam ? 0 : 1];
        if (v.size() < 10) v.push_back(all[i]);
    }
    const P& me = all[place - 1];
    int64_t ago = std::max<int64_t>(0, _time64(nullptr) - (int64_t)(meta["game_start"].n + len)) / 60;   // minutes since it ended
    std::wstring when = ago < 60 ? N((double)ago) + L"m ago" : ago < 1440 ? N(ago / 60.0) + L"h ago" : N(ago / 1440.0) + L"d ago";
    std::wstring line = W(meta["map"].s) + L" \u00b7 " + W(meta["mode"].s) + L" \u00b7 " + N(len / 60) + L" min";
    *summary = L"**" + result + L"**" + (teams ? L" \u00b7 " + score : L"") + L" \u00b7 " + line + L"\n**" + N(me.k) + L"/" + N(me.d) + L"/" + N(me.a) + L"** on **" + me.agent +
               L"** \u00b7 " + N(me.acs) + L" ACS \u00b7 " + N(me.adr) + L" ADR \u00b7 " + N(me.hs) + L"% HS \u00b7 #" + N((double)place) + L" of " + N((double)all.size());

    const float Wd = 880, cols[] = {486, 586, 668, 743, 820};
    float H = 194;
    for (auto& v : side) if (!v.empty()) H += 44 + v.size() * 57 + 18;
    bool co = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)), ok = false;
    {
        ComPtr<IWICImagingFactory> wic; ComPtr<ID2D1Factory> d2d; ComPtr<IDWriteFactory> dw; ComPtr<IWICBitmap> bmp; ComPtr<ID2D1RenderTarget> rt; ComPtr<ID2D1SolidColorBrush> br;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
            SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf())) &&
            SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)dw.GetAddressOf())) &&
            SUCCEEDED(wic->CreateBitmap((UINT)Wd, (UINT)H, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp)) &&
            SUCCEEDED(d2d->CreateWicBitmapRenderTarget(bmp.Get(), D2D1::RenderTargetProperties(), &rt)) && SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(0xffffff), &br))) {
            auto font = [&](float size, DWRITE_FONT_WEIGHT w) {
                ComPtr<IDWriteTextFormat> f;
                dw->CreateTextFormat(L"Segoe UI", nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f);
                return f;
            };
            auto big = font(44, DWRITE_FONT_WEIGHT_BOLD), huge = font(56, DWRITE_FONT_WEIGHT_BOLD), sub = font(15, DWRITE_FONT_WEIGHT_NORMAL), head = font(19, DWRITE_FONT_WEIGHT_SEMI_BOLD),
                 tiny = font(12, DWRITE_FONT_WEIGHT_NORMAL), label = font(11, DWRITE_FONT_WEIGHT_SEMI_BOLD), name = font(15, DWRITE_FONT_WEIGHT_SEMI_BOLD),
                 stat = font(18, DWRITE_FONT_WEIGHT_SEMI_BOLD), badge = font(10, DWRITE_FONT_WEIGHT_BOLD);
            auto text = [&](const std::wstring& s, const ComPtr<IDWriteTextFormat>& f, float x, float y, UINT32 rgb, float w = 400,
                            DWRITE_TEXT_ALIGNMENT al = DWRITE_TEXT_ALIGNMENT_LEADING) {   // -> its width
                ComPtr<IDWriteTextLayout> l; DWRITE_TEXT_METRICS tm{};
                if (!f || FAILED(dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f.Get(), w, 200, &l))) return 0.f;
                l->SetTextAlignment(al); l->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                br->SetColor(D2D1::ColorF(rgb)); rt->DrawTextLayout({x, y}, l.Get(), br.Get()); l->GetMetrics(&tm);
                return tm.widthIncludingTrailingWhitespace;
            };
            auto pic = [&](const std::string& url, D2D1_RECT_F r, bool cover) {   // cover: crop to fill r
                std::string bytes = Pic(b, url);
                ComPtr<IStream> st; ComPtr<IWICBitmapDecoder> dec; ComPtr<IWICBitmapFrameDecode> fr; ComPtr<IWICFormatConverter> cv; ComPtr<ID2D1Bitmap> bm;
                if (bytes.empty()) return;
                st.Attach(SHCreateMemStream((const BYTE*)bytes.data(), (UINT)bytes.size()));
                if (!st || FAILED(wic->CreateDecoderFromStream(st.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &dec)) || FAILED(dec->GetFrame(0, &fr)) ||
                    FAILED(wic->CreateFormatConverter(&cv)) || FAILED(cv->Initialize(fr.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeMedianCut)) ||
                    FAILED(rt->CreateBitmapFromWicBitmap(cv.Get(), nullptr, &bm))) return;
                D2D1_SIZE_F z = bm->GetSize();
                D2D1_RECT_F src{0, 0, z.width, z.height};
                float ra = (r.right - r.left) / (r.bottom - r.top);
                if (cover && z.width / z.height > ra) { src.left = (z.width - z.height * ra) / 2; src.right = z.width - src.left; }
                else if (cover) { src.top = (z.height - z.width / ra) / 2; src.bottom = z.height - src.top; }
                rt->DrawBitmap(bm.Get(), r, 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, &src);
            };
            rt->BeginDraw();
            rt->Clear(D2D1::ColorF(0x0e0e11));
            std::string banner;   // the map's banner, faded into the background
            J maps = ParseJson(Pic(b, "https://valorant-api.com/v1/maps"));
            for (auto& mp : maps["data"].a) if (_stricmp(mp["displayName"].s.c_str(), meta["map"].s.c_str()) == 0) banner = mp["listViewIcon"].s;
            pic(banner, {0, 0, Wd, 172}, true);
            ComPtr<ID2D1GradientStopCollection> gs; ComPtr<ID2D1LinearGradientBrush> fade;
            D2D1_GRADIENT_STOP stops[] = {{0, D2D1::ColorF(0x0e0e11, 0.5f)}, {1, D2D1::ColorF(0x0e0e11, 0.96f)}};
            if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 2, &gs)) &&
                SUCCEEDED(rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({0, 0}, {0, 172}), gs.Get(), &fade))) rt->FillRectangle({0, 0, Wd, 172}, fade.Get());
            text(result, big, 32, 36, 0xffffff);
            text(line + L" \u00b7 " + when, sub, 34, 104, 0xb8b8c0, 600);
            if (teams) text(score, huge, Wd - 432, 34, 0xffffff, 400, DWRITE_TEXT_ALIGNMENT_TRAILING);
            const wchar_t* labels[] = {L"ACS", L"K / D / A", L"K/D", L"ADR", L"HS%"};
            float y = 194;
            bool mvp = false;
            for (int t = 0; t < 2; t++) {
                if (side[t].empty()) continue;
                br->SetColor(D2D1::ColorF(t ? 0xe5484d : 0xf2f2f2));
                rt->FillRectangle({30, y + 8, 33, y + 30}, br.Get());
                float tw = text(!teams ? L"Players" : t ? L"Enemy team" : L"Your team", head, 44, y + 5, 0xffffff);
                if (teams) text(N(t ? lost : won) + L" rounds", tiny, 54 + tw, y + 12, 0x8a8a94);
                for (int c = 0; c < 5; c++) text(labels[c], label, cols[c] - 50, y + 13, 0x8a8a94, 100, DWRITE_TEXT_ALIGNMENT_CENTER);
                y += 44;
                for (auto& x : side[t]) {
                    br->SetColor(D2D1::ColorF(x.me ? 0x27272d : 0x18181c));
                    rt->FillRoundedRectangle(D2D1::RoundedRect({30, y, Wd - 30, y + 52}, 8, 8), br.Get());
                    if (x.me) { br->SetColor(D2D1::ColorF(0xf2f2f2)); rt->FillRectangle({30, y + 8, 33, y + 44}, br.Get()); }
                    pic(x.icon, {42, y + 7, 80, y + 45}, false);
                    pic(x.rank, {88, y + 15, 110, y + 37}, false);
                    float nx = 120 + text(x.name, name, 120, y + 6, 0xffffff, 260);
                    nx += text(L" " + x.tag, tiny, nx, y + 9, 0x8a8a94, 120);
                    if (!mvp && x.acs == all[0].acs) {   // the top score of the match
                        mvp = true;
                        br->SetColor(D2D1::ColorF(0xffffff));
                        rt->FillRoundedRectangle(D2D1::RoundedRect({nx + 6, y + 10, nx + 40, y + 25}, 3, 3), br.Get());
                        text(L"MVP", badge, nx + 6, y + 10, 0x000000, 34, DWRITE_TEXT_ALIGNMENT_CENTER);
                    }
                    text(x.sub, tiny, 120, y + 28, 0x8a8a94, 300);
                    std::wstring v[] = {N(x.acs), N(x.k) + L" / " + N(x.d) + L" / " + N(x.a), F(x.k / std::max(1.0, x.d), 2), N(x.adr), N(x.hs) + L"%"};
                    for (int c = 0; c < 5; c++) text(v[c], stat, cols[c] - 60, y + 14, 0xf2f2f2, 120, DWRITE_TEXT_ALIGNMENT_CENTER);
                    y += 57;
                }
                y += 18;
            }
            ok = SUCCEEDED(rt->EndDraw());
            WICRect wr{0, 0, (INT)Wd, (INT)H}; ComPtr<IWICBitmapLock> lk; UINT stride = 0, size = 0; BYTE* px = nullptr;
            ok = ok && SUCCEEDED(bmp->Lock(&wr, WICBitmapLockRead, &lk)) && SUCCEEDED(lk->GetStride(&stride)) && SUCCEEDED(lk->GetDataPointer(&size, &px)) &&
                 SUCCEEDED(SaveImage(png, px, (UINT)Wd, (UINT)H, stride, false, 0));
        }
    }
    if (co) CoUninitialize();
    return ok;
}

// ",val name#tag": the last 10 matches. ",val profile name#tag": rank, peak, win rate, KDA and the rest over those matches.
// ",val match name#tag": the last match as a scoreboard picture.
Reply Val(Bot& b, const std::wstring& arg, bool slash) {
    std::wstring name, tag, view;
    if (!BotValId(arg, &name, &tag, &view))
        return Say(slash ? L"Type the Riot ID with its tag, like `/val name#1234`" : L"Type the Riot ID with its tag: `,val name#1234`, `,val profile name#1234` or `,val match name#1234`");
    std::string key;
    { std::lock_guard<std::mutex> l(g_sm); key = Unprotect(g_valkey); }
    if (key.empty()) return Say(L"Valorant stats need a free HenrikDev API key: paste it in tone deaf, Settings > Discord > Clip bot.");
    std::string out, hdr = "Authorization: " + key + "\r\n", id = "/" + Url(name) + "/" + Url(tag), api = "https://api.henrikdev.xyz/valorant";
    int code = b.Web(api + "/v1/account" + id, &out, hdr);
    if (code == 404) return Say(L"No Valorant account called **" + Md(name) + L"#" + Md(tag) + L"**.");
    if (code == 401 || code == 403) return Say(L"The Valorant key doesn't work. Paste a new one in tone deaf (Settings > Discord).");
    if (code == 429) return Say(L"Too many Valorant lookups right now. Try again in a minute.");
    if (code != 200) return Say(Failed(L"the Valorant stats service", code));
    J acc = ParseJson(out), mmr, ms;
    const J& a = acc["data"];
    id = "/" + a["region"].s + id;
    if (b.Web(api + "/v2/mmr" + id, &out, hdr) == 200) mmr = ParseJson(out);
    if (b.Web(api + "/v3/matches" + id + (view == L"match" ? "?size=1" : "?size=10"), &out, hdr) == 200) ms = ParseJson(out, true);   // without rounds and kills: most of the data
    out = std::string();
    const J& cur = mmr["data"]["current_data"];
    std::wstring tier = W(cur["currenttierpatched"].s), rr = tier.empty() || tier == L"Unrated" ? L"" : L" \u00b7 " + N(cur["ranking_in_tier"].n) + L" RR";
    if (tier.empty()) tier = L"Unrated";
    ValStats st;
    std::wstring lines;
    for (auto& m : ms["data"].a) { std::wstring l = ValLine(m, a["puuid"].s, st); if (!l.empty()) lines += l + L"\n"; }
    Reply r;
    r.e.author = W(a["name"].s) + L"#" + W(a["tag"].s) + L" \u00b7 Level " + N(a["account_level"].n);
    r.e.icon = W(a["card"]["small"].s);
    r.e.thumb = W(cur["images"]["small"].s);
    if (view == L"match") {
        std::wstring sum, png = TempFile(L".png");
        bool card = !ms["data"].a.empty() && MatchCard(b, ms["data"].a[0], a["puuid"].s, png, &sum);
        r.e.desc = (sum.empty() ? L"No recent matches." : sum) + L"\nRank **" + tier + L"**" + rr;
        r.e.thumb.clear();   // the picture says it all
        if (card) { r.clip.path = png; r.clip.name = L"match"; r.temp = true; r.e.image = L"attachment://match.png"; }
        else DeleteFileW(png.c_str());
        return r;
    }
    if (view.empty()) {
        r.e.desc = L"Rank **" + tier + L"**" + rr + L"\n\n" + (lines.empty() ? L"No recent matches." : lines);
        r.e.footer = L"Last " + N(st.games) + L" matches";
        return r;
    }
    auto f = [&](const wchar_t* n, const std::wstring& v) { r.e.fields.push_back({n, v}); };
    const J& peak = mmr["data"]["highest_rank"];
    std::wstring region = W(a["region"].s);
    for (auto& ch : region) ch = towupper(ch);
    f(L"Rank", tier + rr);
    f(L"Peak", W(peak["patched_tier"].s) + (peak["season"].s.empty() ? L"" : L" (" + W(peak["season"].s) + L")"));
    f(L"Region", region);
    if (st.games) {
        double g = st.games, rd = st.rounds, d = std::max(1, st.d);
        auto top = std::max_element(st.agents.begin(), st.agents.end(), [](auto& x, auto& y) { return x.second < y.second; });
        f(L"Win rate", N(st.wins * 100.0 / std::max(1, st.wins + st.losses)) + L"% (" + N(st.wins) + L"W " + N(st.losses) + L"L)");
        f(L"KDA", F((st.k + st.a) / d, 2) + L" (" + F(st.k / g, 1) + L" / " + F(st.d / g, 1) + L" / " + F(st.a / g, 1) + L")");
        f(L"K/D", F(st.k / d, 2));
        f(L"ACS", N(st.score / rd));
        f(L"ADR", N(st.dmg / rd));
        f(L"Headshots", N(st.hs * 100.0 / std::max(1, st.shots)) + L"%");
        f(L"Main agent", top->first + L" (" + N(top->second) + L" of " + N(st.games) + L")");
    }
    r.e.image = W(a["card"]["wide"].s);
    r.e.footer = st.games ? L"Win rate and stats from the last " + N(st.games) + L" matches" : L"No recent matches";
    return r;
}

Reply Roblox(Bot& b, const std::wstring& arg) {   // avatar picture and profile link (Roblox's public API, no key)
    std::wstring name;
    for (wchar_t ch : arg) if (iswalnum(ch) || ch == L'_') name += ch;   // usernames are letters, digits and _ (drops quotes and @)
    if (name.empty()) return Say(L"Type a Roblox username: `,roblox name`");
    std::string out;
    int code = b.Web("https://users.roblox.com/v1/usernames/users", &out, "", "{\"usernames\":[" + Jw(name) + "],\"excludeBannedUsers\":false}");
    J found = ParseJson(out);
    if (found["data"].a.empty()) return Say(code == 200 ? L"No Roblox user called **" + Md(name) + L"**." : Failed(L"Roblox", code));
    const J& u = found["data"].a[0];
    std::string id = std::to_string((long long)u["id"].n);
    b.Web("https://users.roblox.com/v1/users/" + id, &out);
    J info = ParseJson(out);
    Reply r;
    for (int i = 0; i < 3 && r.e.image.empty(); i++) {   // a new avatar picture can take a moment to render
        if (i) b.Wait(1500);
        b.Web("https://thumbnails.roblox.com/v1/users/avatar?userIds=" + id + "&size=420x420&format=Png", &out);
        J t = ParseJson(out);
        if (!t["data"].a.empty() && t["data"].a[0]["state"].s == "Completed") r.e.image = W(t["data"].a[0]["imageUrl"].s);
    }
    std::wstring url = L"https://www.roblox.com/users/" + W(id) + L"/profile", about = W(info["description"].s);
    int y = 0, mo = 0, d = 0;
    sscanf(info["created"].s.c_str(), "%d-%d-%d", &y, &mo, &d);
    tm joined{}; joined.tm_year = y - 1900; joined.tm_mon = mo - 1; joined.tm_mday = d;
    r.e.title = Md(W(u["displayName"].s)) + L" (@" + Md(W(u["name"].s)) + L")";
    r.e.url = url;
    r.e.desc = (about.empty() ? L"" : Md(about.substr(0, 300)) + L"\n\n") + L"[Open profile](" + url + L")" +
               (y > 2000 ? L" \u00b7 Joined <t:" + N((double)_mkgmtime(&joined)) + L":D>" : L"") + (info["isBanned"].b ? L" \u00b7 Banned" : L"");
    r.e.footer = L"Roblox";
    return r;
}

Reply Music(Bot& b, const std::wstring& arg) {   // a song (Deezer's public API, no key), with its 30-second preview to play in the chat
    std::wstring q;
    for (wchar_t ch : arg) if (ch != L'"') q += ch;
    q = Trim(q);
    std::string out;
    int code = b.Web(q.empty() ? "https://api.deezer.com/chart/0/tracks?limit=100" : "https://api.deezer.com/search?limit=1&q=" + Url(q), &out);
    J found = ParseJson(out);
    const auto& v = found["data"].a;
    if (v.empty()) return Say(code == 200 && !q.empty() ? L"No song found for \"" + Md(q) + L"\"." : Failed(L"the song search", code));
    static std::mt19937 rng(std::random_device{}());
    const J& s = q.empty() ? v[std::uniform_int_distribution<size_t>(0, v.size() - 1)(rng)] : v[0];   // no name: one of today's top 100
    std::wstring title = W(s["title"].s), artist = W(s["artist"]["name"].s), link = W(s["link"].s), find = W(Url(artist + L" " + title));
    Reply r;
    r.e.author = q.empty() ? L"Random song" : L"Song";
    r.e.title = Md(title);
    r.e.url = link;
    r.e.thumb = W(s["album"]["cover_big"].s);
    r.e.desc = L"by **" + Md(artist) + L"**" + (s["album"]["title"].s.empty() ? L"" : L" \u00b7 " + Md(W(s["album"]["title"].s))) + L" \u00b7 " + Dur(s["duration"].n) +
               L"\n[YouTube](https://www.youtube.com/results?search_query=" + find + L") \u00b7 [Spotify](https://open.spotify.com/search/" + find + L") \u00b7 [Deezer](" + link + L")";
    std::wstring mp3 = TempFile(L".mp3");
    if (!s["preview"].s.empty() && b.Web(s["preview"].s, nullptr, "", "", mp3) == 200 && FileSize(mp3) > 1000) {
        r.clip.path = mp3; r.clip.name = artist + L" - " + title; r.temp = true; r.e.footer = L"30-second preview";
    } else DeleteFileW(mp3.c_str());
    return r;
}

// ---------------------------------------------------------------- commands
Reply Do(Bot& b, const std::string& user, const BotCmd& c, bool slash) {
    std::wstring pre = slash ? L"/" : L",";
    if (c.name == L"val") return Val(b, c.arg, slash);
    if (c.name == L"roblox") return Roblox(b, c.arg);
    if (c.name == L"music") return Music(b, c.arg);
    if (c.name == L"cmds") {
        Reply r = Say(L"**Clips**\n`" + pre + L"p name` post a clip (no name: your newest)\n`" + pre + L"list words` find clips, then `" + pre + L"p 2`\n`" + pre +
                      L"game name` your newest clip from a game\n`" + pre + L"fav` your favorites\n\n**Games**\n`" + pre + L"val name#tag` last 10 Valorant matches\n`" +
                      (slash ? L"/val name#tag show:Profile" : L",val profile name#tag") + L"` rank, win rate, KDA\n`" +
                      (slash ? L"/val name#tag show:Last match" : L",val match name#tag") + L"` scoreboard of the last match\n`" + pre +
                      L"roblox name` avatar and profile link\n\n**Music**\n`" + pre + L"music song` a song with a preview to play (no name: a random one)");
        r.e.title = L"tone deaf bot";
        return r;
    }
    std::vector<Clip> v = Clips();
    Reply r;
    auto post = [&](const Clip& x) {
        std::wstring g = x.game.empty() || x.game == x.name ? L"" : Md(x.game), d = x.dur > 0 ? Dur(x.dur) : L"";
        r.clip = x;
        r.e.title = Md(x.name);
        r.e.desc = g + (g.empty() || d.empty() ? L"" : L" \u00b7 ") + d;
        r.e.footer = L"Saved " + When(x.mtime);
        return r;
    };
    auto list = [&](std::vector<Clip> m, const std::wstring& title) {
        if (m.size() > 10) m.resize(10);
        std::vector<std::wstring> paths;
        r = Say(L"");
        r.e.title = title;
        for (size_t i = 0; i < m.size(); i++) {
            paths.push_back(m[i].path);
            r.e.desc += N((double)i + 1) + L". **" + Md(m[i].name) + L"**" + (m[i].game.empty() ? L"" : L" \u00b7 " + Md(m[i].game)) +
                        (m[i].dur > 0 ? L" \u00b7 " + Dur(m[i].dur) : L"") + L" \u00b7 " + When(m[i].mtime) + L"\n";
        }
        { std::lock_guard<std::mutex> l(b.m); b.lists[user] = paths; }
        r.e.footer = L"Post one with " + pre + L"p 1";
        return r;
    };
    auto best = [&](const std::wstring& q) -> const Clip* {
        if (!q.empty() && q.size() <= 2 && std::all_of(q.begin(), q.end(), [](wchar_t ch) { return iswdigit(ch) != 0; })) {   // "3": from their last list
            std::lock_guard<std::mutex> l(b.m);
            auto& ls = b.lists[user];
            size_t i = _wtoi(q.c_str());
            if (i >= 1 && i <= ls.size()) for (auto& x : v) if (x.path == ls[i - 1]) return &x;
        }
        const Clip* top = nullptr; int ts = 0;
        for (auto& x : v) { int s = BotScore(x.name, q); if (s > ts) { ts = s; top = &x; } }   // ties: the newest (v is newest first)
        return top;
    };
    if (v.empty()) return Say(L"No clips yet. Press your save-replay hotkey in a game first.");
    if (c.name == L"p") {
        if (c.arg.empty()) return post(v[0]);
        if (auto x = best(c.arg)) return post(*x);
        return Say(L"No clip matches \"" + Md(c.arg) + L"\". Try `" + pre + L"list " + c.arg + L"`");
    }
    if (c.name == L"list") {
        std::vector<Clip> m;
        for (auto& x : v) if (c.arg.empty() || BotScore(x.name, c.arg) >= 400) m.push_back(x);   // whole words, not loose letters
        if (m.empty()) return Say(L"No clips match \"" + Md(c.arg) + L"\".");
        return list(m, c.arg.empty() ? L"Your newest clips" : L"Clips matching \"" + Md(c.arg) + L"\"");
    }
    if (c.name == L"fav") {
        std::vector<Clip> m;
        for (auto& x : v) if (x.fav) m.push_back(x);
        if (m.empty()) return Say(L"No favorites yet. Star a clip in tone deaf to add it.");
        return list(m, L"Your favorites");
    }
    if (c.name == L"game") {
        std::vector<Clip> m;
        int ts = 0;
        for (auto& x : v) ts = std::max(ts, BotScore(x.game, c.arg));
        for (auto& x : v) if (c.arg.empty() || (ts > 0 && BotScore(x.game, c.arg) == ts)) m.push_back(x);
        if (m.empty()) return Say(L"No clips from a game called \"" + Md(c.arg) + L"\".");
        return post(m[0]);
    }
    return Say(L"Unknown command. Try `" + pre + L"cmds`");
}

bool ReadInteraction(const J& d, std::string* user, BotCmd* c) {
    *user = d["member"]["user"]["id"].s;
    if (user->empty()) *user = d["user"]["id"].s;
    c->name = W(d["data"]["name"].s); c->arg.clear();
    std::wstring show;
    for (auto& o : d["data"]["options"].a) { if (o["name"].s == "show") show = W(o["value"].s); else c->arg = Trim(W(o["value"].s)); }   // one text option (/val: plus what to show)
    if (!show.empty() && show != L"history") c->arg = show + L" " + c->arg;
    return !user->empty() && !c->name.empty();
}

std::string Choices(const J& d) {   // autocomplete: clips (or games) as the user types
    std::wstring typed, field;
    for (auto& o : d["data"]["options"].a) if (o["focused"].b) { typed = W(o["value"].s); field = W(o["name"].s); }
    std::vector<Clip> v = Clips();
    std::vector<std::pair<int, std::wstring>> m;   // score, label
    std::map<std::wstring, bool> seen;
    for (auto& x : v) {
        std::wstring label = field == L"game" ? x.game : x.name;
        int s = BotScore(label, typed);
        if (label.empty() || !s || seen[Low(label)]) continue;
        seen[Low(label)] = true;
        m.push_back({s, label.substr(0, 100)});
    }
    std::stable_sort(m.begin(), m.end(), [](auto& a, auto& c) { return a.first > c.first; });   // best first, then newest
    std::string o = "[";
    for (size_t i = 0; i < m.size() && i < 25; i++) o += (i ? "," : "") + std::string("{\"name\":") + Jw(m[i].second) + ",\"value\":" + Jw(m[i].second) + "}";
    return o + "]";
}

bool Slow(const BotCmd& c) { return c.name == L"val" || c.name == L"roblox" || c.name == L"music"; }   // asks other sites: can take a few seconds

void OnInteraction(std::shared_ptr<Bot> b, J d) {
    std::string cb = "/interactions/" + d["id"].s + "/" + d["token"].s + "/callback", user;
    BotCmd c;
    if (!ReadInteraction(d, &user, &c)) return;
    int type = (int)d["type"].n;
    bool ok = b->Allowed(user), slow = Slow(c);
    if (type == 4) { b->Rest("POST", cb, "{\"type\":8,\"data\":{\"choices\":" + (ok ? Choices(d) : std::string("[]")) + "}}"); return; }
    if (type != 2) return;
    if (!ok) {
        b->Rest("POST", cb, "{\"type\":4,\"data\":" + Msg(Say(L"This bot posts the clips on its owner's PC, so only they can use it. Install tone deaf to share your own clips.").e) + ",\"flags\":64}}");
        return;
    }
    if (slow) b->Rest("POST", cb, "{\"type\":5}");   // Discord wants an answer within 3 s: "thinking...", then the card
    Reply r = Do(*b, user, c, true);
    std::string msg = Msg(r.e), edit = "/webhooks/" + b->app + "/" + d["token"].s + "/messages/@original";
    if (r.clip.path.empty()) {
        if (slow) b->Rest("PATCH", edit, msg + "}");
        else b->Rest("POST", cb, "{\"type\":4,\"data\":" + msg + (r.priv ? ",\"flags\":64}}" : "}}"));
        return;
    }
    if (!slow) b->Rest("POST", cb, "{\"type\":5}");   // "thinking..." while the clip uploads (Discord waits up to 15 minutes)
    std::wstring err;
    if (!b->Upload("PATCH", edit, msg, r.clip, &err)) b->Rest("PATCH", edit, Oops(L"Couldn't post " + Md(r.clip.name) + L": " + err));
    if (r.temp) DeleteFileW(r.clip.path.c_str());
}

void OnMessage(std::shared_ptr<Bot> b, std::string channel, std::string id, std::string user, BotCmd c) {
    if (!b->Allowed(user)) return;   // someone else's ",p": stay quiet
    std::string path = "/channels/" + channel + "/messages";
    b->Rest("POST", "/channels/" + channel + "/typing", "");   // "typing..." while it looks things up or uploads
    Reply r = Do(*b, user, c, false);
    std::string msg = Msg(r.e) + ",\"message_reference\":{\"message_id\":\"" + id + "\",\"fail_if_not_exists\":false}";
    if (r.clip.path.empty()) { b->Rest("POST", path, msg + "}"); return; }
    std::wstring err;
    if (!b->Upload("POST", path, msg, r.clip, &err)) b->Rest("POST", path, Oops(L"Couldn't post " + Md(r.clip.name) + L": " + err));
    if (r.temp) DeleteFileW(r.clip.path.c_str());
}

std::string Commands() {   // the / commands: in servers, the bot's DMs and group chats; for server and user installs
    auto opt = [](const char* n, const char* d, bool req, bool ac = true) {
        return std::string("{\"type\":3,\"name\":\"") + n + "\",\"description\":\"" + d + "\",\"required\":" + (req ? "true" : "false") + ",\"autocomplete\":" + (ac ? "true" : "false") + "}";
    };
    auto cmd = [](const char* n, const char* d, const std::string& o) { return std::string("{\"type\":1,\"name\":\"") + n + "\",\"description\":\"" + d + "\",\"integration_types\":[0,1],\"contexts\":[0,1,2],\"options\":[" + o + "]}"; };
    return "[" + cmd("p", "Post one of my clips", opt("clip", "Clip name, or a number from /list", false)) + "," +
           cmd("list", "Find my clips", opt("words", "Words in the clip name", false, false)) + "," +
           cmd("game", "Post my newest clip from a game", opt("game", "Game", true)) + "," +
           cmd("fav", "List my favorite clips", "") + "," +
           cmd("val", "Valorant match history, or a profile", opt("player", "Riot ID with its tag, like name#1234", true, false) +
               ",{\"type\":3,\"name\":\"show\",\"description\":\"What to show (default: last 10 matches)\",\"required\":false,\"choices\":["
               "{\"name\":\"Last 10 matches\",\"value\":\"history\"},{\"name\":\"Profile\",\"value\":\"profile\"},{\"name\":\"Last match\",\"value\":\"match\"}]}") + "," +
           cmd("roblox", "A Roblox avatar and profile link", opt("username", "Roblox username", true, false)) + "," +
           cmd("music", "Find a song with a preview (none: a random one)", opt("song", "Song name", false, false)) + "," +
           cmd("cmds", "What the bot can do", "") + "]";
}

void OnReady(std::shared_ptr<Bot> b) {   // who owns the bot (always allowed), and the / commands
    std::string r;
    if (b->Rest("GET", "/oauth2/applications/@me", "", &r) == 200) {
        J a = ParseJson(r);
        std::string owner = a["team"].t == J::Obj ? a["team"]["owner_user_id"].s : a["owner"]["id"].s;
        std::lock_guard<std::mutex> l(b->m); b->owner = owner;
    }
    if (DiscordLocalUsers().empty()) DiscordProbeUser();   // who's signed in to Discord on this PC
    std::string cmds = Commands();
    if (b->Rest("PUT", "/applications/" + b->app + "/commands", cmds) == 400) {   // User Install is off for this app: servers only
        const std::string all = "\"integration_types\":[0,1],\"contexts\":[0,1,2]";
        for (size_t p; (p = cmds.find(all)) != std::string::npos;) cmds.replace(p, all.size(), "\"integration_types\":[0],\"contexts\":[0,1]");
        if (b->Rest("PUT", "/applications/" + b->app + "/commands", cmds) < 300)
            b->Status(BotStatus() + L" For DMs and group chats, turn on User Install (Developer Portal > Installation).");
    }
}

bool Recv(HINTERNET ws, std::string* msg, USHORT* close) {
    msg->clear();
    char buf[16384];
    for (;;) {
        DWORD n = 0; WINHTTP_WEB_SOCKET_BUFFER_TYPE t;
        if (WinHttpWebSocketReceive(ws, buf, sizeof buf, &n, &t) != NO_ERROR) return false;
        if (t == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) { char why[128]; DWORD wl = 0; WinHttpWebSocketQueryCloseStatus(ws, close, why, sizeof why, &wl); return false; }
        msg->append(buf, n);
        if (t == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE || t == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) return true;
        if (msg->size() > (8u << 20)) return false;
    }
}

void Run(std::shared_ptr<Bot> b) {
    b->ses = WinHttpOpen(L"DiscordBot (https://github.com/soui1l/TAO, 1)", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    int backoff = 2;
    while (!b->stop) {
        b->Status(L"Connecting to Discord...");
        HINTERNET c = WinHttpConnect(b->ses, L"gateway.discord.gg", INTERNET_DEFAULT_HTTPS_PORT, 0);
        HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", L"/?v=10&encoding=json", nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
        HINTERNET ws = nullptr;
        if (r && WinHttpSetOption(r, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0) && WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) &&
            WinHttpReceiveResponse(r, nullptr))
            ws = WinHttpWebSocketCompleteUpgrade(r, 0);
        if (r) WinHttpCloseHandle(r);
        USHORT closed = 0;
        if (ws) {
            { std::lock_guard<std::mutex> l(b->m); if (b->stop) WinHttpCloseHandle(ws); else b->ws = ws; }
            std::atomic<int64_t> seq{-1};
            std::atomic<bool> acked{true}, alive{true};
            std::thread hb;
            std::string msg;
            while (!b->stop && Recv(ws, &msg, &closed)) {
                J m = ParseJson(msg);
                if (m["s"].t == J::Num) seq = (int64_t)m["s"].n;
                int op = (int)m["op"].n;
                if (op == 10 && !hb.joinable()) {   // hello: start heartbeats, then say who we are
                    int every = (int)m["d"]["heartbeat_interval"].n;
                    hb = std::thread([b, every, &seq, &acked, &alive] {
                        auto nap = [&](int ms) { std::unique_lock<std::mutex> l(b->m); b->cv.wait_for(l, std::chrono::milliseconds(ms), [&] { return b->stop || !alive; }); };
                        nap(every / 3);
                        while (!b->stop && alive) {
                            if (!acked) { Log("bot: Discord stopped answering, reconnecting"); std::lock_guard<std::mutex> l(b->m); if (b->ws) { WinHttpCloseHandle(b->ws); b->ws = nullptr; } break; }
                            acked = false;
                            b->Send("{\"op\":1,\"d\":" + (seq < 0 ? std::string("null") : std::to_string(seq.load())) + "}");
                            nap(std::max(1000, every));
                        }
                    });
                    int intents = (1 << 9) | (1 << 12) | (b->content ? 1 << 15 : 0);   // server messages, DMs, message text
                    b->Send("{\"op\":2,\"d\":{\"token\":" + Js(b->token) + ",\"intents\":" + std::to_string(intents) + ",\"properties\":{\"os\":\"windows\",\"browser\":\"tao\",\"device\":\"tao\"}}}");
                } else if (op == 11) acked = true;
                else if (op == 1) b->Send("{\"op\":1,\"d\":" + std::to_string(seq.load()) + "}");
                else if (op == 7 || op == 9) break;   // Discord asks for a fresh connection
                else if (op == 0) {
                    const std::string& t = m["t"].s;
                    const J& d = m["d"];
                    if (t == "READY") {
                        std::string disc = d["user"]["discriminator"].s;
                        b->me = d["user"]["username"].s + (disc.empty() || disc == "0" ? "" : "#" + disc);
                        b->app = d["application"]["id"].s;
                        backoff = 2;
                        Log("bot: online as %s%s", b->me.c_str(), b->content ? "" : " (Message Content off: / commands only)");
                        b->Status(L"Online as " + W(b->me) + (b->content ? L". Try ,p in a server or /p in any chat." :
                                  L". ,p needs Message Content (Developer Portal > Bot); /p works."));
                        std::thread(OnReady, b).detach();
                    } else if (t == "MESSAGE_CREATE" && !d["author"]["bot"].b) {
                        BotCmd cmd;
                        std::string user = d["author"]["id"].s;
                        if (BotParse(W(d["content"].s), &cmd)) std::thread(OnMessage, b, d["channel_id"].s, d["id"].s, user, cmd).detach();
                    } else if (t == "INTERACTION_CREATE") std::thread(OnInteraction, b, d).detach();
                }
            }
            alive = false;
            { std::lock_guard<std::mutex> l(b->m); if (b->ws) { WinHttpCloseHandle(b->ws); b->ws = nullptr; } b->cv.notify_all(); }
            if (hb.joinable()) hb.join();
        }
        if (c) WinHttpCloseHandle(c);
        if (b->stop) break;
        if (closed == 4004) { b->Status(L"That token doesn't work. Copy a new one: Developer Portal > Bot > Reset Token."); Log("bot: token refused"); break; }
        if (closed == 4014 && b->content) { b->content = false; Log("bot: Message Content is off in the Developer Portal: / commands only"); continue; }
        if (closed >= 4010 && closed <= 4014) { b->Status(L"Discord refused the bot (code " + std::to_wstring(closed) + L")."); Log("bot: refused %d", closed); break; }
        b->Status(L"Can't reach Discord. Trying again...");
        b->Wait(backoff * 1000);
        backoff = std::min(60, backoff * 2);
    }
    if (b->ses) WinHttpCloseHandle(b->ses);
}

struct Ctl { std::mutex m; std::shared_ptr<Bot> run; bool on = false; std::wstring blob; };
Ctl& C() { static Ctl* c = new Ctl; return *c; }   // never destroyed: bot threads are detached
}  // namespace

// ---------------------------------------------------------------- public
void BotUpdate(bool on, const std::wstring& blob, const std::wstring& val_blob) {
    { std::lock_guard<std::mutex> l(g_sm); g_valkey = val_blob; }   // ,val reads it when it runs: no restart
    Ctl& c = C();
    std::lock_guard<std::mutex> l(c.m);
    if (on == c.on && blob == c.blob) return;
    c.on = on; c.blob = blob;
    if (c.run) { c.run->Stop(); c.run.reset(); }
    if (!on) { SetStatus(L"Off"); return; }
    std::string token = Unprotect(blob);
    if (token.empty()) { SetStatus(L"No token yet: paste the bot's token below."); return; }
    auto b = std::make_shared<Bot>();
    b->token = token;
    c.run = b;
    std::thread(Run, b).detach();
}

std::wstring BotStatus() { std::lock_guard<std::mutex> l(g_sm); return g_status; }

std::wstring BotProtectToken(const std::wstring& token) {   // DPAPI: only this Windows user on this PC can read it back
    std::string t = U8(Trim(token));
    DATA_BLOB in{(DWORD)t.size(), (BYTE*)t.data()}, out{};
    if (t.empty() || !CryptProtectData(&in, L"tone deaf clip bot", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return L"";
    DWORD n = 0;
    CryptBinaryToStringW(out.pbData, out.cbData, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &n);
    std::wstring b64(n, L'\0');
    CryptBinaryToStringW(out.pbData, out.cbData, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, b64.data(), &n);
    b64.resize(n);
    LocalFree(out.pbData);
    SecureZeroMemory(t.data(), t.size());
    return L"dpapi:" + b64;
}
std::string BotUnprotectToken(const std::wstring& blob) { return Unprotect(blob); }

bool BotParse(const std::wstring& text, BotCmd* out) {
    std::wstring t = Trim(text);
    if (t.size() < 2 || t[0] != L',') return false;
    size_t sp = t.find_first_of(L" \t\n");
    std::wstring name = Low(t.substr(1, sp == std::wstring::npos ? std::wstring::npos : sp - 1));
    if (std::none_of(std::begin(kNames), std::end(kNames), [&](const wchar_t* k) { return name == k; })) return false;
    out->name = name;
    out->arg = sp == std::wstring::npos ? L"" : Trim(t.substr(sp + 1));
    return true;
}

int BotScore(const std::wstring& name, const std::wstring& query) {
    std::wstring n = Low(name), q = Low(Trim(query));
    if (q.empty()) return 1;
    if (n.empty()) return 0;
    if (n == q) return 1000;
    if (n.rfind(q, 0) == 0) return 800;
    if (n.find(q) != std::wstring::npos) return 600;
    bool all = true;
    for (size_t p = 0; p < q.size();) {   // every word somewhere in the name
        size_t e = q.find(L' ', p); if (e == std::wstring::npos) e = q.size();
        if (e > p && n.find(q.substr(p, e - p)) == std::wstring::npos) all = false;
        p = e + 1;
    }
    if (all) return 400;
    size_t i = 0;
    for (wchar_t ch : n) if (i < q.size() && ch == q[i]) i++;   // the letters in order: "rgc2" -> "roblox game client 2"
    return i == q.size() ? 200 : 0;
}

bool BotReadInteraction(const std::string& json, std::wstring* user, BotCmd* c) {
    std::string u;
    bool ok = ReadInteraction(ParseJson(json), &u, c);
    *user = W(u);
    return ok;
}

bool BotValId(const std::wstring& arg, std::wstring* name, std::wstring* tag, std::wstring* view) {   // [profile|match] "name#tag" (quotes optional)
    std::wstring t;
    for (wchar_t ch : arg) if (ch != L'"' && ch != L'\u201c' && ch != L'\u201d') t += ch;
    t = Trim(t);
    view->clear();
    for (std::wstring w : {L"profile", L"match"})
        if (t.size() > w.size() && t[w.size()] == L' ' && Low(t.substr(0, w.size())) == w) { *view = w; t = Trim(t.substr(w.size())); break; }
    size_t h = t.rfind(L'#');
    if (h == std::wstring::npos) return false;
    *name = Trim(t.substr(0, h)); *tag = Trim(t.substr(h + 1));
    return !name->empty() && !tag->empty();
}
std::wstring BotValLine(const std::string& match_json, const std::string& puuid) { ValStats st; return ValLine(ParseJson(match_json, true), puuid, st); }

// TAO.exe --shrink <in> <out> <bytes>: a copy that fits, same as the editor's "Under 20 MB" (retries once if it overshoots).
int ShrinkClip(const std::wstring& in, const std::wstring& out, double limit) {
    SourceInfo si;
    if (limit < 1e5 || !ProbeSource(in, &si) || si.duration <= 0 || si.width <= 0) return 2;
    ExportSettings xs = CompressSettings(si.duration, si.width & ~1, si.height & ~1, si.fps, FileSize(in) * 8.0 / si.duration / 1000, limit);
    xs.path = out;
    Project p; p.segs.push_back({in, 0, si.duration, 1});
    for (int pass = 0; pass < 2; pass++) {
        auto job = StartExport(p, xs);
        while (!job->done) Sleep(100);
        if (job->failed) return 3;
        uint64_t sz = FileSize(out);
        if (sz && sz <= limit) return 0;
        xs.kbps = std::max(150, (int)(xs.kbps * limit * 0.9 / std::max<uint64_t>(sz, 1)));
    }
    return 4;
}
