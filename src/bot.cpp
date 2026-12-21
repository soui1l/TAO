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
#include <algorithm>
#include <cstring>
#include <cwctype>
#include <map>
#include <random>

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
            while (p < e && *p == '"') { std::string k = Str(); Ws(); if (*p == ':') p++; v.o.emplace_back(k, Val(depth + 1)); Ws(); if (*p == ',') p++; Ws(); }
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
J ParseJson(const std::string& s) { Parser ps{s.data(), s.data() + s.size()}; return ps.Val(); }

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
const wchar_t* kNames[] = {L"p", L"last", L"list", L"game", L"random", L"fav", L"info", L"help"};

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
            std::string fname = Js(U8(safe) + ".mp4");
            std::string head = std::string("--") + kBoundary + "\r\nContent-Disposition: form-data; name=\"payload_json\"\r\nContent-Type: application/json\r\n\r\n" +
                               json + ",\"attachments\":[{\"id\":0,\"filename\":" + fname + "}]}\r\n--" + kBoundary +
                               "\r\nContent-Disposition: form-data; name=\"files[0]\"; filename=" + fname + "\r\nContent-Type: video/mp4\r\n\r\n";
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

// ---------------------------------------------------------------- commands
struct Reply { std::wstring text; Clip clip; bool priv = false; };   // clip.path set: post that clip; priv: only the asker sees it (/ commands)

Reply Do(Bot& b, const std::string& user, const BotCmd& c, bool slash) {
    std::vector<Clip> v = Clips();
    std::wstring pre = slash ? L"/" : L",";
    Reply r;
    auto post = [&](const Clip& x) {
        r.clip = x;
        r.text = L"**" + Md(x.name) + L"**" + (x.game.empty() || x.game == x.name ? L"" : L" \u00b7 " + Md(x.game)) + (x.dur > 0 ? L" \u00b7 " + Dur(x.dur) : L"");
        return r;
    };
    auto say = [&](const std::wstring& t) { r.text = t; r.priv = true; return r; };
    auto list = [&](std::vector<Clip> m, const std::wstring& title) {
        if (m.size() > 10) m.resize(10);
        std::vector<std::wstring> paths;
        std::wstring t = title + L"\n";
        for (size_t i = 0; i < m.size(); i++) {
            paths.push_back(m[i].path);
            t += std::to_wstring(i + 1) + L". **" + Md(m[i].name) + L"**" + (m[i].game.empty() ? L"" : L" \u00b7 " + Md(m[i].game)) +
                 (m[i].dur > 0 ? L" \u00b7 " + Dur(m[i].dur) : L"") + L" \u00b7 " + When(m[i].mtime) + L"\n";
        }
        { std::lock_guard<std::mutex> l(b.m); b.lists[user] = paths; }
        return say(t + L"Post one with `" + pre + L"p 1`");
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
    if (c.name == L"help")
        return say(L"**tone deaf clip bot**\n`" + pre + L"p name` post a clip (no name: your newest)\n`" + pre + L"last` your newest clip\n`" + pre +
                   L"list words` find clips, then `" + pre + L"p 2`\n`" + pre + L"game name` newest clip from a game\n`" + pre + L"random game` a random clip\n`" +
                   pre + L"fav` your favorites\n`" + pre + L"info name` length, size and date");
    if (v.empty()) return say(L"No clips yet. Press your save-replay hotkey in a game first.");
    if (c.name == L"last" || (c.name == L"p" && c.arg.empty())) return post(v[0]);
    if (c.name == L"p") { if (auto x = best(c.arg)) return post(*x); return say(L"No clip matches \"" + c.arg + L"\". Try `" + pre + L"list " + c.arg + L"`"); }
    if (c.name == L"list") {
        std::vector<Clip> m;
        for (auto& x : v) if (c.arg.empty() || BotScore(x.name, c.arg) >= 400) m.push_back(x);   // whole words, not loose letters
        if (m.empty()) return say(L"No clips match \"" + c.arg + L"\".");
        return list(m, c.arg.empty() ? L"**Your newest clips**" : L"**Clips matching \"" + Md(c.arg) + L"\"**");
    }
    if (c.name == L"fav") {
        std::vector<Clip> m;
        for (auto& x : v) if (x.fav) m.push_back(x);
        if (m.empty()) return say(L"No favorites yet. Star a clip in tone deaf to add it.");
        return list(m, L"**Your favorites**");
    }
    if (c.name == L"game" || c.name == L"random") {
        std::vector<Clip> m;
        int ts = 0;
        for (auto& x : v) ts = std::max(ts, BotScore(x.game, c.arg));
        for (auto& x : v) if (c.arg.empty() || (ts > 0 && BotScore(x.game, c.arg) == ts)) m.push_back(x);
        if (m.empty()) return say(L"No clips from a game called \"" + c.arg + L"\".");
        if (c.name == L"game") return post(m[0]);
        static std::mt19937 rng(std::random_device{}());
        return post(m[std::uniform_int_distribution<size_t>(0, m.size() - 1)(rng)]);
    }
    if (c.name == L"info") {
        const Clip* x = c.arg.empty() ? &v[0] : best(c.arg);
        if (!x) return say(L"No clip matches \"" + c.arg + L"\".");
        wchar_t mb[32]; swprintf(mb, 32, L"%.1f MB", x->size / 1e6);
        return say(L"**" + Md(x->name) + L"**\n" + (x->game.empty() ? L"" : L"Game: " + Md(x->game) + L"\n") + (x->dur > 0 ? L"Length: " + Dur(x->dur) + L"\n" : L"") +
                   L"Size: " + mb + L"\nSaved: " + When(x->mtime) + (x->fav ? L"\nFavorite" : L""));
    }
    return say(L"Unknown command. Try `" + pre + L"help`");
}

bool ReadInteraction(const J& d, std::string* user, BotCmd* c) {
    *user = d["member"]["user"]["id"].s;
    if (user->empty()) *user = d["user"]["id"].s;
    c->name = W(d["data"]["name"].s); c->arg.clear();
    for (auto& o : d["data"]["options"].a) c->arg = Trim(W(o["value"].s));   // every command has at most one option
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

void OnInteraction(std::shared_ptr<Bot> b, J d) {
    std::string cb = "/interactions/" + d["id"].s + "/" + d["token"].s + "/callback", user;
    BotCmd c;
    if (!ReadInteraction(d, &user, &c)) return;
    int type = (int)d["type"].n;
    bool ok = b->Allowed(user);
    if (type == 4) { b->Rest("POST", cb, "{\"type\":8,\"data\":{\"choices\":" + (ok ? Choices(d) : std::string("[]")) + "}}"); return; }
    if (type != 2) return;
    if (!ok) {
        b->Rest("POST", cb, "{\"type\":4,\"data\":{\"content\":" + Jw(L"This bot posts the clips on its owner's PC, so only they can use it. Install tone deaf to share your own clips.") + ",\"flags\":64}}");
        return;
    }
    Reply r = Do(*b, user, c, true);
    std::string msg = "{\"content\":" + Jw(r.text) + ",\"allowed_mentions\":{\"parse\":[]}";
    if (r.clip.path.empty()) { b->Rest("POST", cb, "{\"type\":4,\"data\":" + msg + (r.priv ? ",\"flags\":64}}" : "}}")); return; }
    b->Rest("POST", cb, "{\"type\":5}");   // "tao is thinking..." while the clip uploads (Discord waits up to 15 minutes)
    std::string edit = "/webhooks/" + b->app + "/" + d["token"].s + "/messages/@original";
    std::wstring err;
    if (!b->Upload("PATCH", edit, msg, r.clip, &err)) b->Rest("PATCH", edit, "{\"content\":" + Jw(L"Couldn't post " + r.clip.name + L": " + err) + "}");
}

void OnMessage(std::shared_ptr<Bot> b, std::string channel, std::string id, std::string user, BotCmd c) {
    if (!b->Allowed(user)) return;   // someone else's ",p": stay quiet
    Reply r = Do(*b, user, c, false);
    std::string msg = "{\"content\":" + Jw(r.text) + ",\"allowed_mentions\":{\"parse\":[]},\"message_reference\":{\"message_id\":\"" + id + "\",\"fail_if_not_exists\":false}";
    std::string path = "/channels/" + channel + "/messages";
    if (r.clip.path.empty()) { b->Rest("POST", path, msg + "}"); return; }
    b->Rest("POST", "/channels/" + channel + "/typing", "");
    std::wstring err;
    if (!b->Upload("POST", path, msg, r.clip, &err)) b->Rest("POST", path, "{\"content\":" + Jw(L"Couldn't post " + r.clip.name + L": " + err) + "}");
}

std::string Commands() {   // the / commands: in servers, the bot's DMs and group chats; for server and user installs
    auto opt = [](const char* n, const char* d, bool req) { return std::string("{\"type\":3,\"name\":\"") + n + "\",\"description\":\"" + d + "\",\"required\":" + (req ? "true" : "false") + ",\"autocomplete\":true}"; };
    auto cmd = [](const char* n, const char* d, const std::string& o) { return std::string("{\"type\":1,\"name\":\"") + n + "\",\"description\":\"" + d + "\",\"integration_types\":[0,1],\"contexts\":[0,1,2],\"options\":[" + o + "]}"; };
    return "[" + cmd("p", "Post one of my clips", opt("clip", "Clip name, or a number from /list", false)) + "," +
           cmd("last", "Post my newest clip", "") + "," +
           cmd("list", "Find my clips", std::string("{\"type\":3,\"name\":\"words\",\"description\":\"Words in the clip name\",\"required\":false}")) + "," +
           cmd("game", "Post my newest clip from a game", opt("game", "Game", true)) + "," +
           cmd("random", "Post a random clip of mine", opt("game", "Only from this game", false)) + "," +
           cmd("fav", "List my favorite clips", "") + "," +
           cmd("info", "Length, size and date of a clip", opt("clip", "Clip name", true)) + "," +
           cmd("help", "What the tao clip bot can do", "") + "]";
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
void BotUpdate(bool on, const std::wstring& blob) {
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
