// Clip bot (Settings > Discord): the user's own Discord bot, run by the recorder while it's on. ",p clutch" in a server
// (or a DM with the bot), or "/p clutch" anywhere the app is added (servers, DMs, group chats), posts that clip.
// The clips on this PC are only for the people whose PC this is: the Discord accounts signed in to the Discord app here, and
// the bot's owner. Anyone else's / command goes to their own tone deaf, which posts their clip itself (Relay and Listen
// below). The stats, Roblox, music and GIF commands are for everyone. ",remove" and ",purge" delete things in a server, ",ping" pings
// someone over and over: only for the user (the bot's owner, or the account signed in to Discord here now).
// Gateway (WebSocket) and REST over WinHTTP, both built into Windows. Clips over Discord's upload limit are shrunk by a
// short-lived "tone-deaf.exe --shrink" process, so the recorder never loads video decoders; the stats cards (,val ,dl ,ow) are
// looked up and drawn by "--card" the same way, so their downloads and drawing never stay in the recorder's memory.
#include "common.h"
#include "editor.h"
#include "library.h"
#include <winhttp.h>
#include <wincrypt.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <ctime>
#include <algorithm>
#include <cstring>
#include <cwctype>
#include <map>
#include <random>
#include <set>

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
std::wstring TempFile(const wchar_t* ext) {
    static std::atomic<int> n{0};
    wchar_t t[MAX_PATH]; GetTempPathW(MAX_PATH, t);
    return std::wstring(t) + L"tao-bot-" + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(++n) + ext;
}
std::string ReadAll(const std::wstring& p) {
    std::string o; char buf[16384];
    if (FILE* f = _wfopen(p.c_str(), L"rb")) { for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) o.append(buf, n); fclose(f); }
    return o;
}
bool WriteAll(const std::wstring& p, const std::string& s) {
    FILE* f = _wfopen(p.c_str(), L"wb");
    if (!f) return false;
    bool ok = fwrite(s.data(), 1, s.size(), f) == s.size();
    return fclose(f) == 0 && ok;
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
    bool lean = false;   // leave out the lists below: most of a match, never shown
    static bool Bulk(const std::string& k) {
        for (const char* x : {"rounds", "kills", "match_paths", "damage_matrix", "objectives", "items", "pings", "death_details", "power_up_buffs", "accolades", "custom_user_stats", "gold_sources", "friends"}) if (k == x) return true;
        return false;
    }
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
                if (lean && (*p == '[' || *p == '{') && Bulk(k)) Skip(); else v.o.emplace_back(k, Val(depth + 1));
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
struct Clip { std::wstring path, name, game; int64_t mtime = 0; uint64_t size = 0; double dur = 0; bool fav = false; int height = 0, fps = 0; };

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
            if (it != lib.end()) { c.game = it->second.game; c.fav = it->second.fav; c.dur = it->second.duration; c.height = it->second.height; c.fps = (int)(it->second.fps + 0.5f); }
            if (c.game.empty()) c.game = GameOf(c.name);
            v.push_back(c);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    };
    if (!Library::Get().clips_root.empty()) walk(Library::Get().clips_root, 0);
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.mtime > b.mtime; });
    return v;
}

// The name a clip is uploaded under: plain letters, digits, - and _ (Discord changes anything else, and then the post's
// "attachment://name" would point at nothing).
std::string FileName(const Clip& c) {
    std::string o;
    for (wchar_t ch : c.name) if (ch < 128 && (isalnum(ch) || ch == L'-')) o += (char)ch; else if (!o.empty() && o.back() != '_') o += '_';
    while (!o.empty() && o.back() == '_') o.pop_back();
    std::wstring ext = Low(c.path.substr(c.path.find_last_of(L'.') + 1));
    return (o.empty() ? "clip" : o.substr(0, 80)) + (ext == L"mp3" ? ".mp3" : ext == L"png" ? ".png" : ext == L"gif" ? ".gif" : ".mp4");   // a song preview, a match card, a GIF, else a clip (shrunk copies are mp4 too)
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
const wchar_t* kNames[] = {L"cmds", L"p", L"list", L"game", L"val", L"dl", L"ow", L"roblox", L"music", L"gif", L"purge", L"remove", L"ping"};

// The user, for what can't be undone: the bot's owner, or whoever is signed in to Discord on this PC now (the last of `here`),
// not everyone who ever was.
bool IsUser(const std::string& who, const std::string& owner, const std::vector<std::string>& here) {
    return !who.empty() && (who == owner || (!here.empty() && who == here.back()));
}

struct Bot {
    std::string token, app, me, id, owner;   // me: its name, id: its account's
    std::atomic<bool> stop{false}, content{true};
    std::mutex m;                 // ws, owner, lists
    std::condition_variable cv;   // wakes waits when stopping
    HINTERNET ses = nullptr, ws = nullptr;
    std::map<std::string, std::vector<std::wstring>> lists;   // user -> the clips of their last list, for ",p 3"
    std::set<std::string> answered;   // the friend side: interaction tokens already taken, so each /p is answered once
    std::atomic<double> limit{20e6};   // Discord's upload limit here (learned: drops to 10 MB if Discord says it's smaller)
#ifdef TD_SELFTEST
    std::function<int(const std::string& method, const std::string& path, const std::string& body, std::string* out)> fake;   // stands in for Discord
    bool closed = false, signs = false;   // with it: no Riot login; the sign-in window ends well
#endif

    void Status(const std::wstring& s) { if (!stop) SetStatus(s); }
    void Wait(int ms) {
#ifdef TD_SELFTEST
        if (fake) return;
#endif
        std::unique_lock<std::mutex> l(m); cv.wait_for(l, std::chrono::milliseconds(ms), [&] { return stop.load(); });
    }
    void Stop() { std::lock_guard<std::mutex> l(m); stop = true; if (ws) { WinHttpCloseHandle(ws); ws = nullptr; } cv.notify_all(); }
    bool Owner(const std::string& user) {
        DiscordProbeUser();   // maybe someone else just signed in here
        auto here = DiscordLocalUsers();
        std::lock_guard<std::mutex> l(m); return IsUser(user, owner, here);
    }
    bool Allowed(const std::string& user) {
        if (user.empty()) return false;
        { std::lock_guard<std::mutex> l(m); if (user == owner) return true; }
        auto mine = DiscordLocalUsers();
        if (std::find(mine.begin(), mine.end(), user) == mine.end() && DiscordProbeUser()) mine = DiscordLocalUsers();   // maybe they just signed in here
        return std::find(mine.begin(), mine.end(), user) != mine.end();
    }
    bool Send(const std::string& msg) {
        std::lock_guard<std::mutex> l(m);
        return ws && WinHttpWebSocketSend(ws, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE, (PVOID)msg.data(), (DWORD)msg.size()) == NO_ERROR;
    }

    // One HTTPS call to discord.com/api. A file is streamed between head and tail (multipart), never held in memory.
    int Rest(const char* method, const std::string& path, const std::string& body, std::string* out = nullptr,
             const std::wstring& file = L"", const std::string& tail = "") {
#ifdef TD_SELFTEST
        if (fake) return fake(method, path, body, out);
#endif
        for (int attempt = 0; attempt < 2; attempt++) {
            int code = 0; std::string resp;
            HINTERNET c = WinHttpConnect(ses, L"discord.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
            HINTERNET r = c ? WinHttpOpenRequest(c, W(method).c_str(), W("/api/v10" + path).c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
            HANDLE f = file.empty() ? INVALID_HANDLE_VALUE : CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (r && (file.empty() || f != INVALID_HANDLE_VALUE)) {
                WinHttpSetTimeouts(r, 15000, 15000, 120000, 120000);
                std::wstring hdr = W((token.empty() ? std::string() : "Authorization: Bot " + token + "\r\n") + "Content-Type: ") +   // no token: a friend's PC answering its own /p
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

    // One of many calls in a row: waits as long as Discord asks (Rest alone gives up after one wait).
    int Patient(const char* method, const std::string& path, const std::string& body = "") {
        int code = 0;
        for (int i = 0; i < 20 && !stop && (code = Rest(method, path, body)) == 429; i++) {}
        return code;
    }

    // A GET (or a POST of JSON) to another site: Valorant stats, Roblox, songs. to_file: the answer goes there.
    int Web(const std::string& url, std::string* out, const std::string& hdr = "", const std::string& body = "", const std::wstring& to_file = L"") {
        if (out) out->clear();
        size_t h = url.find('/', 8);
        if (url.rfind("https://", 0) != 0 || h == std::string::npos) return 0;
        int code = 0;
        std::string host = url.substr(8, h - 8);
        INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
        bool local = host.rfind("127.0.0.1:", 0) == 0;   // the Riot Client on this PC
        if (local) { port = (INTERNET_PORT)atoi(host.c_str() + 10); host.resize(9); }
        HINTERNET c = WinHttpConnect(ses, W(host).c_str(), port, 0);
        HINTERNET r = c ? WinHttpOpenRequest(c, body.empty() ? L"GET" : L"POST", W(url.substr(h)).c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
        FILE* f = to_file.empty() ? nullptr : _wfopen(to_file.c_str(), L"wb");
        if (r && (to_file.empty() || f)) {
            WinHttpSetTimeouts(r, 10000, 10000, 30000, 30000);
            DWORD dec = WINHTTP_DECOMPRESSION_FLAG_ALL, st = 0, sl = sizeof st;
            WinHttpSetOption(r, WINHTTP_OPTION_DECOMPRESSION, &dec, sizeof dec);   // Valorant matches come about 10x smaller
            if (local) {   // it made its own certificate, and what's said to it stays on this PC
                DWORD own = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_CN_INVALID | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
                WINHTTP_PROXY_INFO direct{WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr};
                WinHttpSetOption(r, WINHTTP_OPTION_SECURITY_FLAGS, &own, sizeof own); WinHttpSetOption(r, WINHTTP_OPTION_PROXY, &direct, sizeof direct);
            }
            if (local || host.ends_with(".a.pvp.net") || host.ends_with(".riotgames.com")) { DWORD off = WINHTTP_DISABLE_REDIRECTS; WinHttpSetOption(r, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off); }   // a Riot login never follows a link elsewhere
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

    // This exe again, as a short-lived helper with its own memory. True: it finished and says it worked.
    static bool Helper(const std::wstring& args, DWORD ms) {
        wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" " + args;
        STARTUPINFOW si{sizeof si}; PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, BELOW_NORMAL_PRIORITY_CLASS, nullptr, nullptr, &si, &pi)) return false;
        DWORD rc = 1;
        if (WaitForSingleObject(pi.hProcess, ms) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &rc); else TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
        return rc == 0;
    }

    // A copy of a clip that fits under `bytes` (one at a time: the game comes first).
    bool Shrink(const std::wstring& in, const std::wstring& out, double bytes) {
        static std::mutex one; std::lock_guard<std::mutex> l(one);
        return Helper(L"--shrink \"" + in + L"\" \"" + out + L"\" " + std::to_wstring((long long)bytes), 300000) && FileSize(out) > 0;
    }

    // Post a clip (shrunk first if it's over the limit). json: the message so far, without its closing brace. card: the same
    // as one framed post with the video inside (ClipCard); if Discord won't take that, json with the video above it.
    bool Upload(const char* method, const std::string& path, const std::string& json, const Clip& clip, std::wstring* err, std::string card = "") {
        for (int pass = 0; pass < 2 && !stop; pass++) {
            std::wstring file = clip.path, tmp;
            if (FileSize(file) > limit) {
                wchar_t t[MAX_PATH]; GetTempPathW(MAX_PATH, t);
                tmp = std::wstring(t) + L"tao-bot-" + std::to_wstring(GetTickCount64()) + L".mp4";
                if (!Shrink(file, tmp, limit * 0.95)) { DeleteFileW(tmp.c_str()); *err = L"couldn't make it small enough for Discord"; return false; }
                file = tmp;
            }
            std::string fname = FileName(clip), ext = fname.substr(fname.size() - 3);
            fname = Js(fname);
            std::string head = std::string("--") + kBoundary + "\r\nContent-Disposition: form-data; name=\"payload_json\"\r\nContent-Type: application/json\r\n\r\n" +
                               (card.empty() ? json : card) + ",\"attachments\":[{\"id\":0,\"filename\":" + fname + "}]}\r\n--" + kBoundary +
                               "\r\nContent-Disposition: form-data; name=\"files[0]\"; filename=" + fname + "\r\nContent-Type: " + (ext == "mp3" ? "audio/mpeg" : ext == "png" ? "image/png" : ext == "gif" ? "image/gif" : "video/mp4") + "\r\n\r\n";
            std::string resp;
            uint64_t sent = FileSize(file);
            int code = Rest(method, path, head, &resp, file, std::string("\r\n--") + kBoundary + "--\r\n");
            if (!tmp.empty()) DeleteFileW(tmp.c_str());
            if (code >= 200 && code < 300) { Log("bot: posted %ls (%.1f MB)", clip.name.c_str(), sent / 1e6); return true; }
            if ((code == 413 || resp.find("40005") != std::string::npos) && limit > 11e6) { limit = 10e6; continue; }   // a smaller limit here
            if (code == 400 && !card.empty()) { card.clear(); pass--; continue; }   // not the framed post: the plain one
            *err = code ? L"Discord answered " + std::to_wstring(code) : L"no connection to Discord";
            return false;
        }
        if (err->empty()) *err = L"it's still too big for Discord";
        return false;
    }
};

// ---------------------------------------------------------------- replies: every answer is an embed (a card)
struct Embed { std::wstring author, icon, title, url, desc, thumb, image, footer; std::string raw, tabs; };   // raw: already JSON (from the card helper), maybe several: {...},{...}; tabs: buttons under it, JSON too
std::string EmbedJson(const Embed& e) {   // within Discord's limits (256 / 4096 characters)
    if (!e.raw.empty()) return e.raw;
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
    return "{" + o + "}";
}
std::string Msg(const Embed& e) { std::string j = EmbedJson(e); return "{\"embeds\":[" + (j == "{}" ? "" : j) + "],\"allowed_mentions\":{\"parse\":[]}" + (e.tabs.empty() ? "" : ",\"components\":" + e.tabs); }   // without its closing brace
// A clip as one framed post (Discord's "Components V2"): name, the video, then game, length, quality and when it was saved.
// The time is Discord's own, so everyone reads it in their time zone. Without its closing brace, like Msg.
std::string ClipCard(const Clip& c) {
    std::wstring info;
    auto add = [&](const std::wstring& s) { if (!s.empty()) info += (info.empty() ? L"" : L" \u00b7 ") + s; };
    if (c.game != c.name) add(Md(c.game));
    if (c.dur > 0) add(Dur(c.dur));
    if (c.height > 0) add(N(c.height) + L"p" + (c.fps > 0 ? N(c.fps) : L""));
    if (c.mtime > 0) add(L"<t:" + N((double)(c.mtime / 10000000 - 11644473600LL)) + L":R>");
    std::wstring name = c.name.substr(0, 200);
    return "{\"flags\":32768,\"components\":[{\"type\":17,\"accent_color\":14890343,\"components\":["   // 0xE33567, the app's rose
           "{\"type\":10,\"content\":" + Jw(L"### " + Md(name)) + "},"
           "{\"type\":12,\"items\":[{\"media\":{\"url\":" + Js("attachment://" + FileName(c)) + "},\"description\":" + Jw(name) + "}]}" +
           (info.empty() ? "" : ",{\"type\":10,\"content\":" + Jw(L"-# " + info) + "}") + "]}],\"allowed_mentions\":{\"parse\":[]}";
}
std::string Oops(const std::wstring& t) { Embed e; e.desc = t; return Msg(e) + "}"; }

struct Reply { Embed e; Clip clip; bool priv = false, temp = false; };   // clip.path set: post that file (temp: delete it after); priv: only the asker sees it (/ commands)
Reply Say(const std::wstring& t) { Reply r; r.e.desc = t; r.priv = true; return r; }
std::wstring Failed(const wchar_t* what, int code) { return L"Couldn't reach " + std::wstring(what) + (code ? L" (it answered " + N(code) + L")." : std::wstring(L".")); }

// ---------------------------------------------------------------- Valorant (HenrikDev's API: a free key, pasted in Settings)
std::wstring g_valkey;   // the Valorant key, DPAPI-encrypted (under g_sm)
struct ValStats { int games = 0, wins = 0, losses = 0, k = 0, d = 0, a = 0, score = 0, rounds = 0, dmg = 0, hs = 0, shots = 0; };
struct ValRow { std::wstring map, mode, agent; std::string icon; int won = 0, lost = 0, k = 0, d = 0, a = 0; double acs = -1, hs = -1, start = 0; bool teams = false; };   // acs, hs: -1 = none (deathmatch)

// One match of the player's, counted into st. False: they're not in it.
bool ValRead(const J& m, const std::string& puuid, ValRow& r, ValStats& st) {
    const J* me = nullptr;
    for (auto& p : m["players"]["all_players"].a) if (p["puuid"].s == puuid) me = &p;
    if (!me) return false;
    const J &meta = m["metadata"], &s = (*me)["stats"];
    std::string team = (*me)["team"].s;
    for (auto& ch : team) ch = (char)tolower((unsigned char)ch);
    const J& t = m["teams"][team.c_str()];   // not there in deathmatch
    int rounds = (int)meta["rounds_played"].n;
    double shots = s["headshots"].n + s["bodyshots"].n + s["legshots"].n;
    r.map = W(meta["map"].s); r.mode = W(meta["mode"].s); r.agent = W((*me)["character"].s); r.icon = (*me)["assets"]["agent"]["small"].s;
    r.k = (int)s["kills"].n; r.d = (int)s["deaths"].n; r.a = (int)s["assists"].n; r.start = meta["game_start"].n;
    r.acs = rounds >= 2 ? s["score"].n / rounds : -1;   // deathmatch has no rounds to divide by
    r.hs = shots > 0 ? s["headshots"].n * 100 / shots : -1;
    r.teams = t.t == J::Obj;
    if (r.teams) { r.won = (int)t["rounds_won"].n; r.lost = (int)t["rounds_lost"].n; if (r.won != r.lost) (r.won > r.lost ? st.wins : st.losses)++; }
    st.games++; st.k += r.k; st.d += r.d; st.a += r.a;
    if (r.acs >= 0) { st.score += (int)s["score"].n; st.rounds += rounds; st.dmg += (int)(*me)["damage_made"].n; }
    if (shots > 0) { st.hs += (int)s["headshots"].n; st.shots += (int)shots; }
    return true;
}

// The same as text, for when there's no picture (green square "13-6 Bind, Reyna, 17/8/3, 232 ACS, 32% HS, 2 hours ago").
std::wstring ValText(const ValRow& r) {
    std::wstring res = !r.teams || r.won == r.lost ? L"\u2b1c " : r.won > r.lost ? L"\U0001F7E9 " : L"\U0001F7E5 ";
    if (r.teams) res += L"**" + N(r.won) + L"\u2013" + N(r.lost) + L"** ";
    return res + r.map + (r.mode.empty() || r.mode == L"Competitive" ? L"" : L" \u00b7 " + r.mode) + L" \u00b7 " + r.agent + L" \u00b7 **" + N(r.k) + L"/" + N(r.d) + L"/" + N(r.a) +
           L"**" + (r.acs >= 0 ? L" \u00b7 " + N(r.acs) + L" ACS" : L"") + (r.hs >= 0 ? L" \u00b7 " + N(r.hs) + L"% HS" : L"") + L" \u00b7 <t:" + N(r.start) + L":R>";
}
std::wstring Num(double v, const wchar_t* unit = L"") { return v < 0 ? std::wstring(L"\u2013") : N(v) + unit; }   // "–" when there's none
std::wstring Ago(double unix) {
    int64_t m = std::max<int64_t>(0, _time64(nullptr) - (int64_t)unix) / 60;
    return m < 60 ? N((double)m) + L"m ago" : m < 1440 ? N(m / 60.0) + L"h ago" : N(m / 1440.0) + L"d ago";
}

// Pictures and lists for the cards (agents, heroes, ranks, banners): kept in cache\web for a week, so a card is quick.
std::string Cached(Bot& b, const std::string& url) {
    if (url.empty()) return "";
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : url) { h ^= c; h *= 1099511628211ull; }
    wchar_t name[24]; swprintf(name, 24, L"%016llx", (unsigned long long)h);
    std::wstring dir = ExeDir() + L"\\cache\\web\\", file = dir + name;
    auto fresh = [](const FILETIME& t) {
        FILETIME now; GetSystemTimeAsFileTime(&now);
        auto n = [](const FILETIME& f) { return ((int64_t)f.dwHighDateTime << 32) | f.dwLowDateTime; };
        return n(now) - n(t) < 7 * 864000000000LL;
    };
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &a) && a.nFileSizeLow && fresh(a.ftLastWriteTime)) return ReadAll(file);
    std::string out;
    if (b.Web(url, &out) != 200) return "";
    CreateDirectoryW((ExeDir() + L"\\cache").c_str(), nullptr); CreateDirectoryW(dir.c_str(), nullptr);
    uint64_t total = 0;
    std::vector<std::wstring> all;
    WIN32_FIND_DATAW fd;   // tidy up: a week old goes, and past 60 MB it starts over
    HANDLE f = FindFirstFileW((dir + L"*").c_str(), &fd);
    if (f != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (!fresh(fd.ftLastWriteTime)) DeleteFileW((dir + fd.cFileName).c_str()); else { all.push_back(dir + fd.cFileName); total += fd.nFileSizeLow; }
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    if (total > (60u << 20)) for (auto& p : all) DeleteFileW(p.c_str());
    if (WriteAll(file + L".part", out)) MoveFileExW((file + L".part").c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING);
    return out;
}

constexpr DWRITE_FONT_WEIGHT kReg = DWRITE_FONT_WEIGHT_NORMAL, kSemi = DWRITE_FONT_WEIGHT_SEMI_BOLD, kBold = DWRITE_FONT_WEIGHT_BOLD;
constexpr DWRITE_TEXT_ALIGNMENT kLeft = DWRITE_TEXT_ALIGNMENT_LEADING, kCenter = DWRITE_TEXT_ALIGNMENT_CENTER, kRight = DWRITE_TEXT_ALIGNMENT_TRAILING;

struct Canvas {   // a picture drawn with Direct2D, saved as PNG (the cards)
    struct Com { bool on = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)); ~Com() { if (on) CoUninitialize(); } } com;   // first in, last out
    Bot& b; float w, h;
    ComPtr<IWICImagingFactory> wic; ComPtr<ID2D1Factory> d2d; ComPtr<IDWriteFactory> dw; ComPtr<IWICBitmap> bmp; ComPtr<ID2D1RenderTarget> rt; ComPtr<ID2D1SolidColorBrush> br;
    bool ok = false;
    Canvas(Bot& bot, float wd, float ht) : b(bot), w(wd), h(ht) {
        ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
             SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf())) &&
             SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)dw.GetAddressOf())) &&
             SUCCEEDED(wic->CreateBitmap((UINT)w, (UINT)h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp)) &&
             SUCCEEDED(d2d->CreateWicBitmapRenderTarget(bmp.Get(), D2D1::RenderTargetProperties(), &rt)) && SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(0xffffff), &br));
        if (ok) { rt->BeginDraw(); rt->Clear(D2D1::ColorF(0x0e0e11)); }
    }
    void Fill(D2D1_RECT_F r, UINT32 rgb, float round = 0) {
        br->SetColor(D2D1::ColorF(rgb));
        if (round > 0) rt->FillRoundedRectangle(D2D1::RoundedRect(r, round, round), br.Get()); else rt->FillRectangle(r, br.Get());
    }
    float Text(const std::wstring& s, float size, DWRITE_FONT_WEIGHT wt, float x, float y, UINT32 rgb, float wd = 400, DWRITE_TEXT_ALIGNMENT al = kLeft, bool two = false) {   // -> its width. two: up to two lines, in smaller letters if it takes that
        ComPtr<IDWriteTextFormat> f; ComPtr<IDWriteTextLayout> l; DWRITE_TEXT_METRICS tm{};
        if (FAILED(dw->CreateTextFormat(L"Segoe UI", nullptr, wt, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f)) ||
            FAILED(dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f.Get(), wd, two ? size * 2.8f : 200, &l))) return 0;
        if (two && SUCCEEDED(l->GetMetrics(&tm)) && tm.height > size * 2.8f && size > 17) return Text(s, size - 2, wt, x, y, rgb, wd, al, true);   // a third line: smaller
        ComPtr<IDWriteInlineObject> dots; DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        dw->CreateEllipsisTrimmingSign(f.Get(), &dots); l->SetTrimming(&trim, dots.Get());   // a long name ends in "..."
        l->SetTextAlignment(al); l->SetWordWrapping(two ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
        br->SetColor(D2D1::ColorF(rgb)); rt->DrawTextLayout({x, y}, l.Get(), br.Get(), D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT); l->GetMetrics(&tm);
        return tm.widthIncludingTrailingWhitespace;
    }
    void Pic(const std::string& url, D2D1_RECT_F r, bool cover = false) {   // fitted into r, or cropped to fill it
        std::string bytes = Cached(b, url);
        ComPtr<IStream> st; ComPtr<IWICBitmapDecoder> dec; ComPtr<IWICBitmapFrameDecode> fr; ComPtr<IWICFormatConverter> cv; ComPtr<IWICBitmapScaler> sc; ComPtr<ID2D1Bitmap> bm;
        UINT pw = 0, ph = 0;
        if (bytes.empty()) return;
        st.Attach(SHCreateMemStream((const BYTE*)bytes.data(), (UINT)bytes.size()));
        if (!st || FAILED(wic->CreateDecoderFromStream(st.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &dec)) || FAILED(dec->GetFrame(0, &fr)) || FAILED(fr->GetSize(&pw, &ph)) || !pw || !ph ||
            FAILED(wic->CreateFormatConverter(&cv)) || FAILED(cv->Initialize(fr.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeMedianCut))) return;
        float rw = r.right - r.left, rh = r.bottom - r.top, k = cover ? std::max(rw / pw, rh / ph) : std::min(rw / pw, rh / ph), dw_ = pw * k, dh = ph * k;
        IWICBitmapSource* src = cv.Get();
        if (k < 1 && SUCCEEDED(wic->CreateBitmapScaler(&sc)) && SUCCEEDED(sc->Initialize(cv.Get(), std::max(1u, (UINT)dw_), std::max(1u, (UINT)dh), WICBitmapInterpolationModeFant))) src = sc.Get();   // smooth when it gets smaller
        if (FAILED(rt->CreateBitmapFromWicBitmap(src, nullptr, &bm))) return;
        float x = r.left + (rw - dw_) / 2, y = r.top + (rh - dh) / 2;
        rt->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED);
        rt->DrawBitmap(bm.Get(), D2D1_RECT_F{x, y, x + dw_, y + dh});
        rt->PopAxisAlignedClip();
    }
    void Banner(const std::string& url, float bh) {   // a picture across the top, faded into the background
        Pic(url, {0, 0, w, bh}, true);
        ComPtr<ID2D1GradientStopCollection> gs; ComPtr<ID2D1LinearGradientBrush> fade;
        D2D1_GRADIENT_STOP stops[] = {{0, D2D1::ColorF(0x0e0e11, 0.5f)}, {1, D2D1::ColorF(0x0e0e11, 0.96f)}};
        if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 2, &gs)) &&
            SUCCEEDED(rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({0, 0}, {0, bh}), gs.Get(), &fade))) rt->FillRectangle({0, 0, w, bh}, fade.Get());
    }
    bool Save(const std::wstring& png) {
        WICRect wr{0, 0, (INT)w, (INT)h}; ComPtr<IWICBitmapLock> lk; UINT stride = 0, size = 0; BYTE* px = nullptr;
        bool done = ok && SUCCEEDED(rt->EndDraw());
        rt.Reset();   // lets go of the bitmap so it can be read
        return done && SUCCEEDED(bmp->Lock(&wr, WICBitmapLockRead, &lk)) && SUCCEEDED(lk->GetStride(&stride)) && SUCCEEDED(lk->GetDataPointer(&size, &px)) &&
               SUCCEEDED(SaveImage(png, px, (UINT)w, (UINT)h, stride, false, 0));
    }
};

// A match as a picture like the game's scoreboard: banner, result, both teams by score.
struct Seat { std::wstring name, tag, sub, v[5]; std::string icon, rank; bool me = false, mvp = false; };
struct Board { std::string banner; std::wstring result, line, score, side[2], note[2]; const wchar_t* labels[5]; std::vector<Seat> seats[2]; };
bool DrawBoard(Bot& b, const Board& d, const std::wstring& png) {
    const float Wd = 880, cols[] = {486, 586, 668, 743, 820};
    float H = 194, nx0 = 94;
    for (auto& v : d.seats) { if (!v.empty()) H += 44 + v.size() * 57 + 18; for (auto& x : v) if (!x.rank.empty()) nx0 = 120; }
    Canvas c(b, Wd, H);
    if (!c.ok) return false;
    c.Banner(d.banner, 172);
    c.Text(d.result, 44, kBold, 32, 36, 0xffffff);
    c.Text(d.line, 15, kReg, 34, 104, 0xb8b8c0, 600);
    c.Text(d.score, 56, kBold, Wd - 432, 34, 0xffffff, 400, kRight);
    float y = 194;
    for (int t = 0; t < 2; t++) {
        if (d.seats[t].empty()) continue;
        c.Fill({30, y + 8, 33, y + 30}, t ? 0xe5484d : 0xf2f2f2);
        float tw = c.Text(d.side[t], 19, kSemi, 44, y + 5, 0xffffff);
        c.Text(d.note[t], 12, kReg, 54 + tw, y + 12, 0x8a8a94);
        for (int k = 0; k < 5; k++) c.Text(d.labels[k], 11, kSemi, cols[k] - 50, y + 13, 0x8a8a94, 100, kCenter);
        y += 44;
        for (auto& x : d.seats[t]) {
            c.Fill({30, y, Wd - 30, y + 52}, x.me ? 0x27272d : 0x18181c, 8);
            if (x.me) c.Fill({30, y + 8, 33, y + 44}, 0xf2f2f2);
            c.Pic(x.icon, {42, y + 7, 80, y + 45});
            c.Pic(x.rank, {88, y + 15, 110, y + 37});
            float nx = nx0 + c.Text(x.name, 15, kSemi, nx0, y + 6, 0xffffff, 260);
            if (!x.tag.empty()) nx += c.Text(L" " + x.tag, 12, kReg, nx, y + 9, 0x8a8a94, 120);
            if (x.mvp) {
                c.Fill({nx + 6, y + 10, nx + 40, y + 25}, 0xffffff, 3);
                c.Text(L"MVP", 10, kBold, nx + 6, y + 10, 0x000000, 34, kCenter);
            }
            c.Text(x.sub, 12, kReg, nx0, y + 28, 0x8a8a94, 300);
            for (int k = 0; k < 5; k++) c.Text(x.v[k], 18, kSemi, cols[k] - 60, y + 14, 0xf2f2f2, 120, kCenter);
            y += 57;
        }
        y += 18;
    }
    return c.Save(png);
}

// A player as a picture: name, rank and banner on top, then big numbers (a profile) and rows (the last matches, or the
// agents and heroes they play most).
constexpr UINT32 kWin = 0x5fd38d, kLoss = 0xe5484d, kGrey = 0x8a8a94;
struct Tile { std::wstring label, value, sub; };
struct Line { UINT32 tone; std::string icon; std::wstring title, sub, mid, v[4], right; };
struct Sheet { std::string banner, rank; std::wstring name, tag, line, line2, heading; std::vector<Tile> tiles; const wchar_t* labels[4]; std::vector<Line> rows; };
bool DrawSheet(Bot& b, const Sheet& s, const std::wstring& png) {
    const float Wd = 880, cols[] = {470, 560, 640, 715}, tw = (Wd - 60 - 3 * 10) / 4;
    float tiles = s.tiles.empty() ? 0 : (float)((s.tiles.size() + 3) / 4) * 92 + 14;
    Canvas c(b, Wd, 146 + tiles + (s.rows.empty() ? 0 : 16 + s.rows.size() * 64.f) + 14);
    if (!c.ok) return false;
    c.Banner(s.banner, 132);
    float nw = c.Text(s.name, 30, kBold, 32, 22, 0xffffff, 560);
    c.Text(s.tag, 20, kReg, 38 + nw, 32, 0xb8b8c0, 160);
    c.Text(s.line, 15, kReg, 34, 68, 0xd0d0d6, 600);
    c.Text(s.line2, 13, kReg, 34, 92, 0x9a9aa4, 600);
    c.Pic(s.rank, {Wd - 114, 22, Wd - 32, 104});
    for (size_t i = 0; i < s.tiles.size(); i++) {
        float x = 30 + (i % 4) * (tw + 10), y = 146 + (i / 4) * 92.f;
        c.Fill({x, y, x + tw, y + 82}, 0x18181c, 8);
        c.Text(s.tiles[i].label, 11, kSemi, x + 14, y + 10, kGrey, tw - 20);
        c.Text(s.tiles[i].value, 23, kBold, x + 14, y + 25, 0xffffff, tw - 20);
        c.Text(s.tiles[i].sub, 12, kReg, x + 14, y + 57, 0x9a9aa4, tw - 20);
    }
    float y = 140 + tiles;
    if (!s.rows.empty()) {
        c.Text(s.heading, 13, kSemi, 32, y - 2, 0xd0d0d6);
        for (int k = 0; k < 4; k++) c.Text(s.labels[k], 11, kSemi, cols[k] - 50, y, kGrey, 100, kCenter);
    }
    y += 22;
    for (auto& r : s.rows) {
        c.Fill({30, y, Wd - 30, y + 58}, 0x18181c, 8);
        c.Fill({30, y + 9, 34, y + 49}, r.tone);
        c.Pic(r.icon, {46, y + 9, 86, y + 49});
        c.Text(r.title, 16, kSemi, 100, y + 9, r.tone == kGrey ? 0xffffff : r.tone, 220);
        c.Text(r.sub, 12, kReg, 100, y + 33, kGrey, r.mid.empty() ? 300 : 220);
        c.Text(r.mid, 20, kBold, 320, y + 15, 0xffffff, 100, kCenter);
        for (int k = 0; k < 4; k++) c.Text(r.v[k], 18, kSemi, cols[k] - 60, y + 16, 0xf2f2f2, 120, kCenter);
        c.Text(r.right, 13, kReg, Wd - 194, y + 20, kGrey, 150, kRight);
        y += 64;
    }
    return c.Save(png);
}
std::wstring Plain(const Sheet& s) {   // the same as text, for when there's no picture
    std::wstring o;
    for (auto& t : s.tiles) o += L"**" + t.label + L"** " + t.value + (t.sub.empty() ? L"" : L" (" + t.sub + L")") + L"\n";
    for (auto& r : s.rows) o += L"**" + r.title + L"** \u00b7 " + r.sub + L" \u00b7 " + r.v[0] + L" \u00b7 " + r.right + L"\n";
    return o;
}
// The agents or heroes someone plays most, as rows.
struct Tally { std::wstring name; std::string icon; int n = 0, w = 0, l = 0; double k = 0, d = 0, a = 0, x = 0, y = 0; };   // x / y: the last column
std::wstring Pct(double part, double all) { return all > 0 ? N(std::round(part * 100 / all)) + L"%" : L"\u2013"; }
void Most(Sheet& s, std::vector<Tally> v, const wchar_t* last, size_t rows = 3) {
    std::stable_sort(v.begin(), v.end(), [](auto& p, auto& q) { return p.n > q.n; });
    if (v.size() > rows) v.resize(rows);
    s.heading = L"Most played"; s.labels[0] = L"Matches"; s.labels[1] = L"Win rate"; s.labels[2] = L"KDA"; s.labels[3] = last;
    for (auto& t : v)
        s.rows.push_back({kGrey, t.icon, t.name, F(t.k / t.n, 1) + L" / " + F(t.d / t.n, 1) + L" / " + F(t.a / t.n, 1) + L" a match", L"",
                          {N(t.n), Pct(t.w, t.w + t.l), F((t.k + t.a) / std::max(1.0, t.d), 2), Num(t.y > 0 ? t.x / t.y : -1)}, L""});
}

// ",val match": the last match. *summary: the same in two lines of text for the embed. False: no picture (the summary may still be there).
bool MatchCard(Bot& b, const J& m, const std::string& puuid, const std::wstring& png, std::wstring* summary) {
    struct P { std::wstring name, tag, agent, sub; std::string team, icon, rank; double score, acs, k, d, a, adr, hs; bool me; };
    const J& meta = m["metadata"];
    double rounds = meta["rounds_played"].n, len = meta["game_length"].n;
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
                       s["score"].n, rounds >= 2 ? s["score"].n / rounds : -1, s["kills"].n, s["deaths"].n, s["assists"].n, rounds >= 2 ? p["damage_made"].n / rounds : -1,
                       shots > 0 ? s["headshots"].n * 100 / shots : -1, p["puuid"].s == puuid});
        if (all.back().me) myteam = p["team"].s;
    }
    if (myteam.empty()) return false;
    std::stable_sort(all.begin(), all.end(), [](auto& x, auto& y) { return x.score > y.score; });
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
    std::wstring line = W(meta["map"].s) + L" \u00b7 " + W(meta["mode"].s) + L" \u00b7 " + N(len / 60) + L" min";
    *summary = L"**" + result + L"**" + (teams ? L" \u00b7 " + score : L"") + L" \u00b7 " + line + L"\n**" + N(me.k) + L"/" + N(me.d) + L"/" + N(me.a) + L"** on **" + me.agent +
               L"**" + (me.acs >= 0 ? L" \u00b7 " + N(me.acs) + L" ACS \u00b7 " + N(me.adr) + L" ADR" : L"") + (me.hs >= 0 ? L" \u00b7 " + N(me.hs) + L"% HS" : L"") +
               L" \u00b7 #" + N((double)place) + L" of " + N((double)all.size());

    Board d;
    J maps = ParseJson(Cached(b, "https://valorant-api.com/v1/maps"));
    for (auto& mp : maps["data"].a) if (_stricmp(mp["displayName"].s.c_str(), meta["map"].s.c_str()) == 0) d.banner = mp["listViewIcon"].s;
    d.result = result; d.line = line + L" \u00b7 " + Ago(meta["game_start"].n + len);
    d.side[0] = teams ? L"Your team" : L"Players"; d.side[1] = L"Enemy team";
    if (teams) { d.score = score; d.note[0] = N(won) + L" rounds"; d.note[1] = N(lost) + L" rounds"; }
    const wchar_t* labels[] = {L"ACS", L"K / D / A", L"K/D", L"ADR", L"HS%"};
    std::copy(labels, labels + 5, d.labels);
    bool mvp = false;
    for (int t = 0; t < 2; t++)
        for (auto& x : side[t]) {
            bool top = !mvp && x.score == all[0].score;   // the top score of the match
            mvp |= top;
            d.seats[t].push_back({x.name, x.tag, x.sub, {Num(x.acs), N(x.k) + L" / " + N(x.d) + L" / " + N(x.a), F(x.k / std::max(1.0, x.d), 2), Num(x.adr), Num(x.hs, L"%")}, x.icon, x.rank, x.me, top});
        }
    return DrawBoard(b, d, png);
}

// ",val shop": the shop, with a tab (a button under it) for each part. The bundles everyone sees are for anyone; the user's own daily
// skins and accessories only for the user: Do picks the tab by who asks, OnInteraction checks who presses one.
bool ShopTab(const std::wstring& arg, std::wstring* tab) {   // "shop [daily|accessories|featured]": also what a button sends. No tag, so never a player
    std::wstring t = Low(Trim(arg));
    if (t.rfind(L"shop", 0) != 0 || (t.size() > 4 && t[4] != L' ')) return false;
    *tab = Trim(t.substr(4));
    return tab->empty() || *tab == L"daily" || *tab == L"accessories" || *tab == L"featured";
}
std::string Button(int style, const char* label, const std::string& id) { return "{\"type\":2,\"style\":" + std::to_string(style) + ",\"label\":\"" + label + "\",\"custom_id\":\"" + id + "\"}"; }   // 1 blue, 2 grey, 4 red
std::string Buttons(const std::string& all) { return "[{\"type\":1,\"components\":[" + all + "]}]"; }
std::string ShopTabs(const std::wstring& on) {
    std::string o;
    for (auto& x : {std::pair<const char*, const char*>{"daily", "Daily skins"}, {"accessories", "Accessories"}, {"featured", "Featured bundles"}})
        o += (o.empty() ? "" : ",") + Button(U8(on) == x.first ? 1 : 2, x.second, std::string("shop ") + x.first);
    return Buttons(o);
}
// A shop tab as one wide picture: everything in it side by side.
struct Good { std::wstring name, sub, price; std::string pic; };
bool DrawShop(Bot& b, const std::vector<Good>& v, bool art, const std::wstring& png) {   // art: the picture fills the top of its tile (bundles)
    if (png.empty() || v.empty()) return false;
    const size_t cols = std::min<size_t>(v.size(), 4), rows = (v.size() + cols - 1) / cols;
    const float Wd = 1100, gap = 14, tw = (Wd - 40 - gap * (cols - 1)) / cols, ph = art ? std::min(440.f, tw / 2) : 150, th = ph + 144;
    Canvas c(b, Wd, 40 + rows * th + (rows - 1) * gap);
    if (!c.ok) return false;
    for (size_t i = 0; i < v.size(); i++) {
        float x = 20 + (i % cols) * (tw + gap), y = 20 + (i / cols) * (th + gap);
        c.Fill({x, y, x + tw, y + th}, 0x18181c, 12);
        if (art) c.Pic(v[i].pic, {x, y, x + tw, y + ph}, true);
        else if (!v[i].pic.empty()) c.Pic(v[i].pic, {x + 14, y + 14, x + tw - 14, y + ph - 6});
        else c.Text(L"Aa", 72, kBold, x, y + 30, 0x3a3a42, tw, kCenter);   // a title: only words
        c.Text(v[i].name, 27, kSemi, x + 14, y + ph + 8, 0xffffff, tw - 28, kLeft, true);
        float pw = c.Text(v[i].price, 25, kBold, x + 14, y + th - 44, 0xffffff, tw - 28);
        c.Text(v[i].sub, 19, kReg, x + 26 + pw, y + th - 39, 0x9a9aa4, tw - 40 - pw);
    }
    return c.Save(png);
}
Reply ShopReply(Bot& b, const std::vector<Good>& v, bool art, const std::wstring& png, const wchar_t* title, const std::wstring& text) {
    Reply r;
    r.e.title = title; r.e.desc = text;
    if (DrawShop(b, v, art, png)) r.e.image = L"attachment://card.png";
    else if (!art) for (auto& g : v) r.e.desc += L"\n**" + Md(g.name) + L"** \u00b7 " + g.price + (g.sub.empty() ? L"" : L" \u00b7 " + g.sub);   // the same as text, for when there's no picture
    return r;
}
Reply ValShop(Bot& b, const J& shop, const std::wstring& png) {
    std::vector<Good> v;
    std::wstring text;
    for (auto& s : shop["data"].a) {
        if (v.size() == 8) break;
        J info = ParseJson(Cached(b, "https://valorant-api.com/v1/bundles/" + s["bundle_uuid"].s));   // its name and art (a brand new one may not be there yet)
        const std::string &name = info["data"]["displayName"].s, &more = info["data"]["displayNameSubText"].s;
        bool set = s["whole_sale_only"].b;
        std::vector<J> items = s["items"].a;
        std::stable_sort(items.begin(), items.end(), [](auto& x, auto& y) { return x["base_price"].n > y["base_price"].n; });
        Good g{name.empty() ? L"Featured bundle" : W(name + (more.empty() ? "" : " " + more)), set ? L"only as a set" : L"", N(s["bundle_price"].n) + L" VP", info["data"]["displayIcon"].s};
        text += (text.empty() ? L"**" : L"\n\n**") + Md(g.name) + L"** \u00b7 **" + g.price + L"** \u00b7 " + (set ? L"only as a set \u00b7 " : L"") + L"ends <t:" + N((double)_time64(nullptr) + s["seconds_remaining"].n) + L":R>";
        const wchar_t* sep = L"\n";
        for (auto& i : items) { text += sep + Md(W(i["name"].s)) + (set || i["base_price"].n <= 0 ? L"" : L" " + N(i["base_price"].n)); sep = L" \u00b7 "; }
        v.push_back(g);
    }
    return v.empty() ? Say(L"No featured bundles in the Valorant shop right now.") : ShopReply(b, v, true, png, L"Featured bundles", text);
}

// The user's own part of the shop. Riot has no official way to ask, so this asks its shop server the way the game does, as the user:
// with the Riot Client on this PC if it's open, else with their own sign-in to Riot's page (WebSignIn), if they made one. The login goes to
// Riot and nowhere else, and is never logged. Only the browser profile keeps the sign-in; tone deaf itself saves nothing of it.
J RiotLogin(Bot& b) {   // {accessToken, token, subject: the account's ID}; empty: the Riot Client isn't open or nobody is signed in
    const wchar_t* dir = _wgetenv(L"LOCALAPPDATA");
    std::string lock = ReadAll(std::wstring(dir ? dir : L"") + L"\\Riot Games\\Riot Client\\Config\\lockfile"), out;   // there while it's open: name:pid:port:password:protocol
    std::vector<std::string> f(1);
    for (char ch : lock) if (ch == ':') f.emplace_back(); else f.back() += ch;
    if (f.size() < 5) return {};
    std::string who = "riot:" + f[3];
    char b64[256]; DWORD n = sizeof b64;
    if (!CryptBinaryToStringA((const BYTE*)who.data(), (DWORD)who.size(), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, b64, &n)) return {};
    if (b.Web("https://127.0.0.1:" + f[2] + "/entitlements/v1/token", &out, "Authorization: Basic " + std::string(b64, n) + "\r\n") != 200) return {};
    J me = ParseJson(out);
    return me["accessToken"].s.empty() || me["token"].s.empty() || me["subject"].s.empty() ? J{} : me;
}
const wchar_t kRiotAsk[] = L"https://auth.riotgames.com/authorize?redirect_uri=https%3A%2F%2Fplayvalorant.com%2Fopt_in&client_id=play-valorant-web-prod&response_type=token%20id_token&nonce=1&scope=account%20openid";
const wchar_t kRiotDone[] = L"https://playvalorant.com/opt_in#";
std::wstring RiotDir() { return ExeDir() + L"\\riot"; }   // the browser profile with the sign-in
bool RiotSaved() { return GetFileAttributesW(RiotDir().c_str()) != INVALID_FILE_ATTRIBUTES; }
bool RiotForget() {
    std::wstring dir = RiotDir() + L'\0';   // a list ends with two zeros
    for (int i = 0; i < 20 && RiotSaved(); i++) {   // its browser may still be closing
        if (i) Sleep(500);
        SHFILEOPSTRUCTW op{}; op.wFunc = FO_DELETE; op.pFrom = dir.c_str(); op.fFlags = FOF_NO_UI;
        SHFileOperationW(&op);
    }
    return !RiotSaved();
}
std::string RiotAccess(const std::wstring& end) {   // the pass in the address Riot's page ends on; it goes into a header: nothing else gets through
    std::string u = U8(end), t;
    size_t p = u.find("access_token=");
    if (p != std::string::npos) t = u.substr(p + 13, u.find('&', p) - p - 13);
    return std::all_of(t.begin(), t.end(), [](unsigned char ch) { return isalnum(ch) || strchr("-_.~+/=", ch); }) ? t : "";
}
J RiotWeb(Bot& b) {   // the same as RiotLogin, from the saved sign-in
    std::string pass = RiotAccess(WebSignIn(kRiotAsk, kRiotDone, RiotDir(), nullptr, 25000)), hdr = "Authorization: Bearer " + pass + "\r\n", ent, me;
    if (pass.empty() || b.Web("https://entitlements.auth.riotgames.com/api/token/v1", &ent, hdr, "{}") != 200 || b.Web("https://auth.riotgames.com/userinfo", &me, hdr) != 200) return {};
    std::string token = ParseJson(ent)["entitlements_token"].s, sub = ParseJson(me)["sub"].s;
    return token.empty() || sub.empty() ? J{} : ParseJson("{\"accessToken\":" + Js(pass) + ",\"token\":" + Js(token) + ",\"subject\":" + Js(sub) + "}");
}
const char kNoLogin[] = "isn't open and signed in";   // in the answer when the shop needs a login: then the user is asked, privately
std::wstring Ini() { return ExeDir() + L"\\tone-deaf.ini"; }
bool RiotAsks() { return GetPrivateProfileIntW(L"Discord", L"riot_ask", 1, Ini().c_str()) != 0; }   // 0: "Don't show again"
Reply NoLogin(bool slash) {
    return Say(L"The Riot Client " + W(kNoLogin) + L" on the PC tone deaf runs on. Open it, then press the tab again." + (!slash && RiotAsks() ? L" Or type `/val signin` to sign in once, so it can stay closed." : L""));
}
Embed SignInCard(bool failed = false) {   // only the user sees it. failed: the shop just found no login
    Embed e;
    if (RiotSaved() && failed) {
        e.title = L"Your Riot sign-in has ended";
        e.desc = L"Sign in again to see your shop without the Riot Client. Tick **Stay signed in**, or it ends when the window closes.";
        e.tabs = Buttons(Button(1, "Sign in again", "riot in") + "," + Button(2, "Don't show again", "riot never"));
        return e;
    }
    if (RiotSaved()) {
        e.title = L"Your shop works without the Riot Client";
        e.desc = L"You signed in to Riot on your PC. Signing out deletes that sign-in from it.";
        e.tabs = Buttons(Button(2, "Sign in again", "riot in") + "," + Button(4, "Sign out", "riot out"));
        return e;
    }
    e.title = L"See your shop without the Riot Client?";
    e.desc = L"Sign in to Riot once, and `/val shop` works with the Riot Client closed. Riot's own sign-in page opens in a window on the PC tone deaf runs on. Tick **Stay signed in** there.\n\n"
             L"tone deaf never gets your password. The sign-in stays on that PC, encrypted, and is only used to look up your shop. `/val signin` signs you out again.";
    e.tabs = Buttons(Button(1, "Sign in once", "riot in") + "," + Button(2, "Don't show again", "riot never"));
    return e;
}
Reply MyCards(Bot& b, const J& store, bool extras, const std::wstring& png) {   // the four daily skins, or the accessories (extras)
    struct Kind { const char *id, *path; const wchar_t* name; };
    static const Kind kinds[] = {{"d5f120f8-ff8c-4aac-92ea-f2b5acbe9475", "sprays/", L"Spray"}, {"dd3bf334-87f3-40bd-b043-682a57a8dc3a", "buddies/levels/", L"Gun buddy"},
                                 {"3f296c07-64c3-494c-923b-fe692a4fa1bd", "playercards/", L"Player card"}, {"de7caa6b-adf7-4588-bbd1-143831e786c6", "playertitles/", L"Title"}};
    const J& part = store[extras ? "AccessoryStore" : "SkinsPanelLayout"];
    std::vector<Good> v;
    for (auto& x : part[extras ? "AccessoryStoreOffers" : "SingleItemStoreOffers"].a) {
        const J &o = extras ? x["Offer"] : x, &item = o["Rewards"].a.empty() ? J::None() : o["Rewards"].a[0];
        Kind k{"", extras ? "" : "weapons/skinlevels/", extras ? L"Accessory" : L""};
        if (extras) for (auto& y : kinds) if (item["ItemTypeID"].s == y.id) k = y;
        J info = *k.path ? ParseJson(Cached(b, "https://valorant-api.com/v1/" + (k.path + (extras ? item["ItemID"].s : o["OfferID"].s)))) : J{};
        const J& i = info["data"];
        std::string name = i["displayName"].s;
        if (!strcmp(k.path, "buddies/levels/")) {   // these have only an internal name ("Hypebeast2"): the buddy itself has the real one
            J all = ParseJson(Cached(b, "https://valorant-api.com/v1/buddies"));
            for (auto& y : all["data"].a) for (auto& l : y["levels"].a) if (l["uuid"].s == item["ItemID"].s) name = y["displayName"].s;
        }
        v.push_back({name.empty() ? (extras ? L"A new accessory" : L"A new skin") : W(name), k.name, o["Cost"].o.empty() ? L"" : N(o["Cost"].o[0].second.n) + (extras ? L" KC" : L" VP"),
                     i["fullTransparentIcon"].s.empty() ? i["displayIcon"].s : i["fullTransparentIcon"].s});
    }
    if (v.empty()) return Say(L"Riot's shop didn't list anything here. Try again in a minute.");
    return ShopReply(b, v, false, png, extras ? L"Your accessories" : L"Your daily skins",
                     L"New ones <t:" + N((double)_time64(nullptr) + part[extras ? "AccessoryStoreRemainingDurationInSeconds" : "SingleItemOffersRemainingDurationInSeconds"].n) + L":R>" + (extras ? L" \u00b7 prices in Kingdom Credits" : L""));
}
Reply ValMine(Bot& b, const J& riot, std::string region, bool extras, const std::wstring& png) {
    if (region == "latam" || region == "br") region = "na";   // they share a server
    if (region != "na" && region != "eu" && region != "ap" && region != "kr") return Say(L"Couldn't tell which region your Riot account is in.");   // it's part of the address the login goes to: nothing else gets in there
    std::string out, version;
    if (b.Web("https://valorant-api.com/v1/version", &out) == 200) version = ParseJson(out)["data"]["riotClientVersion"].s;
    int code = b.Web("https://pd." + region + ".a.pvp.net/store/v3/storefront/" + riot["subject"].s, &out,
                     "Authorization: Bearer " + riot["accessToken"].s + "\r\nX-Riot-Entitlements-JWT: " + riot["token"].s + "\r\nX-Riot-ClientVersion: " + version +
                     "\r\nX-Riot-ClientPlatform: ew0KCSJwbGF0Zm9ybVR5cGUiOiAiUEMiLA0KCSJwbGF0Zm9ybU9TIjogIldpbmRvd3MiLA0KCSJwbGF0Zm9ybU9TVmVyc2lvbiI6ICIxMC4wLjE5MDQyLjEuMjU2LjY0Yml0IiwNCgkicGxhdGZvcm1DaGlwc2V0IjogIlVua25vd24iDQp9\r\n", "{}");
    if (code == 400 || code == 401) return Say(L"Riot's shop didn't accept the login. Close the Riot Client and open it again, then try once more.");
    if (code != 200) return Say(Failed(L"Riot's shop", code));
    return MyCards(b, ParseJson(out), extras, png);
}

// ",val name#tag": the last 10 matches. ",val profile name#tag": rank, peak, win rate, KDA and the rest over those matches.
// ",val match name#tag": the last match as a scoreboard. All as a picture saved to png (runs in the --card helper).
Reply Val(Bot& b, const std::wstring& arg, bool slash, const std::wstring& png) {
    std::wstring name, tag, view, tab;
    bool shop = ShopTab(arg, &tab), mine = shop && (tab == L"daily" || tab == L"accessories");
    if (!shop && !BotValId(arg, &name, &tag, &view))
        return Say(slash ? L"Type the Riot ID with its tag, like `name#1234`" : L"Type the Riot ID with its tag: `,val name#1234`, `,val profile name#1234` or `,val match name#1234`");
    std::string key;
    { std::lock_guard<std::mutex> l(g_sm); key = Unprotect(g_valkey); }
    if (key.empty()) return Say(L"Valorant stats need a free HenrikDev API key: paste it in tone deaf, Settings > Discord > Clip bot.");
    std::string out, hdr = "Authorization: " + key + "\r\n", id = "/" + Url(name) + "/" + Url(tag), api = "https://api.henrikdev.xyz/valorant";
    J riot;
    if (mine && (riot = RiotLogin(b)).t != J::Obj && (!RiotSaved() || (riot = RiotWeb(b)).t != J::Obj)) return NoLogin(slash);
    int code = b.Web(api + (mine ? "/v1/by-puuid/account/" + riot["subject"].s : shop ? "/v2/store-featured" : "/v1/account" + id), &out, hdr);   // mine: for the region
    if (code == 404 && !shop) return Say(L"No Valorant account called **" + Md(name) + L"#" + Md(tag) + L"**.");
    if (code == 401 || code == 403) return Say(L"The Valorant key doesn't work. Paste a new one in tone deaf (Settings > Discord).");
    if (code == 429) return Say(L"Too many Valorant lookups right now. Try again in a minute.");
    if (code != 200) return Say(Failed(L"the Valorant stats service", code));
    if (mine) return ValMine(b, riot, ParseJson(out)["data"]["region"].s, tab == L"accessories", png);
    if (shop) return ValShop(b, ParseJson(out), png);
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
    std::vector<ValRow> rows;
    std::wstring lines;   // the text version, if there's no picture
    for (auto& m : ms["data"].a) { ValRow row; if (ValRead(m, a["puuid"].s, row, st)) { rows.push_back(row); lines += ValText(row) + L"\n"; } }
    Reply r;
    r.e.author = W(a["name"].s) + L"#" + W(a["tag"].s) + L" \u00b7 Level " + N(a["account_level"].n);
    r.e.icon = W(a["card"]["small"].s);
    r.e.thumb = W(cur["images"]["small"].s);
    const wchar_t* pic = L"attachment://card.png";
    if (view == L"match") {
        std::wstring sum;
        if (!ms["data"].a.empty() && MatchCard(b, ms["data"].a[0], a["puuid"].s, png, &sum)) r.e.image = pic;
        r.e.desc = (sum.empty() ? L"No recent matches." : sum) + L"\nRank **" + tier + L"**" + rr;
        r.e.thumb.clear();   // the picture says it all
        return r;
    }
    Sheet s;
    s.banner = a["card"]["wide"].s; s.rank = cur["images"]["small"].s;
    s.name = W(a["name"].s); s.tag = L"#" + W(a["tag"].s);
    s.line = L"Level " + N(a["account_level"].n) + L" \u00b7 " + tier + rr;
    std::wstring wl = N(st.wins) + L"W " + N(st.losses) + L"L";
    s.line2 = L"Last " + N(st.games) + L" matches" + (view.empty() ? L" \u00b7 " + wl : L"");
    if (view.empty()) {
        r.e.desc = L"Rank **" + tier + L"**" + rr + (st.games ? L" \u00b7 " + wl + L" in the last " + N(st.games) : L"");
        const wchar_t* labels[] = {L"K / D / A", L"K/D", L"ACS", L"HS%"};
        std::copy(labels, labels + 4, s.labels);
        for (auto& x : rows) {
            UINT32 tone = !x.teams || x.won == x.lost ? kGrey : x.won > x.lost ? kWin : kLoss;
            s.rows.push_back({tone, x.icon, !x.teams ? x.mode : x.won > x.lost ? L"Victory" : x.won < x.lost ? L"Defeat" : L"Draw", x.map + (x.teams ? L" \u00b7 " + x.mode : L"") + L" \u00b7 " + x.agent,
                              x.teams ? N(x.won) + L" \u2013 " + N(x.lost) : L"", {N(x.k) + L" / " + N(x.d) + L" / " + N(x.a), F(x.k / std::max(1.0, (double)x.d), 2), Num(x.acs), Num(x.hs, L"%")}, Ago(x.start)});
        }
        if (!rows.empty() && DrawSheet(b, s, png)) { r.e.image = pic; r.e.thumb.clear(); }
        else r.e.desc += L"\n\n" + (lines.empty() ? std::wstring(L"No recent matches.") : lines);
        return r;
    }
    const J& peak = mmr["data"]["highest_rank"];
    std::wstring region = W(a["region"].s);
    for (auto& ch : region) ch = towupper(ch);
    s.line = L"Level " + N(a["account_level"].n) + (region.empty() ? L"" : L" \u00b7 " + region);
    double g = std::max(1, st.games), rd = st.rounds, d = std::max(1, st.d);
    std::wstring top = W(peak["patched_tier"].s);
    s.tiles = {{L"Rank", tier, rr.empty() ? L"" : rr.substr(3)}, {L"Peak rank", top.empty() ? L"\u2013" : top, W(peak["season"].s)},
               {L"Win rate", Pct(st.wins, st.wins + st.losses), wl}, {L"KDA", F((st.k + st.a) / d, 2), F(st.k / g, 1) + L" / " + F(st.d / g, 1) + L" / " + F(st.a / g, 1) + L" a match"},
               {L"K/D", F(st.k / d, 2), L""}, {L"ACS", Num(rd ? st.score / rd : -1), L"combat score a round"}, {L"ADR", Num(rd ? st.dmg / rd : -1), L"damage a round"}, {L"Headshots", Pct(st.hs, st.shots), L""}};
    std::vector<Tally> agents;
    for (auto& x : rows) {
        auto t = std::find_if(agents.begin(), agents.end(), [&](auto& y) { return y.name == x.agent; });
        if (t == agents.end()) { agents.push_back({x.agent, x.icon}); t = agents.end() - 1; }
        t->n++; t->k += x.k; t->d += x.d; t->a += x.a;
        if (x.teams && x.won != x.lost) (x.won > x.lost ? t->w : t->l)++;
        if (x.acs >= 0) { t->x += x.acs; t->y++; }
    }
    Most(s, agents, L"ACS");
    r.e.author.clear(); r.e.icon.clear();
    r.e.title = Md(s.name + s.tag);
    r.e.url = L"https://tracker.gg/valorant/profile/riot/" + W(Url(W(a["name"].s))) + L"%23" + W(Url(W(a["tag"].s))) + L"/overview";
    r.e.desc = L"[See the full profile on tracker.gg](" + r.e.url + L")";
    if (DrawSheet(b, s, png)) { r.e.image = pic; r.e.thumb.clear(); } else r.e.desc = Plain(s) + r.e.desc;
    return r;
}

// ---------------------------------------------------------------- Deadlock (deadlock-api.com: public, no key)
const std::string kDl = "https://api.deadlock-api.com/v1";
struct DlMatch { int hero = 0, team = 0, k = 0, d = 0, a = 0, badge = 0, mode = 0, kind = 0; double id = 0, start = 0, secs = 0, souls = 0, hits = 0; bool won = false; };
std::vector<DlMatch> DlRead(const J& h) {   // a player's match history, newest first
    std::vector<DlMatch> v;
    for (auto& m : h.a) {
        DlMatch x;
        x.id = m["match_id"].n; x.hero = (int)m["hero_id"].n; x.team = (int)m["player_team"].n; x.k = (int)m["player_kills"].n; x.d = (int)m["player_deaths"].n; x.a = (int)m["player_assists"].n;
        x.badge = (int)m["ranked_display_badge"].n; x.mode = (int)m["game_mode"].n; x.kind = (int)m["match_mode"].n;
        x.start = m["start_time"].n; x.secs = m["match_duration_s"].n; x.souls = m["net_worth"].n; x.hits = m["last_hits"].n;
        x.won = m["match_result"].t == J::Num && (int)m["match_result"].n == x.team;   // match_result: the team that won
        v.push_back(x);
    }
    std::stable_sort(v.begin(), v.end(), [](auto& p, auto& q) { return p.start > q.start; });
    return v;
}
std::wstring DlMode(int mode, int kind) {
    return mode == 4 ? L"Street Brawl" : kind == 4 ? L"Ranked" : kind == 2 ? L"Private" : kind == 3 ? L"Bots" : kind == 7 ? L"Hero Labs" : L"Standard";
}
std::wstring Souls(double v) { return v < 1000 ? N(v) : F(v / 1000, 1) + L"k"; }
Line DlLine(const DlMatch& m, const std::wstring& hero, const std::string& icon) {
    return {m.won ? kWin : kLoss, icon, m.won ? L"Victory" : L"Defeat", hero + L" \u00b7 " + DlMode(m.mode, m.kind), Dur(m.secs),
            {N(m.k) + L" / " + N(m.d) + L" / " + N(m.a), F((m.k + m.a) / std::max(1.0, (double)m.d), 2), Souls(m.souls), Num(m.secs > 0 ? m.souls * 60 / m.secs : -1)}, Ago(m.start)};
}
struct Heroes {   // names and pictures by hero id
    J all;
    explicit Heroes(Bot& b) : all(ParseJson(Cached(b, kDl + "/assets/heroes?only_active=true"))) {}
    const J& operator[](int id) const { for (auto& h : all.a) if ((int)h["id"].n == id) return h; return J::None(); }
    std::wstring Name(int id) const { auto& n = (*this)[id]["name"].s; return n.empty() ? L"Hero " + N(id) : W(n); }
    std::string Pic(int id, const char* k = "icon_image_small") const { return (*this)[id]["images"][k].s; }
};
std::wstring DlRank(const J& ranks, int badge) {   // 116 -> "Eternus 6"
    if (badge >= 10) for (auto& r : ranks.a) if ((int)r["tier"].n == badge / 10) return W(r["name"].s) + L" " + N(badge % 10);
    return L"Unranked";
}

// ",dl match": both teams of a match, like ,val match. *text: the result in a line for the embed.
bool DlMatchCard(Bot& b, const DlMatch& mine, const std::string& id, const Heroes& heroes, const J& ranks, const std::wstring& png, std::wstring* text) {
    std::string out, ids;
    char mid[24]; snprintf(mid, 24, "%.0f", mine.id);
    if (b.Web(kDl + "/matches/" + mid + "/metadata", &out) != 200) return false;
    J doc = ParseJson(out, true);
    const J& m = doc["match_info"];
    std::vector<const J*> all;
    for (auto& p : m["players"].a) { all.push_back(&p); ids += (ids.empty() ? "" : ",") + std::to_string((long long)p["account_id"].n); }
    if (all.empty()) return false;
    std::map<std::string, std::wstring> names;
    if (b.Web(kDl + "/players/steam?account_ids=" + ids, &out) == 200) for (auto& p : ParseJson(out, true).a) names[std::to_string((long long)p["account_id"].n)] = W(p["personaname"].s);
    std::stable_sort(all.begin(), all.end(), [](auto x, auto y) { return (*x)["net_worth"].n > (*y)["net_worth"].n; });
    Board d;
    d.banner = heroes.Pic(mine.hero, "background_image");
    d.result = mine.won ? L"Victory" : L"Defeat";
    d.line = DlMode(mine.mode, mine.kind) + L" \u00b7 " + Dur(mine.secs) + L" \u00b7 " + Ago(mine.start + mine.secs);
    d.side[0] = L"Your team"; d.side[1] = L"Enemy team";
    const wchar_t* labels[] = {L"Souls", L"K / D / A", L"Damage", L"Objectives", L"Healing"};
    std::copy(labels, labels + 5, d.labels);
    double kills[2] = {}, souls[2] = {};
    for (auto pp : all) {
        const J &p = *pp, &st = p["stats"].a.empty() ? J::None() : p["stats"].a.back();   // the last one: the end of the match
        std::string pid = std::to_string((long long)p["account_id"].n);
        int t = (int)p["team"].n == mine.team ? 0 : 1, hero = (int)p["hero_id"].n, badge = (int)p["player_rank_data"]["initial_display_rank"].n;
        kills[t] += p["kills"].n; souls[t] += p["net_worth"].n;
        d.seats[t].push_back({names[pid].empty() ? L"Player" : names[pid], L"", heroes.Name(hero) + (badge ? L" \u00b7 " + DlRank(ranks, badge) : L""),
                              {Souls(p["net_worth"].n), N(p["kills"].n) + L" / " + N(p["deaths"].n) + L" / " + N(p["assists"].n), Souls(st["player_damage"].n), Souls(st["boss_damage"].n), Souls(st["player_healing"].n)},
                              heroes.Pic(hero), "", pid == id, (int)p["mvp_rank"].n == 1});
    }
    d.score = N(kills[0]) + L" \u2013 " + N(kills[1]);
    for (int t = 0; t < 2; t++) d.note[t] = Souls(souls[t]) + L" souls";
    *text = L"**" + d.result + L"** \u00b7 " + d.score + L" \u00b7 " + d.line;
    return DrawBoard(b, d, png);
}

// ",dl name": the last 10 matches. ",dl profile name": rank, win rate, KDA, most played heroes, and their Statlocker page.
// ",dl match name": the last match. All as a picture saved to png (runs in the --card helper).
Reply Deadlock(Bot& b, const std::wstring& arg, bool slash, const std::wstring& png) {
    std::wstring who, view;
    if (!BotDlId(arg, &who, &view))
        return Say(slash ? L"Type a Steam name, a Steam ID or a profile link." : L"Type a Steam name, ID or profile link: `,dl name`, `,dl profile name` or `,dl match name`");
    std::string out;
    if (who.rfind(L"id/", 0) == 0) {   // steamcommunity.com/id/name: Steam's own page tells the number
        b.Web("https://steamcommunity.com/id/" + Url(who.substr(3)) + "?xml=1", &out);
        size_t p = out.find("<steamID64>");
        std::wstring nr;
        if (p == std::string::npos || !BotDlId(W(out.substr(p + 11, 17)), &nr, &view)) return Say(L"No Steam profile called **" + Md(who.substr(3)) + L"**.");
        BotDlId(arg, &who, &view);   // view again
        who = nr;
    }
    bool number = std::all_of(who.begin(), who.end(), [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; });
    int code = 0;
    J found;
    if (number && who.size() > 5 && (code = b.Web(kDl + "/players/steam?account_ids=" + U8(who), &out)) == 200) found = ParseJson(out, true);
    for (int any = 0; any < 2 && found.a.empty(); any++)   // by name: people who play now first, then anyone
        if ((code = b.Web(kDl + "/players/steam-search?limit=10&search_query=" + Url(who) + (any ? "&min_matches_played_last_30d=0" : ""), &out)) == 200) found = ParseJson(out, true);
    if (found.a.empty()) return Say(code == 200 || code == 404 ? L"No Deadlock player called **" + Md(who) + L"**. A Steam profile link always works." : Failed(L"the Deadlock stats service", code));
    const J* pl = &found.a[0];
    for (auto& p : found.a) if (Low(W(p["personaname"].s)) == Low(who)) { pl = &p; break; }   // the exact name before a similar one
    std::string id = std::to_string((long long)(*pl)["account_id"].n);
    std::wstring name = W((*pl)["personaname"].s);
    if ((code = b.Web(kDl + "/players/" + id + "/match-history", &out)) != 200) return Say(Failed(L"the Deadlock stats service", code));
    std::vector<DlMatch> v = DlRead(ParseJson(out));
    J rank;
    if (b.Web(kDl + "/players/" + id + "/rank", &out) == 200) rank = ParseJson(out);
    out = std::string();
    int badge = (int)rank["badge"].n;
    Heroes heroes(b);
    J ranks = ParseJson(Cached(b, kDl + "/assets/ranks"));
    std::wstring tier = DlRank(ranks, badge);
    Reply r;
    r.e.author = name; r.e.icon = W((*pl)["avatarmedium"].s);
    const wchar_t* pic = L"attachment://card.png";
    auto tally = [](Tally& t, const DlMatch& m) { t.n++; (m.won ? t.w : t.l)++; t.k += m.k; t.d += m.d; t.a += m.a; t.x += m.souls; t.y += m.secs / 60; };
    if (view == L"match") {
        std::wstring text;
        if (!v.empty() && DlMatchCard(b, v[0], id, heroes, ranks, png, &text)) r.e.image = pic;
        if (text.empty() && !v.empty()) { Sheet s; s.rows.push_back(DlLine(v[0], heroes.Name(v[0].hero), "")); text = Plain(s) + L"The full scoreboard isn't there yet: it can take a while after a match."; }
        r.e.desc = (v.empty() ? L"No matches yet." : text) + L"\nRank **" + tier + L"**";
        return r;
    }
    Sheet s;
    s.name = name;
    if (badge >= 10) s.rank = kDl + "/assets/ranks/" + std::to_string(badge / 10) + "/" + std::to_string(badge % 10) + "/image";
    if (view.empty()) {
        Tally t;
        for (size_t i = 0; i < v.size() && i < 10; i++) { tally(t, v[i]); s.rows.push_back(DlLine(v[i], heroes.Name(v[i].hero), heroes.Pic(v[i].hero))); }
        std::wstring wl = N(t.w) + L"W " + N(t.l) + L"L";
        const wchar_t* labels[] = {L"K / D / A", L"KDA", L"Souls", L"Souls/min"};
        std::copy(labels, labels + 4, s.labels);
        if (!v.empty()) s.banner = heroes.Pic(v[0].hero, "background_image");
        s.line = tier; s.line2 = L"Last " + N(t.n) + L" matches \u00b7 " + wl;
        r.e.desc = L"Rank **" + tier + L"**" + (t.n ? L" \u00b7 " + wl + L" in the last " + N(t.n) : L"\nNo matches yet.");
        if (t.n && DrawSheet(b, s, png)) r.e.image = pic; else r.e.desc += L"\n\n" + Plain(s);
        return r;
    }
    Tally all, last;
    double hits = 0;
    std::map<int, Tally> by;
    for (auto& m : v) {
        if (m.mode != 1 || m.kind == 2 || m.kind == 3) continue;   // real matches: no Street Brawl, private lobbies or bots
        tally(all, m); hits += m.hits;
        if (last.n < 20) tally(last, m);
        Tally& h = by[m.hero];
        if (!h.n) { h.name = heroes.Name(m.hero); h.icon = heroes.Pic(m.hero); }
        tally(h, m);
    }
    int main = 0;
    std::vector<Tally> played;
    for (auto& [hid, t] : by) { played.push_back(t); if (!main || t.n > by[main].n) main = hid; }
    double g = std::max(1, all.n), d = std::max(1.0, all.d);
    s.banner = heroes.Pic(main, "background_image");
    s.line = main ? L"Mains " + heroes.Name(main) : L"No matches yet";
    s.line2 = v.empty() ? L"" : L"Last match " + Ago(v[0].start + v[0].secs);
    s.tiles = {{L"Rank", tier, L""}, {L"Win rate", Pct(all.w, all.n), N(all.w) + L"W " + N(all.l) + L"L"}, {L"Last " + N(last.n), Pct(last.w, last.n), N(last.w) + L"W " + N(last.l) + L"L"},
               {L"Matches", N(all.n), N(all.y / 60) + L" hours"}, {L"KDA", F((all.k + all.a) / d, 2), F(all.k / g, 1) + L" / " + F(all.d / g, 1) + L" / " + F(all.a / g, 1) + L" a match"},
               {L"K/D", F(all.k / d, 2), L""}, {L"Souls", Num(all.y > 0 ? all.x / all.y : -1), L"a minute"}, {L"Last hits", N(hits / g), L"a match"}};
    Most(s, played, L"Souls/min");
    r.e.author.clear(); r.e.icon.clear();
    r.e.title = Md(name);
    r.e.url = L"https://statlocker.gg/profile/" + W(id);
    r.e.desc = L"[See the full profile on Statlocker](" + r.e.url + L")";
    if (DrawSheet(b, s, png)) r.e.image = pic; else r.e.desc = Plain(s) + r.e.desc;
    return r;
}

// ---------------------------------------------------------------- Overwatch (OverFast: Blizzard's public career pages, no key)
// Those pages have no match history, and nothing public ties a Steam account to a BattleTag: a Steam name is looked for
// among the Battle.net names, and only shown when exactly one player has it.
const std::string kOw = "https://overfast-api.tekrop.fr";
std::wstring OwRank(const J& r, int* order = nullptr) {   // {"division":"silver","tier":4} -> "Silver 4"; order: higher = better
    static const char* div[] = {"bronze", "silver", "gold", "platinum", "emerald", "diamond", "master", "grandmaster", "ultimate"};
    std::string d = r["division"].s;
    if (d.empty()) return L"";
    if (order) for (int i = 0; i < 9; i++) if (d == div[i]) *order = i * 5 + 6 - (int)r["tier"].n;
    if (d == "ultimate") d = "champion";   // its name in the game
    d[0] = (char)toupper((unsigned char)d[0]);
    return W(d) + L" " + N(r["tier"].n);
}

// ",ow name#1234": ranks, win rate, KDA and most played heroes. ",ow comp name#1234": the same for competitive only.
// ",ow heroes name#1234": the ten most played heroes. All as a picture saved to png (runs in the --card helper).
Reply Overwatch(Bot& b, const std::wstring& arg, bool slash, const std::wstring& png) {
    std::wstring who, view, tag;
    if (!BotOwId(arg, &who, &view))
        return Say(slash ? L"Type a BattleTag like `Name#1234`, a Steam name or a Steam profile link." : L"Type a BattleTag, Steam name or Steam profile link: `,ow Name#1234`, `,ow comp Name#1234` or `,ow heroes Name#1234`");
    auto digits = [](const std::wstring& s) { return !s.empty() && std::all_of(s.begin(), s.end(), [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; }); };
    auto failed = [](int code) { return Say(code == 429 || code == 503 ? L"Too many Overwatch lookups right now. Try again in a minute." : Failed(L"the Overwatch stats service", code)); };
    std::string out, id;
    int code = 0;
    size_t h = who.rfind(L'#');
    if (h != std::wstring::npos && h > 0 && digits(who.substr(h + 1))) {
        tag = who.substr(h); who = Trim(who.substr(0, h));
        id = Url(who) + "-" + U8(tag.substr(1));
    } else {
        bool number = digits(who);   // never a BattleTag: those start with a letter
        if (number || who.rfind(L"id/", 0) == 0) {   // a Steam ID or link: Steam's own page tells the name
            b.Web("https://steamcommunity.com/" + (number ? "profiles/" + std::to_string(_wcstoui64(who.c_str(), nullptr, 10) + 76561197960265728ull) : "id/" + Url(who.substr(3))) + "?xml=1", &out);
            const std::string mark = "<steamID><![CDATA[";
            size_t p = out.find(mark), e = p == std::string::npos ? p : out.find("]]>", p);
            if (e == std::string::npos) return Say(L"Couldn't find that Steam profile. A BattleTag always works: `Name#1234`");
            who = Trim(W(out.substr(p + mark.size(), e - p - mark.size())));
        }
        if ((code = b.Web(kOw + "/players?limit=1&name=" + Url(who), &out)) != 200) return failed(code);
        J found = ParseJson(out);
        int n = (int)found["total"].n;
        if (n != 1 || found["results"].a.empty())
            return Say((n ? N(n) + L" Overwatch players are called **" + Md(who) + L"**." : L"No public Overwatch profile is called **" + Md(who) + L"** (capital letters count, and private ones can't be found by name).") +
                       L" Overwatch doesn't show which Steam account a player uses, so type the BattleTag: `Name#1234`");
        id = found["results"].a[0]["blizzard_id"].s;
    }
    code = b.Web(kOw + "/players/" + id + "/summary", &out);
    const std::wstring open = L"Blizzard only shares ranks and stats from public profiles. If it's yours: in Overwatch, set Options > Social > Career Profile Visibility to Public.";
    if (code == 404 || code == 422) {   // private. Blizzard answers the same for a BattleTag nobody has
        J err = ParseJson(out);
        double next = (err["error"].t == J::Obj ? err["error"] : err)["next_check_at"].n;   // OverFast keeps a "not found" until then
        Reply r = Say(L"**Private profile**\n" + open + L"\n\nAlready public? Check the BattleTag (capital letters count)." + (next > 0 ? L" Just changed it? It's looked up again <t:" + N(next) + L":R>." : L""));
        r.e.title = Md(who + tag);
        return r;
    }
    if (code != 200) return failed(code);
    J sum = ParseJson(out), st;
    if ((code = b.Web(kOw + "/players/" + id + "/stats/summary" + (view == L"comp" ? "?gamemode=competitive" : ""), &out)) != 200) return failed(code);
    st = ParseJson(out);
    const J &g = st["general"], &avg = g["average"], &tot = g["total"], &pc = sum["competitive"]["pc"], &ranks = pc.t == J::Obj ? pc : sum["competitive"]["console"];
    Sheet s;
    s.name = W(sum["username"].s); s.tag = tag; s.banner = sum["namecard"].s;
    std::wstring best;
    int top = 0;
    for (const char* q : {"tank", "damage", "support", "open"}) {
        int order = 0;
        std::wstring rk = OwRank(ranks[q], &order);
        if (order > top) { top = order; best = rk; s.rank = ranks[q]["rank_icon"].s; }
    }
    auto role = [&](const char* q) { std::wstring rk = OwRank(ranks[q]); return rk.empty() ? std::wstring(L"Unranked") : rk; };
    Reply r;
    r.e.title = Md(s.name + tag);
    r.e.url = L"https://overwatch.blizzard.com/en-us/career/" + W(id) + L"/";
    r.e.thumb = W(sum["avatar"].s);
    if (tag.empty()) r.e.footer = L"Found by name. Not the right player? Use the BattleTag.";
    std::wstring rank = best.empty() ? L"Unranked" : best;
    if (g["games_played"].n < 1) {
        r.e.desc = view == L"comp" ? L"Rank **" + rank + L"**\nNo competitive matches to show." : L"**Private profile, or no matches yet**\n" + open;
        return r;
    }
    J heroes = ParseJson(Cached(b, kOw + "/heroes"));
    std::vector<Tally> played;
    for (auto& [key, x] : st["heroes"].o) {
        if (x["games_played"].n < 1) continue;
        const J &t = x["total"], *info = &J::None();
        for (auto& p : heroes.a) if (p["key"].s == key) info = &p;
        played.push_back({W((*info)["name"].s.empty() ? key : (*info)["name"].s), (*info)["portrait"].s, (int)x["games_played"].n, (int)x["games_won"].n, (int)x["games_lost"].n,
                          t["eliminations"].n, t["deaths"].n, t["assists"].n, t["damage"].n, x["time_played"].n / 600});
    }
    double n = g["games_played"].n;
    std::wstring wl = N(g["games_won"].n) + L"W " + N(g["games_lost"].n) + L"L";
    s.line = rank;
    s.line2 = std::wstring(view == L"comp" ? L"Competitive" : L"Quick Play and Competitive") + L" \u00b7 " + N(n) + L" matches \u00b7 " + N(g["time_played"].n / 3600) + L" hours";
    if (view != L"heroes")
        s.tiles = {{L"Tank", role("tank"), L""}, {L"Damage", role("damage"), L""}, {L"Support", role("support"), L""}, {L"Win rate", Pct(g["games_won"].n, n), wl},
                   {L"KDA", F(g["kda"].n, 2), F(tot["eliminations"].n / n, 1) + L" / " + F(tot["deaths"].n / n, 1) + L" / " + F(tot["assists"].n / n, 1) + L" a match"},
                   {L"Eliminations", F(avg["eliminations"].n, 1), L"every 10 minutes"}, {L"Damage done", Souls(avg["damage"].n), L"every 10 minutes"}, {L"Healing", Souls(avg["healing"].n), L"every 10 minutes"}};
    Most(s, played, L"Damage/10 min", view == L"heroes" ? 10 : 3);
    r.e.desc = L"[See the full profile on Blizzard's site](" + r.e.url + L")";
    if (DrawSheet(b, s, png)) { r.e.image = L"attachment://card.png"; r.e.thumb.clear(); } else r.e.desc = Plain(s) + r.e.desc;
    return r;
}

// ",val", ",dl" and ",ow", from the recorder: the --card helper looks it up and draws it (CardJob), this posts what it left.
Reply Card(const BotCmd& c, bool slash) {
    static std::mutex one; std::lock_guard<std::mutex> l(one);   // one at a time: the game comes first
    std::wstring base = TempFile(L"");
    WriteAll(base + L".req", "{\"name\":" + Jw(c.name) + ",\"arg\":" + Jw(c.arg) + ",\"slash\":" + (slash ? "true}" : "false}"));   // in a file: what people type never gets on a command line
    bool ok = Bot::Helper(L"--card \"" + base + L"\"", 90000);
    Reply r;
    r.e.raw = ReadAll(base + L".json");
    r.clip.path = base + L".png"; r.clip.name = L"card"; r.temp = true;
    DeleteFileW((base + L".req").c_str()); DeleteFileW((base + L".json").c_str());
    if (ok && !r.e.raw.empty() && r.e.raw.find("attachment://card.png") != std::string::npos && FileSize(r.clip.path)) return r;
    DeleteFileW(r.clip.path.c_str());
    r.clip = {}; r.temp = false;
    return ok && !r.e.raw.empty() ? r : Say(L"Looking that up took too long. Try again in a minute.");
}

// ---------------------------------------------------------------- Roblox, songs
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

// ---------------------------------------------------------------- ,gif
struct Media { std::string url; double size = 0; };
Media FindMedia(const J& m) {   // the picture or video in a message, else in the one it replies to
    auto on_discord = [](const std::string& u) {   // only Discord's own copies: a message can't send this PC to other addresses
        if (u.rfind("https://", 0) != 0) return false;
        std::string h = u.substr(8, u.find('/', 8) - 8), end = ".discordapp.net";
        return h == "cdn.discordapp.com" || h == "media.discordapp.net" || (h.rfind("images-ext-", 0) == 0 && h.size() > end.size() && h.compare(h.size() - end.size(), end.size(), end) == 0);
    };
    auto take = [&](const J& x) {
        const std::string& type = x["content_type"].s;
        if (type.empty() ? x["height"].n <= 0 : type.rfind("image/", 0) != 0 && type.rfind("video/", 0) != 0) return Media{};
        for (const char* k : {"url", "proxy_url"}) if (on_discord(x[k].s)) return Media{x[k].s, x["size"].n};
        return Media{};
    };
    std::function<Media(const J&)> parts = [&](const J& c) {   // a framed post, like the clips this bot posts
        Media r = take(c["media"]);
        for (const char* k : {"items", "components"}) for (auto& x : c[k].a) if (r.url.empty()) r = parts(x);
        return r;
    };
    Media r;
    for (auto& a : m["attachments"].a) if (r.url.empty()) r = take(a);
    for (auto& a : m["data"]["resolved"]["attachments"].o) if (r.url.empty()) r = take(a.second);   // /gif
    if (r.url.empty()) r = parts(m);
    for (auto& e : m["embeds"].a) for (const char* k : {"video", "image", "thumbnail"}) if (r.url.empty()) r = take(e[k]);
    for (auto& f : m["message_snapshots"].a) if (r.url.empty()) r = FindMedia(f["message"]);   // a forwarded message
    if (r.url.empty() && m["referenced_message"].t == J::Obj) r = FindMedia(m["referenced_message"]);
    return r;
}

Reply Gif(Bot& b, const J& d) {
    Media m = FindMedia(d);
    if (m.url.empty()) return Say(L"Attach a picture or video to `,gif`, or reply to one with `,gif`.");
    if (m.size > 32e6) return Say(L"That file is too big. The limit is 32 MB.");
    static std::mutex one;   // anyone can ask, and the game comes first: one at a time
    std::unique_lock<std::mutex> l(one, std::try_to_lock);
    if (!l) return Say(L"Still making another GIF. Try again in a moment.");
    std::string file = m.url.substr(0, m.url.find('?')), ext;
    file = file.substr(file.rfind('/') + 1);
    size_t dot = file.rfind('.');
    if (dot != std::string::npos) { ext = file.substr(dot); file.resize(dot); }
    if (ext.size() < 2 || ext.size() > 6 || !std::all_of(ext.begin() + 1, ext.end(), [](unsigned char ch) { return isalnum(ch) != 0; })) ext = ".bin";   // it goes into a file name here
    if (Low(W(ext)) == L".gif") return Say(L"That's already a GIF.");
    std::wstring in = TempFile(W(ext).c_str()), out = TempFile(L".gif");
    Reply r;
    if (int code = b.Web(m.url, nullptr, "", "", in); code != 200) r = Say(Failed(L"Discord's file server", code));
    else if (Bot::Helper(L"--gif \"" + in + L"\" \"" + out + L"\" 9500000", 300000) && FileSize(out) > 0) { r.clip.path = out; r.clip.name = W(file); r.temp = true; }   // fits the smallest upload limit
    else r = Say(L"Couldn't turn that file into a GIF.");
    DeleteFileW(in.c_str());
    if (!r.temp) DeleteFileW(out.c_str());
    return r;
}

// ---------------------------------------------------------------- ,purge, ,remove and ,ping: only the user (OnMessage checks)
bool Slash(const J& d) { return !d["token"].s.empty(); }   // a / command, else a typed one
void Tell(Bot& b, const J& d, const std::wstring& t, const std::string& buttons = "[]") {     // a / command's answer, which only the user sees, else a message in the channel
    if (Slash(d)) b.Rest("PATCH", "/webhooks/" + b.app + "/" + d["token"].s + "/messages/@original", Msg(Say(t).e) + ",\"components\":" + buttons + "}");
    else b.Rest("POST", "/channels/" + d["channel_id"].s + "/messages", Oops(t));
}
std::wstring GiveRights(const Bot& b, const J& d) {   // the / menu offers these in every server, also where the bot isn't (or may not do this)
    return L"[Give the bot the rights here](https://discord.com/oauth2/authorize?client_id=" + W(b.app) + L"&integration_type=0&scope=bot+applications.commands&permissions=" + std::to_wstring(kBotRights) + L"&guild_id=" + W(d["guild_id"].s) + L")";
}

unsigned long long Rights(Bot& b, const J& d) {   // what the bot may do in this server
    std::string out;
    unsigned long long can = strtoull(d["app_permissions"].s.c_str(), nullptr, 10);   // a / command says so itself
    if (b.Rest("GET", "/users/@me/guilds?limit=200", "", &out) == 200) for (auto& x : ParseJson(out).a) if (x["id"].s == d["guild_id"].s) can |= strtoull(x["permissions"].s.c_str(), nullptr, 10);
    return can;
}

void Purge(Bot& b, const J& d, const BotCmd& c) {   // the newest messages above the command, then the command itself
    const std::string &channel = d["channel_id"].s, &me = d["id"].s, path = "/channels/" + channel + "/messages";
    int want = BotPurgeCount(c.arg), seen = 0, done = 0;
    if (d["guild_id"].s.empty()) return Tell(b, d, L"This only works in a server. In DMs and group chats Discord doesn't let apps delete messages, not even yours.\n\nThe quickest way there: on a PC, hold **Shift**, point at one of your messages and click the red bin. It goes at once, without asking.");
    if (!want) return Tell(b, d, L"`,purge` deletes the last 500 messages here. `,purge 50` deletes the last 50 (500 at most).");
    std::string before = me, out;
    while (seen < want && !b.stop) {
        if (b.Rest("GET", path + "?limit=" + std::to_string(std::min(100, want - seen)) + "&before=" + before, "", &out) != 200) break;
        std::vector<std::string> fresh, old;
        for (auto& m : ParseJson(out).a) { before = m["id"].s; (BotBulkOk(before, me) ? fresh : old).push_back(before); }
        if (fresh.empty() && old.empty()) break;   // the top of the channel
        seen += (int)(fresh.size() + old.size());
        int code = 0;
        if (fresh.size() > 1) {
            std::string ids;
            for (auto& id : fresh) ids += (ids.empty() ? "\"" : ",\"") + id + "\"";
            code = b.Patient("POST", path + "/bulk-delete", "{\"messages\":[" + ids + "]}");
            if (code == 204) { done += (int)fresh.size(); fresh.clear(); }
        }
        if (code == 403) break;
        fresh.insert(fresh.end(), old.begin(), old.end());   // over two weeks old (or refused together): one by one, which Discord slows down
        for (auto& id : fresh) if (!b.stop) done += b.Patient("DELETE", path + "/" + id) == 204;
        if (!done) break;   // no rights here
    }
    if (!done) return Tell(b, d, L"Nothing deleted. Either there are no messages above, or the bot isn't in this server or lacks **Manage Messages** in this channel.\n" + GiveRights(b, d) + L", then try again.");
    Log("bot: ,purge deleted %d messages", done);
    std::wstring t = L"Deleted " + N(done) + (done == 1 ? L" message." : L" messages.");
    if (Slash(d)) return Tell(b, d, t);
    b.Patient("DELETE", path + "/" + me);
    if (b.Rest("POST", path, Oops(t), &out) != 200) return;
    b.Wait(5000);
    b.Patient("DELETE", path + "/" + ParseJson(out)["id"].s);
}

void Remove(Bot& b, const J& d, const BotCmd& c) {   // every channel and role of the user's own server (either account's). ",remove" says what would go, ",remove yes" does it
    const std::wstring yes = Slash(d) ? L"use `/remove` with `yes` in **confirm**" : L"type `,remove yes`";
    const std::string &guild = d["guild_id"].s, server = "/guilds/" + guild;
    std::string here = d["channel_id"].s, out;
    if (guild.empty()) return Tell(b, d, L"This only works in a server.");
    if (b.Rest("GET", server, "", &out) != 200) return Tell(b, d, L"The bot isn't in this server yet.\n" + GiveRights(b, d) + L", then try again.");
    J g = ParseJson(out);
    if (!b.Owner(g["owner_id"].s)) return Tell(b, d, L"This only works in a server you own.");
    bool sure = true;   // Discord answered every question about what is there
    auto channels = [&] { std::vector<std::string> v; if (b.Rest("GET", server + "/channels", "", &out) != 200) sure = false; else for (auto& x : ParseJson(out).a) v.push_back(x["id"].s); return v; };
    auto roles = [&](const J& list) {   // not @everyone (it has the server's ID), nor roles Discord manages itself: bots, boosts
        std::vector<std::pair<int, std::string>> v;
        for (auto& r : list.a) if (r["id"].s != guild && !r["managed"].b) v.push_back({(int)r["position"].n, r["id"].s});
        std::sort(v.begin(), v.end());   // lowest first: the roles the bot has its rights from go last
        return v;
    };
    auto count = [](size_t n, const wchar_t* what) { return N((double)n) + L" " + what + (n == 1 ? L"" : L"s"); };
    auto chs = channels(); auto rls = roles(g["roles"]);
    if (!sure) return Tell(b, d, L"Couldn't get the list of channels from Discord. Nothing was deleted.");
    std::wstring what = L"**" + count(chs.size(), L"channel") + L"** and **" + count(rls.size(), L"role") + L"**";
    unsigned long long can = Rights(b, d);
    if (!(can & 8) && (can & 0x10000010) != 0x10000010) {   // Administrator, or Manage Channels and Manage Roles
        Log("bot: ,remove: rights %llu here, not enough", can);
        return Tell(b, d, L"The bot's role in this server doesn't have " + std::wstring(can & 0x10 ? L"" : can & 0x10000000 ? L"**Manage Channels**" : L"**Manage Channels** and ") + (can & 0x10000000 ? L"" : L"**Manage Roles**") + L".\n" + GiveRights(b, d) + L", then try again.");
    }
    int own = INT_MAX;   // where the bot's role is in the list: it can only delete the ones below
    for (auto& r : g["roles"].a) if (!b.id.empty() && r["tags"]["bot_id"].s == b.id) own = (int)r["position"].n;
    size_t above = std::count_if(rls.begin(), rls.end(), [&](auto& r) { return r.first > own; });
    if (Low(c.arg) != L"yes")
        return Tell(b, d, L"This deletes " + what + L" in **" + Md(W(g["name"].s)) + L"**, with every message in them. It can't be undone.\n\nTo go ahead, " + yes + L"." +
                          (above ? L"\n\n" + count(above, L"role") + (above == 1 ? L" is" : L" are") + L" above the bot's own role, so it can't delete " + (above == 1 ? L"it" : L"them") + L" yet. To fix that, drag its role to the top in Server Settings > Roles first." : L""));
    Log("bot: ,remove: %d channels, %d roles", (int)chs.size(), (int)rls.size());
    for (auto& id : chs) { if (b.stop) return; b.Patient("DELETE", "/channels/" + id); }
    auto left = channels();   // what is really still there, not what the answers said
    if (std::find(left.begin(), left.end(), here) == left.end() && b.Rest("POST", server + "/channels", "{\"name\":\"general\",\"type\":0}", &out) == 201)
        here = ParseJson(out)["id"].s;   // somewhere to talk again
    for (auto& r : rls) { if (b.stop) return; b.Patient("DELETE", server + "/roles/" + r.second); }
    if (b.Rest("GET", server + "/roles", "", &out) != 200) sure = false;
    size_t rl = roles(ParseJson(out)).size();
    std::wstring t = !sure ? L"Deleted what I could, but Discord didn't say what is left." :
                     left.empty() && !rl ? L"Done: deleted " + what + L"." : L"Done, except for " + count(left.size(), L"channel") + L" and " + count(rl, L"role") + L".";
    if (!left.empty()) t += L"\nDiscord keeps the rules and updates channels while Community is on: turn it off in Server Settings, then " + yes + L" again.";
    if (rl) t += L"\nThe bot can only delete roles below its own: drag its role to the top in Server Settings > Roles, then " + yes + L" again.";
    if (here == d["channel_id"].s) Tell(b, d, t); else b.Rest("POST", "/channels/" + here + "/messages", Oops(t));   // the channel it was asked in is gone
}

// "<@id> 5", "<@&id>, 5" (typed) or "id 5" (the / command): who, and how many times (1 to 50). False: not that.
bool PingWho(const std::wstring& arg, std::string* id, int* times) {
    const wchar_t* digits = L"0123456789";
    size_t a = arg.find_first_of(digits), e = arg.find_first_not_of(digits, a);
    if (a == std::wstring::npos || e == std::wstring::npos || e - a < 17 || e - a > 20) return false;
    std::wstring pre = arg.substr(0, a), n = arg.substr(e);
    if (pre == L"<@" || pre == L"<@!" || pre == L"<@&") { if (n[0] != L'>') return false; n.erase(0, 1); }
    else if (!pre.empty()) return false;
    n.erase(0, n.find_first_not_of(L" ,"));
    *id = U8(arg.substr(a, e - a));
    *times = n.empty() ? 0 : std::min(50, BotPurgeCount(n));
    return *times > 0;
}

void Ping(Bot& b, const J& d, const BotCmd& c) {   // one message per ping: Discord pings someone once per message, however often they're in it
    const std::string& guild = d["guild_id"].s;
    const bool dm = guild.empty(), app = dm && Slash(d) && d["context"].n != 1;   // app: a DM or group chat. The bot isn't in it: it can only add to its answer, 5 messages per command (Discord's limit)
    std::string id, out;
    int times = 0, done = 0;
    if (!PingWho(c.arg, &id, &times)) return Tell(b, d, L"`,ping @someone 5` pings a person or a role 5 times (50 at most).");
    bool role = false, open = false;   // open: anyone may ping that role
    if (!dm) {
        if (b.Rest("GET", "/guilds/" + guild + "/roles", "", &out) != 200) return Tell(b, d, L"The bot isn't in this server yet.\n" + GiveRights(b, d) + L", then try again.");
        if (id == guild) return Tell(b, d, L"Pick a person or a role, not @everyone.");
        for (auto& r : ParseJson(out).a) if (r["id"].s == id) { role = true; open = r["mentionable"].b; }
        if (role && !open && !(Rights(b, d) & 0x20008))   // Administrator, or Mention Everyone: without it the message shows the role but pings no one
            return Tell(b, d, L"The bot can't ping that role: it lacks **Mention @everyone, @here, and All Roles**.\n" + GiveRights(b, d) + L", or turn on \"Allow anyone to @mention this role\" in the role's settings.");
    }
    if (app) Tell(b, d, L"Pinging...");   // the first message after "thinking..." would take its place, and only the user would see it
    const int now = app ? std::min(times, 5) : times;
    std::string msg = "{\"content\":\"<@" + std::string(role ? "&" : "") + id + ">\",\"allowed_mentions\":{\"parse\":[],\"" + (role ? "roles" : "users") + "\":[\"" + id + "\"]}}";
    std::string to = app ? "/webhooks/" + b.app + "/" + d["token"].s : "/channels/" + d["channel_id"].s + "/messages";
    for (; done < now && !b.stop; done++) if (b.Patient("POST", to, msg) != 200) break;   // Discord sets the pace: about one a second
    Log("bot: ,ping sent %d of %d", done, times);
    if (b.stop) return;
    if (done < now) return Tell(b, d, L"Sent " + N(done) + L" of " + N(times) + L" pings, then Discord refused." + (dm ? L"" : L" The bot may lack **Send Messages** in this channel.\n" + GiveRights(b, d) + L", then try again."));
    if (done < times) return Tell(b, d, L"Pinged " + N(done) + L" times, " + N(times - done) + L" to go. In DMs and group chats Discord lets an app send 5 at a time.",
                                  Buttons(Button(1, ("Ping " + std::to_string(std::min(5, times - done)) + " more").c_str(), "ping " + id + " " + std::to_string(times - done))));
    if (Slash(d)) Tell(b, d, L"Pinged " + N(done) + (done == 1 ? L" time." : L" times."));   // typed: the pings are the answer
}

using ServerCmd = void (*)(Bot&, const J&, const BotCmd&);
ServerCmd ForUser(const BotCmd& c) { return c.name == L"purge" ? Purge : c.name == L"remove" ? Remove : c.name == L"ping" ? Ping : nullptr; }   // only for the user (Bot::Owner)

// ---------------------------------------------------------------- commands
bool SignsIn(const BotCmd& c) { return c.name == L"val" && Low(Trim(c.arg)) == L"signin"; }
Reply Do(Bot& b, const std::string& user, const BotCmd& c, bool slash) {
    std::wstring pre = slash ? L"/" : L",";
    auto card = [&](const BotCmd& q) {
#ifdef TD_SELFTEST
        if (b.fake) return b.closed && q.arg != L"shop featured" ? NoLogin(slash) : Say(q.arg);
#endif
        return Card(q, slash);
    };
    std::wstring tab;
    if (SignsIn(c) && b.Owner(user)) return Say(L"Type `/val signin`, with the /: that one only you can see.");
    if (c.name == L"val" && ShopTab(c.arg, &tab)) {
        bool me = b.Owner(user);
        tab = !me ? L"featured" : tab.empty() ? L"daily" : tab;   // the user's own shop: only for the user
        Reply r = card({L"val", L"shop " + tab});
        if (me) r.e.tabs = ShopTabs(tab);
        return r;
    }
    if (c.name == L"val" || c.name == L"dl" || c.name == L"ow") return card(c);
    if (c.name == L"roblox") return Roblox(b, c.arg);
    if (c.name == L"music") return Music(b, c.arg);
    if (c.name == L"cmds") {
        Reply r = Say(L"**Useful**\n`" + pre + L"cmds` this list\n`" + pre + L"p name` post a clip (no name: your newest)\n`" + pre + L"list words` find clips, then `" + pre + L"p 2`\n`" + pre +
                      L"game name` your newest clip from a game\n\n**Games**\n`" + pre + (slash ? L"val history" : L"val") + L" name#tag` last 10 Valorant matches\n`" +
                      pre + L"val profile name#tag` rank, win rate, KDA\n`" + pre + L"val match name#tag` scoreboard of the last match\n`" + pre + L"val shop` featured bundles in the shop now\n`" + pre +
                      (slash ? L"dl history" : L"dl") + L" name` last 10 Deadlock matches (Steam name, ID or profile link)\n`" + pre +
                      L"dl profile name` rank, win rate, heroes\n`" + pre + L"dl match name` both teams of the last match\n`" + pre +
                      (slash ? L"ow profile" : L"ow") + L" name#1234` Overwatch ranks, win rate, KDA (BattleTag, Steam name or Steam profile link)\n`" + pre +
                      L"ow comp name#1234` the same, competitive only\n`" + pre + L"ow heroes name#1234` most played heroes\n`" + pre +
                      L"roblox name` avatar and profile link\n\n**Other**\n`" + pre + L"music song` a song with a preview to play (no name: a random one)" +
                      L"\n`" + pre + L"gif` a picture or video as a GIF (attach it" + (slash ? L")" : L", or reply to one)") +
                      (!b.Owner(user) ? L"" : L"\n\n**Only you**\n`" + pre + L"val shop` also has your own daily skins and accessories (`/val signin`: sign in once, so the Riot Client can stay closed)\n`" + pre + L"purge` delete the last 500 messages here (`" + pre + L"purge 50`: the last 50)\n`" + pre + L"remove` delete every channel and role in your server\n`" + pre + L"ping @someone 5` ping a person or a role 5 times (50 at most; in DMs and group chats use `/ping`)"));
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
    std::wstring view;   // /val's, /dl's and /ow's subcommand
    for (auto& o : d["data"]["options"].a) {   // one text option, maybe inside a subcommand, or text and a number (/ping): the number goes last
        if (o["type"].n == 1) { view = W(o["name"].s); for (auto& s : o["options"].a) c->arg = Trim(W(s["value"].s)); }
        else if (o["value"].t == J::Num) c->arg = Trim(c->arg + L" " + N(o["value"].n));
        else c->arg = Trim(W(o["value"].s) + L" " + c->arg);
    }
    if (!view.empty() && view != L"history") c->arg = view + L" " + c->arg;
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

bool Slow(const BotCmd& c) { return c.name == L"val" || c.name == L"dl" || c.name == L"ow" || c.name == L"roblox" || c.name == L"music" || c.name == L"gif"; }   // asks other sites: can take a few seconds
bool OwnerOnly(const BotCmd& c) { return c.name == L"p" || c.name == L"list" || c.name == L"game"; }      // about the clips on a PC: only for the person whose PC it is

// ---------------------------------------------------------------- friends' clips: their /p, answered by their own tone deaf
// The bot passes the command on through ntfy.sh (not stored there: "Cache: no"), on a topic made from the Discord account that
// typed it. The tone deaf on that person's PC listens on the topic of the account signed in to Discord there, so there is
// nothing to link. It answers with the interaction's own token: the clip goes from their PC straight to Discord.
// Anyone can work out a topic and send to it, so the friend's side believes nothing it hears: Discord itself has to say that the
// command is this PC's person's and still unanswered (BotRelayOk), and it only ever posts to this app's interactions.
// ponytail: whoever listens on someone's topic can answer their /p instead (never get their clips). Closing that needs a
// key per person, confirmed once in Discord.
std::string Topic(const std::string& user) {
    std::string s = "tone deaf clips " + user, o = "td";
    BYTE h[32]; DWORD n = sizeof h;
    if (user.empty() || !CryptHashCertificate2(L"SHA256", 0, nullptr, (const BYTE*)s.data(), (DWORD)s.size(), h, &n)) return "";
    for (int i = 0; i < 16; i++) { char b[3]; snprintf(b, 3, "%02x", h[i]); o += b; }
    return o;
}
bool TokenOk(const std::string& t) {   // it becomes part of an address: nothing that could lead to another one
    return !t.empty() && t.size() < 1000 && std::all_of(t.begin(), t.end(), [](unsigned char ch) { return isalnum(ch) || ch == '-' || ch == '_' || ch == '='; });
}
bool Answered(const J& m) { return !m["content"].s.empty() || !m["embeds"].a.empty() || !m["attachments"].a.empty() || !m["components"].a.empty(); }

void Relay(std::shared_ptr<Bot> b, const std::string& user, const BotCmd& c, const std::string& token) {   // the bot's side
    std::string edit = "/webhooks/" + b->app + "/" + token + "/messages/@original", out;
    std::string ask = "{\"token\":" + Js(token) + ",\"cmd\":" + Jw(c.name) + ",\"arg\":" + Jw(c.arg.substr(0, 200)) + "}";   // ntfy takes 4 KB
    if (b->Web("https://ntfy.sh/" + Topic(user), &out, "Cache: no\r\nFirebase: no\r\n", ask) != 200) {
        b->Rest("PATCH", edit, Oops(L"Couldn't pass that on to your PC right now. Try again in a minute."));
        return;
    }
    b->Wait(15000);   // their PC says "Uploading..." within a few seconds
    if (b->stop || b->Rest("GET", edit, "", &out) != 200 || Answered(ParseJson(out))) return;
    b->Rest("PATCH", edit, Oops(L"No answer from tone deaf on your PC. This posts your own clips, so you need [tone deaf](" + std::wstring(kGetUrl) +
                                L") running on your PC, with this Discord account signed in to the Discord app there."));
}

void OnRelay(std::shared_ptr<Bot> b, J ask) {   // the friend's side: a /p for this PC's person
    BotCmd c{W(ask["cmd"].s), W(ask["arg"].s)};
    const std::string &token = ask["token"].s, edit = "/webhooks/" + b->app + "/" + token + "/messages/@original";
    if (!OwnerOnly(c) || !TokenOk(token)) return;
    { std::lock_guard<std::mutex> l(b->m); if (!b->answered.insert(token).second) return; }
    DiscordProbeUser();   // maybe someone else just signed in here
    auto mine = DiscordLocalUsers();
    std::string out;
    if (mine.empty() || b->Rest("GET", edit, "", &out) != 200 || !BotRelayOk(out, mine.back())) { Log("bot: ignored a command that isn't from this PC's Discord account"); return; }
    Log("bot: /%ls from this PC's Discord account", c.name.c_str());
    Reply r = Do(*b, mine.back(), c, true);
    std::string msg = Msg(r.e);
    if (r.clip.path.empty()) { b->Rest("PATCH", edit, msg + "}"); return; }
    Embed wait = r.e; wait.footer = L"Uploading...";   // shows at once: the bot is waiting to hear from this PC
    b->Rest("PATCH", edit, Msg(wait) + "}");
    std::wstring err;
    if (!b->Upload("PATCH", edit, msg, r.clip, &err, ClipCard(r.clip) + ",\"embeds\":[]")) b->Rest("PATCH", edit, Oops(L"Couldn't post " + Md(r.clip.name) + L": " + err));   // embeds: the "Uploading..." card has to go
}

// The friend's side: one long request to ntfy.sh that hears the bot's messages as they come (a line of JSON each,
// keepalives every 45 s). Reconnects with a growing pause. b->ws holds the open request, so Stop() can cut it.
void Listen(std::shared_ptr<Bot> b) {
    b->ses = WinHttpOpen(L"tone deaf", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    for (int backoff = 2; !b->stop;) {
        DiscordProbeUser();
        auto mine = DiscordLocalUsers();
        if (mine.empty()) { b->Status(L"Open the Discord app on this PC, so tone deaf knows which account is yours."); b->Wait(20000); continue; }
        const std::string me = mine.back();   // the account signed in last: others who once used this PC don't get its clips
        HINTERNET c = WinHttpConnect(b->ses, L"ntfy.sh", INTERNET_DEFAULT_HTTPS_PORT, 0);
        HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", W("/" + Topic(me) + "/json").c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
        { std::lock_guard<std::mutex> l(b->m); if (b->stop && r) { WinHttpCloseHandle(r); r = nullptr; } b->ws = r; }
        DWORD st = 0, sl = sizeof st;
        bool up = r && WinHttpSetTimeouts(r, 10000, 10000, 10000, 100000) && WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) &&
                  WinHttpReceiveResponse(r, nullptr) && WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &st, &sl, WINHTTP_NO_HEADER_INDEX) && st == 200;
        if (up) { Log("bot: waiting for this PC's /p"); b->Status(L"Ready. In Discord, /p and a clip name posts one of the clips on this PC. Only you can."); backoff = 2; }
        std::string buf;
        for (DWORD n = 0; up && !b->stop && WinHttpQueryDataAvailable(r, &n) && n;) {
            size_t at = buf.size(); DWORD got = 0;
            buf.resize(at + n);
            if (!WinHttpReadData(r, buf.data() + at, n, &got)) break;
            buf.resize(at + got);
            for (size_t nl; (nl = buf.find('\n')) != std::string::npos; buf.erase(0, nl + 1)) {
                J e = ParseJson(buf.substr(0, nl));
                if (e["event"].s == "message") std::thread(OnRelay, b, ParseJson(e["message"].s)).detach();
            }
            if (buf.size() > 65536) buf.clear();
            DiscordProbeUser();
            if (DiscordLocalUsers().back() != me) break;   // another account signed in here: listen for that one
        }
        { std::lock_guard<std::mutex> l(b->m); if (b->ws) { WinHttpCloseHandle(b->ws); b->ws = nullptr; } }
        if (c) WinHttpCloseHandle(c);
        if (b->stop) break;
        if (!up) b->Status(L"Can't reach ntfy.sh, which passes on your /p. Trying again...");
        b->Wait(backoff * 1000);
        backoff = std::min(60, backoff * 2);
    }
    if (b->ses) WinHttpCloseHandle(b->ses);
}

bool SignInWindow(Bot& b) {
#ifdef TD_SELFTEST
    if (b.fake) return b.signs;
#endif
    return b.Helper(L"--riot", 12 * 60000);
}
void RiotButton(Bot& b, const std::wstring& what, const std::string& cb, const std::string& edit) {   // a button on SignInCard
    auto say = [](const wchar_t* t) { return Msg(Say(t).e) + ",\"components\":[]}"; };   // its buttons go
    auto now = [&](const wchar_t* t) { b.Rest("POST", cb, "{\"type\":7,\"data\":" + say(t) + "}"); };
    if (what == L"riot never") { WritePrivateProfileStringW(L"Discord", L"riot_ask", L"0", Ini().c_str()); now(L"Okay, I won't ask again. If you change your mind: `/val signin`"); return; }
    static std::mutex one;   // one window at a time
    std::unique_lock<std::mutex> l(one, std::try_to_lock);
    if (!l) { now(L"The sign-in window is already open on your PC."); return; }
    if (what == L"riot out") {
        b.Rest("POST", cb, "{\"type\":6}");
        b.Rest("PATCH", edit, say(RiotForget() ? L"Signed out: the sign-in is deleted from your PC." : L"Couldn't delete the sign-in yet. Try again in a minute."));
        return;
    }
    if (!WebSignInHere()) { now(L"This needs Microsoft Edge WebView2 on your PC (Windows 11 has it built in)."); return; }
    now(L"A window with Riot's sign-in page is opening on your PC. Tick **Stay signed in** there. This message changes when you're done.");
    bool had = RiotSaved(), ok = SignInWindow(b);
    if (!ok && !had) RiotForget();
    b.Rest("PATCH", edit, say(ok ? L"**You're signed in.** Your shop works without the Riot Client now: press a tab on it, or type `/val shop`." : L"The window closed before you were signed in. `/val signin` opens it again."));
}
void OnInteraction(std::shared_ptr<Bot> b, J d) {
    std::string cb = "/interactions/" + d["id"].s + "/" + d["token"].s + "/callback", user;
    BotCmd c;
    bool read = ReadInteraction(d, &user, &c);
    int type = (int)d["type"].n;
    std::string edit = "/webhooks/" + b->app + "/" + d["token"].s + "/messages/@original";
    auto show = [&](const Reply& r) {   // the answer, in place of "thinking..." or of the message with the button
        std::string msg = Msg(r.e);
        std::wstring err;
        if (r.clip.path.empty()) b->Rest("PATCH", edit, msg + (type == 3 ? ",\"attachments\":[]}" : "}"));   // the last tab's picture goes
        else if (!b->Upload("PATCH", edit, msg, r.clip, &err, r.temp ? "" : ClipCard(r.clip))) b->Rest("PATCH", edit, Oops(L"Couldn't post " + Md(r.clip.name) + L": " + err));
        if (r.temp) DeleteFileW(r.clip.path.c_str());
        if (msg.find(kNoLogin) != std::string::npos && b->Owner(user) && RiotAsks()) b->Rest("POST", "/webhooks/" + b->app + "/" + d["token"].s, Msg(SignInCard(true)) + ",\"flags\":64}");   // only the user sees this one
    };
    if (type == 3) {   // a button: a tab under ",val shop" (the same message, with that tab's cards), one of SignInCard's, or the rest of a /ping
        std::wstring tab;
        c = {L"val", W(d["data"]["custom_id"].s)};
        bool riot = c.arg == L"riot in" || c.arg == L"riot out" || c.arg == L"riot never";
        bool ping = c.arg.rfind(L"ping ", 0) == 0;
        if (!riot && !ping && !ShopTab(c.arg, &tab)) return;
        if (!b->Owner(user)) { b->Rest("POST", cb, "{\"type\":4,\"data\":" + Msg(Say(L"Only the bot's owner can switch these tabs. `/val shop` shows you the featured bundles.").e) + ",\"flags\":64}}"); return; }
        if (riot) RiotButton(*b, c.arg, cb, edit);
        else if (ping) { b->Rest("POST", cb, "{\"type\":6}"); Ping(*b, d, {L"ping", c.arg.substr(5)}); }
        else { b->Rest("POST", cb, "{\"type\":6}"); show(Do(*b, user, c, true)); }   // 6: "got it", the cards change once they're looked up
        return;
    }
    if (!read) return;
    // /val, /dl, /ow, /roblox, /music and /cmds: anyone. Suggestions are this PC's clip names, so never for others.
    bool ok = (type != 4 && !OwnerOnly(c)) || b->Allowed(user), slow = Slow(c);
    if (type == 4) { b->Rest("POST", cb, "{\"type\":8,\"data\":{\"choices\":" + (ok ? Choices(d) : std::string("[]")) + "}}"); return; }
    if (type != 2) return;
    if (auto act = ForUser(c)) {
        b->Rest("POST", cb, "{\"type\":5,\"data\":{\"flags\":64}}");
        if (b->Owner(user)) act(*b, d, c); else Tell(*b, d, L"Only the bot's owner can use this.");
        return;
    }
    if (SignsIn(c)) { b->Rest("POST", cb, "{\"type\":4,\"data\":" + Msg(b->Owner(user) ? SignInCard() : Say(L"Only the bot's owner can use this.").e) + ",\"flags\":64}}"); return; }
    if (!ok) {   // someone else's clips: their own tone deaf answers (a list: only they see it)
        b->Rest("POST", cb, c.name == L"list" ? "{\"type\":5,\"data\":{\"flags\":64}}" : "{\"type\":5}");
        Relay(b, user, c, d["token"].s);
        return;
    }
    if (slow) b->Rest("POST", cb, "{\"type\":5}");   // Discord wants an answer within 3 s: "thinking...", then the card
    Reply r = c.name == L"gif" ? Gif(*b, d) : Do(*b, user, c, true);
    if (r.clip.path.empty() && !slow) { b->Rest("POST", cb, "{\"type\":4,\"data\":" + Msg(r.e) + (r.priv ? ",\"flags\":64}}" : "}}")); return; }
    if (!slow) b->Rest("POST", cb, "{\"type\":5}");   // "thinking..." while the clip uploads (Discord waits up to 15 minutes)
    show(r);
}
void OnMessage(std::shared_ptr<Bot> b, J d, BotCmd c) {
    const std::string &channel = d["channel_id"].s, &id = d["id"].s, &user = d["author"]["id"].s;
    if (auto act = ForUser(c)) { if (b->Owner(user)) act(*b, d, c); return; }   // anyone else's: stay quiet
    if (OwnerOnly(c) && !b->Allowed(user)) return;   // someone else's ",p": the same (",val" and the rest: anyone)
    std::string path = "/channels/" + channel + "/messages";
    b->Rest("POST", "/channels/" + channel + "/typing", "");   // "typing..." while it looks things up or uploads
    Reply r = c.name == L"gif" ? Gif(*b, d) : Do(*b, user, c, false);
    std::string to = ",\"message_reference\":{\"message_id\":\"" + id + "\",\"fail_if_not_exists\":false}", msg = Msg(r.e) + to;
    if (r.clip.path.empty()) { b->Rest("POST", path, msg + "}"); return; }
    std::wstring err;
    if (!b->Upload("POST", path, msg, r.clip, &err, r.temp ? "" : ClipCard(r.clip) + to)) b->Rest("POST", path, Oops(L"Couldn't post " + Md(r.clip.name) + L": " + err));
    if (r.temp) DeleteFileW(r.clip.path.c_str());
}

std::string Commands() {   // the / commands: in servers, the bot's DMs and group chats; for server and user installs
    auto opt = [](const char* n, const char* d, bool req, bool ac = true) {
        return std::string("{\"type\":3,\"name\":\"") + n + "\",\"description\":\"" + d + "\",\"required\":" + (req ? "true" : "false") + ",\"autocomplete\":" + (ac ? "true" : "false") + "}";
    };
    auto sub = [&](const char* n, const char* d, const char* who = "Riot ID with its tag, like name#1234") {   // /val history, /val profile, /val match: their own entries in Discord's list
        return std::string("{\"type\":1,\"name\":\"") + n + "\",\"description\":\"" + d + "\",\"options\":[" + opt("player", who, true, false) + "]}";
    };
    const char *steam = "Steam name, Steam ID or profile link", *btag = "BattleTag like Name#1234, Steam name or Steam profile link";
    auto cmd = [](const char* n, const char* d, const std::string& o) { return std::string("{\"type\":1,\"name\":\"") + n + "\",\"description\":\"" + d + "\",\"integration_types\":[0,1],\"contexts\":[0,1,2],\"options\":[" + o + "]}"; };
    return "[" + cmd("cmds", "What the bot can do", "") + "," +
           cmd("gif", "Turn a picture or video into a GIF", "{\"type\":11,\"name\":\"file\",\"description\":\"Picture or video, up to 32 MB (videos: the first 30 seconds)\",\"required\":true}") + "," +
           cmd("purge", "Delete the last messages in this channel (bot owner only)", "{\"type\":4,\"name\":\"amount\",\"description\":\"How many, 1 to 500 (empty: 500)\",\"min_value\":1,\"max_value\":500}") + "," +
           cmd("remove", "Delete every channel and role in your server (bot owner only)", opt("confirm", "Type yes to really do it. Leave it empty to see what would be deleted", false, false)) + "," +
           cmd("ping", "Ping a person or a role many times (bot owner only)", "{\"type\":9,\"name\":\"who\",\"description\":\"A person or a role\",\"required\":true},{\"type\":4,\"name\":\"amount\",\"description\":\"How many pings, 1 to 50\",\"required\":true,\"min_value\":1,\"max_value\":50}") + "," +
           cmd("p", "Post one of my clips", opt("clip", "Clip name, or a number from /list", false)) + "," +
           cmd("list", "Find my clips", opt("words", "Words in the clip name", false, false)) + "," +
           cmd("game", "Post my newest clip from a game", opt("game", "Game", true)) + "," +
           cmd("val", "Valorant stats", sub("history", "Last 10 matches") + "," + sub("profile", "Rank, win rate, KDA and more") + "," + sub("match", "Scoreboard of the last match") +
                                        ",{\"type\":1,\"name\":\"shop\",\"description\":\"Featured bundles in the shop now (the bot's owner: also daily skins and accessories)\"},{\"type\":1,\"name\":\"signin\",\"description\":\"See your own shop without the Riot Client, or sign out (bot owner only)\"}") + "," +
           cmd("dl", "Deadlock stats", sub("history", "Last 10 matches", steam) + "," + sub("profile", "Rank, win rate, heroes and more", steam) + "," + sub("match", "Both teams of the last match", steam)) + "," +
           cmd("ow", "Overwatch stats", sub("profile", "Ranks, win rate, KDA and more", btag) + "," + sub("comp", "The same, competitive only", btag) + "," + sub("heroes", "The 10 most played heroes", btag)) + "," +
           cmd("roblox", "A Roblox avatar and profile link", opt("username", "Roblox username", true, false)) + "," +
           cmd("music", "Find a song with a preview (none: a random one)", opt("song", "Song name", false, false)) + "]";
}

// "Add App" on the bot's profile: Discord's own setting for it adds only the / commands to a server, and the bot never joins.
// The change that makes it add the bot too, with all the rights its commands need, or "" when it already does. Discord may
// replace the whole setting, so what is there for user installs goes back in as it was.
std::string InstallFix(const J& app) {
    const J& all = app["integration_types_config"];
    if (all["0"].t != J::Obj) return "";   // server installs are off, or Discord didn't say
    std::string o;
    for (auto& kv : all.o) {
        if (kv.second.t != J::Obj) continue;
        const J& p = kv.second["oauth2_install_params"];
        unsigned long long rights = strtoull(p["permissions"].s.c_str(), nullptr, 10);
        std::string scopes;
        bool bot = false;
        for (auto& s : p["scopes"].a) { bot |= s.s == "bot"; scopes += (scopes.empty() ? "" : ",") + Js(s.s); }
        if (kv.first == "0") {
            if (bot && (rights & kBotRights) == kBotRights) return "";
            if (!bot) scopes += scopes.empty() ? "\"applications.commands\",\"bot\"" : ",\"bot\"";
            rights |= kBotRights;
        }
        o += (o.empty() ? "" : ",") + Js(kv.first) + ":" + (scopes.empty() ? "{}" : "{\"oauth2_install_params\":{\"scopes\":[" + scopes + "],\"permissions\":\"" + std::to_string(rights) + "\"}}");
    }
    return "{\"integration_types_config\":{" + o + "}}";
}

void OnReady(std::shared_ptr<Bot> b) {   // who owns the bot (always allowed), the / commands, and that it can be added to servers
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
    if (b->Rest("GET", "/applications/@me", "", &r) != 200) return;
    std::string fix = InstallFix(ParseJson(r));
    if (!fix.empty()) Log("bot: \"Add App\" now adds the bot with all its rights: %d", b->Rest("PATCH", "/applications/@me", fix));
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
                        b->app = d["application"]["id"].s; b->id = d["user"]["id"].s;
                        backoff = 2;
                        Log("bot: online as %s, in %d servers%s", b->me.c_str(), (int)d["guilds"].a.size(), b->content ? "" : " (Message Content off: / commands only)");
                        b->Status(L"Online as " + W(b->me) + (b->content ? L". Try ,p in a server or /p in any chat." :
                                  L". ,p needs Message Content (Developer Portal > Bot); /p works."));
                        std::thread(OnReady, b).detach();
                    } else if (t == "MESSAGE_CREATE" && !d["author"]["bot"].b) {
                        BotCmd cmd;
                        if (BotParse(W(d["content"].s), &cmd)) std::thread(OnMessage, b, d, cmd).detach();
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
Ctl& R() { static Ctl* c = new Ctl; return *c; }   // the friend side (Listen)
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

void RelayUpdate(bool on) {   // the friend side: listen while it's on
    Ctl& c = R();
    std::lock_guard<std::mutex> l(c.m);
    if (on == c.on) return;
    c.on = on;
    if (c.run) { c.run->Stop(); c.run.reset(); }
    if (!on) return;
    c.run = std::make_shared<Bot>();   // no token: it only answers interactions
    c.run->app = DiscordAppId();
    std::thread(Listen, c.run).detach();
}
bool BotRelayOk(const std::string& message_json, const std::string& me) {
    J m = ParseJson(message_json);
    const std::string &now = m["interaction_metadata"]["user"]["id"].s, &old = m["interaction"]["user"]["id"].s;   // old: its name before
    return !me.empty() && (now.empty() ? old : now) == me && !Answered(m);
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

int BotPurgeCount(const std::wstring& arg) {
    if (arg.empty()) return 500;
    if (arg.size() > 9 || !std::all_of(arg.begin(), arg.end(), [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; })) return 0;
    return std::min(500, _wtoi(arg.c_str()));
}
bool BotBulkOk(const std::string& id, const std::string& now_id) {   // an ID starts with the time it was made, in ms: Discord deletes in bulk up to 14 days back (an hour less, to be safe)
    auto ms = [](const std::string& s) { return (long long)(strtoull(s.c_str(), nullptr, 10) >> 22); };
    return ms(now_id) - ms(id) < (14 * 24 - 1) * 3600000LL;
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

std::string BotClipCard(const std::wstring& name, const std::wstring& game, double dur, int height, int fps, int64_t mtime) {
    Clip c; c.path = L"x.mp4"; c.name = name; c.game = game; c.dur = dur; c.height = height; c.fps = fps; c.mtime = mtime;
    J j = ParseJson(ClipCard(c) + "}");   // read back: it has to be sound JSON
    const J& box = j["components"].a.empty() ? J::None() : j["components"].a[0];
    std::string o = std::to_string((int)j["flags"].n);
    for (auto& p : box["components"].a) o += "|" + (p["type"].n == 12 && !p["items"].a.empty() ? p["items"].a[0]["media"]["url"].s : p["content"].s);
    return o;
}
bool BotReadInteraction(const std::string& json, std::wstring* user, BotCmd* c) {
    std::string u;
    bool ok = ReadInteraction(ParseJson(json), &u, c);
    *user = W(u);
    return ok;
}

static std::wstring TakeView(const std::wstring& arg, std::wstring* view, std::initializer_list<std::wstring> views = {L"profile", L"match"}) {   // "profile name" -> name, and view = profile
    std::wstring t;
    for (wchar_t ch : arg) if (ch != L'"' && ch != L'\u201c' && ch != L'\u201d') t += ch;
    t = Trim(t);
    view->clear();
    for (auto& w : views)
        if (Low(t.substr(0, w.size())) == w && (t.size() == w.size() || t[w.size()] == L' ')) { *view = w; return Trim(t.substr(w.size())); }
    return t;
}
static bool SteamWho(std::wstring t, std::wstring* who) {   // a Steam name, any kind of Steam ID, or a profile link -> name, account number or "id/custom-link-name"
    if (t.rfind(L"[U:1:", 0) == 0) t = t.substr(5, t.find(L']') - 5);
    size_t at = std::wstring::npos;
    for (const wchar_t* k : {L"/profiles/", L"/profile/", L"/id/"}) if (at == std::wstring::npos && (at = t.find(k)) != std::wstring::npos) {
        bool custom = k[1] == L'i';
        t = t.substr(at + wcslen(k));
        t = (custom ? L"id/" : L"") + t.substr(0, t.find_first_of(L"/?# "));
    }
    if (t.size() == 17 && t.rfind(L"7656119", 0) == 0 && std::all_of(t.begin(), t.end(), [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; }))   // SteamID64 -> account number
        t = std::to_wstring(_wcstoui64(t.c_str(), nullptr, 10) - 76561197960265728ull);
    *who = t;
    return !t.empty() && t != L"id/" && t.size() <= 64;
}
bool BotDlId(const std::wstring& arg, std::wstring* who, std::wstring* view) { return SteamWho(TakeView(arg, view), who); }
bool BotOwId(const std::wstring& arg, std::wstring* who, std::wstring* view) { return SteamWho(TakeView(arg, view, {L"profile", L"comp", L"heroes"}), who); }   // a BattleTag stays as it is

bool BotValId(const std::wstring& arg, std::wstring* name, std::wstring* tag, std::wstring* view) {   // [profile|match] "name#tag" (quotes optional)
    std::wstring t = TakeView(arg, view);
    size_t h = t.rfind(L'#');
    if (h == std::wstring::npos) return false;
    *name = Trim(t.substr(0, h)); *tag = Trim(t.substr(h + 1));
    return !name->empty() && !tag->empty();
}
std::wstring BotValLine(const std::string& match_json, const std::string& puuid) { ValStats st; ValRow r; return ValRead(ParseJson(match_json, true), puuid, r, st) ? ValText(r) : L""; }

std::wstring BotDlLine(const std::string& history_json) {
    auto v = DlRead(ParseJson(history_json));
    if (v.empty()) return L"";
    Sheet s; s.rows.push_back(DlLine(v[0], L"Haze", ""));
    return Plain(s);
}

// tone-deaf.exe --card <base>: one ",val", ",dl" or ",ow" (asked in base.req): the answer goes to base.json, its picture to base.png.
int BotRiotSignIn() { return RiotAccess(WebSignIn(kRiotAsk, kRiotDone, RiotDir(), L"Sign in to Riot", 10 * 60000)).empty() ? 1 : 0; }   // tone-deaf.exe --riot; 0 = signed in
int BotCard(const std::wstring& base, const std::wstring& valorant_key_blob) {
    J q = ParseJson(ReadAll(base + L".req"));
    std::wstring name = W(q["name"].s), arg = W(q["arg"].s);
    g_valkey = valorant_key_blob;
    Bot b;
    b.ses = WinHttpOpen(L"tone deaf", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!b.ses || (name != L"val" && name != L"dl" && name != L"ow")) return 2;
    Reply r = (name == L"val" ? Val : name == L"dl" ? Deadlock : Overwatch)(b, arg, q["slash"].b, base + L".png");
    WinHttpCloseHandle(b.ses);
    return WriteAll(base + L".json", EmbedJson(r.e)) ? 0 : 3;
}

#ifdef TD_SELFTEST
// ,purge, ,remove, ,ping and what ,gif picks, against a pretend Discord that keeps count. "" = all as it should be, else what went wrong.
std::string BotServerTest() {
    auto id = [](double days_ago, int n) { return std::to_string(((unsigned long long)((4000 - days_ago) * 86400000.0) << 22) + n); };
    const std::string cmd = id(0, 1);
    std::vector<std::string> msgs, chans, roles;   // msgs: newest first
    std::string said, owner_id = "me", perms = "268435472";
    int bulk = 0, single = 0, posted = 0, answer = 0; bool made = false, hidden = false;
    J sent, at_once, asked;   // the last message, what a / command or button answers right away, the message after that only the user sees
    std::vector<std::string> pings;
    bool waiting = false; int extra = 0;   // "thinking..." is still there; messages added to one answer
    auto b = std::make_shared<Bot>();
    auto drop = [](std::vector<std::string>& v, const std::string& x) { auto it = std::find(v.begin(), v.end(), x); if (it == v.end()) return false; v.erase(it); return true; };
    b->fake = [&](const std::string& method, const std::string& path, const std::string& body, std::string* out) {
        std::string last = path.substr(path.rfind('/') + 1), o = "[";
        if (last == "typing") return 204;
        if (method == "POST" && path == "/webhooks/" + b->app + "/t") {
            if (body.find("\"content\"") == std::string::npos) { asked = ParseJson(body); return 200; }
            if (waiting) { waiting = false; return 200; }   // it took the place of "thinking...": nobody else sees it
            if (++extra > 5) return 400;
            pings.push_back(body); return 200;
        }
        if (last == "callback") { J a = ParseJson(body); at_once = a["data"]; waiting = a["type"].n == 5; extra = 0; hidden = a["data"]["flags"].n == 64; answer = (int)a["type"].n; return 204; }
        if (method == "PATCH") { waiting = false; sent = ParseJson(body); said = sent["embeds"].a[0]["description"].s; return 200; }
        if (method == "POST" && last == "messages") posted++;
        auto item = [&](const std::string& s) { o += (o.size() > 1 ? "," : "") + s; };
        if (method == "GET" && path.rfind("/channels/", 0) == 0) {
            size_t max = atoi(path.c_str() + path.find("limit=") + 6), n = 0; std::string before = path.substr(path.find("before=") + 7);
            for (auto& m : msgs) if (strtoull(m.c_str(), nullptr, 10) < strtoull(before.c_str(), nullptr, 10) && n++ < max) item("{\"id\":\"" + m + "\"}");
            *out = o + "]"; return 200;
        }
        if (last == "bulk-delete") {
            J ids = ParseJson(body)["messages"];
            if (ids.a.size() < 2 || ids.a.size() > 100) return 400;
            for (auto& x : ids.a) if (!BotBulkOk(x.s, cmd)) return 400;
            for (auto& x : ids.a) drop(msgs, x.s);
            bulk++; return 204;
        }
        if (method == "POST" && last == "messages" && body.find("\"content\"") != std::string::npos) { sent = ParseJson(body); pings.push_back(body); return pings.size() > 40 ? 403 : 200; }
        if (method == "POST" && last == "messages") { sent = ParseJson(body); said = sent["embeds"].a[0]["description"].s; if (out) *out = "{\"id\":\"5\"}"; return 200; }
        if (method == "POST" && last == "channels") { made = true; chans.push_back("new"); *out = "{\"id\":\"new\"}"; return 201; }
        if (method == "DELETE" && path.find("/messages/") != std::string::npos) { if (drop(msgs, last)) single++; return 204; }
        if (method == "DELETE" && path.rfind("/channels/", 0) == 0) return last == "rules" ? 400 : drop(chans, last) ? 200 : 404;
        if (method == "DELETE") return last == "top" ? 403 : drop(roles, last) ? 204 : 404;
        if (last == "guilds?limit=200") { *out = "[{\"id\":\"g\",\"permissions\":\"" + perms + "\"}]"; return 200; }
        if (last == "channels") { for (auto& x : chans) item("{\"id\":\"" + x + "\"}"); *out = o + "]"; return 200; }
        for (auto& x : roles) item("{\"id\":\"" + x + "\",\"position\":" + (x == "top" ? "9" : "1") + ",\"managed\":" + (x == "bot" ? "true,\"tags\":{\"bot_id\":\"77\"}" : "false") + "}");
        *out = last == "roles" ? o + "]" : "{\"name\":\"S\",\"owner_id\":\"" + owner_id + "\",\"roles\":" + o + "]}"; return 200;
    };
    auto type = [&](const wchar_t* text, const char* who) {
        said.clear();
        BotCmd c;
        if (BotParse(text, &c)) OnMessage(b, ParseJson("{\"id\":\"" + cmd + "\",\"channel_id\":\"a\",\"guild_id\":\"g\",\"author\":{\"id\":\"" + who + "\"}}"), c);
    };
    auto reset = [&] { msgs.clear(); for (int i = 0; i < 620; i++) msgs.push_back(id(i < 250 ? 1 + i / 1000.0 : 20 + i / 1000.0, 0)); chans = {"a", "b", "c"}; roles = {"g", "bot", "r1", "r2"}; bulk = single = 0; made = false; };
    reset();
    type(L",purge", "me"); type(L",remove yes", "me"); type(L",remove yes", "");
    if (msgs.size() != 620 || chans.size() != 3 || !said.empty()) return "worked before the owner was known";
    if (!IsUser("main", "alt", {"old", "main"}) || !IsUser("alt", "alt", {"old", "main"}) || IsUser("old", "alt", {"old", "main"}) || IsUser("x", "alt", {}) || IsUser("", "", {""})) return "wrong idea of who the user is";
    b->owner = "me";
    type(L",purge", "friend"); type(L",remove", "friend"); type(L",remove yes", "friend");
    if (msgs.size() != 620 || chans.size() != 3 || roles.size() != 4 || !said.empty()) return "someone else could use them";
    type(L",purge all", "me");
    if (msgs.size() != 620) return ",purge with a wrong number deleted something";
    type(L",remove", "me");
    if (chans.size() != 3 || roles.size() != 4 || said.find("**3 channels** and **2 roles**") == std::string::npos) return ",remove didn't ask first: " + said;
    owner_id = "other"; type(L",remove yes", "me"); owner_id = "me";
    if (chans.size() != 3 || roles.size() != 4) return ",remove worked in someone else's server";
    perms = "16"; type(L",remove yes", "me"); perms = "268435472";
    if (chans.size() != 3 || roles.size() != 4) return ",remove started without the rights to finish";
    type(L",purge 3", "me");
    if (msgs.size() != 617 || msgs[0] != id(1 + 3 / 1000.0, 0)) return ",purge 3 left " + std::to_string(msgs.size());
    reset(); type(L",purge", "me");
    if (msgs.size() != 120 || bulk != 3 || single != 250 || said != "Deleted 500 messages.") return ",purge left " + std::to_string(msgs.size()) + ", bulk " + std::to_string(bulk) + ", single " + std::to_string(single) + ": " + said;
    type(L",remove YES", "me");
    if (!made || chans != std::vector<std::string>{"new"} || roles != std::vector<std::string>{"g", "bot"} || said.find("Done: deleted") != 0) return ",remove yes: " + said;
    reset(); chans.push_back("rules"); roles.push_back("top"); b->id = "77"; type(L",remove", "me");
    if (chans.size() != 4 || said.find("1 role is above the bot's own role") == std::string::npos) return ",remove didn't warn about a role above the bot's: " + said;
    type(L",remove yes", "me");
    if (chans.size() != 2 || roles.size() != 3 || said.find("except for 1 channel and 1 role.") == std::string::npos) return ",remove yes with leftovers: " + said;
    auto slash = [&](const char* name, const char* value, const char* who) {
        said.clear(); hidden = false; posted = 0;
        OnInteraction(b, ParseJson(std::string("{\"type\":2,\"token\":\"t\",\"id\":\"") + cmd + "\",\"channel_id\":\"a\",\"guild_id\":\"g\",\"member\":{\"user\":{\"id\":\"" + who + "\"}},\"data\":{\"name\":\"" + name +
                                   "\",\"options\":[" + (*value ? std::string("{\"name\":\"x\",\"type\":3,\"value\":") + value + "}" : "") + "]}}"));
    };
    reset(); slash("purge", "", "friend"); slash("remove", "\"yes\"", "friend");
    if (msgs.size() != 620 || chans.size() != 3 || roles.size() != 4 || !hidden || posted) return "someone else could use the / versions";
    b->app = "77"; perms = "0"; slash("remove", "\"yes\"", "me"); perms = "268435472";
    if (chans.size() != 3 || said.find("**Manage Channels** and **Manage Roles**.") == std::string::npos || said.find("client_id=77&") == std::string::npos || said.find("&permissions=268692496&guild_id=g)") == std::string::npos) return "/remove without rights: " + said;
    slash("purge", "3", "me");
    if (msgs.size() != 617 || !hidden || posted || said != "Deleted 3 messages.") return "/purge 3 left " + std::to_string(msgs.size()) + ": " + said;
    slash("remove", "", "me");
    if (chans.size() != 3 || roles.size() != 4 || !hidden || posted || said.find("**3 channels** and **2 roles**") == std::string::npos) return "/remove didn't ask first: " + said;
    slash("remove", "\"yes\"", "me");
    if (chans != std::vector<std::string>{"new"} || roles != std::vector<std::string>{"g", "bot"} || posted != 1 || said.find("Done: deleted") != 0) return "/remove yes: " + said;
    const std::string who = "100000000000000001", team = "100000000000000002", to_who = "{\"content\":\"<@" + who + ">\",\"allowed_mentions\":{\"parse\":[],\"users\":[\"" + who + "\"]}}",
                      to_team = "{\"content\":\"<@&" + team + ">\",\"allowed_mentions\":{\"parse\":[],\"roles\":[\"" + team + "\"]}}";
    auto pinged = [&](size_t n, const std::string& msg) { bool ok = pings.size() == n && std::all_of(pings.begin(), pings.end(), [&](auto& p) { return p == msg; }); pings.clear(); return ok; };
    reset(); roles.push_back(team);
    type(L",ping <@100000000000000001> 5", "friend"); slash("ping", ("\"" + who + "\"},{\"type\":4,\"value\":5").c_str(), "friend");
    if (!pinged(0, "")) return "someone else could use ,ping";
    for (const wchar_t* bad : {L",ping", L",ping <@100000000000000001>", L",ping <@100000000000000001> 0", L",ping <@100000000000000001> x", L",ping bob 5", L",ping @everyone 5", L",ping <#100000000000000001> 5", L",ping 5"}) { type(bad, "me"); if (!pinged(0, "") || said.find(",ping @someone 5") == std::string::npos) return "read as a ping: " + U8(bad); }
    type(L",ping <@100000000000000001>, 5", "me"); if (!pinged(5, to_who) || !said.empty()) return ",ping someone 5: " + said;
    type(L",ping <@!100000000000000001> 2", "me"); if (!pinged(2, to_who)) return ",ping with an old-style mention";
    type(L",ping <@&100000000000000002> 3", "me"); if (!pinged(0, "") || said.find("All Roles**") == std::string::npos) return ",ping pinged a role it can't: " + said;
    perms = "131072";
    type(L",ping <@&100000000000000002> 3", "me"); if (!pinged(3, to_team)) return ",ping a role 3 times: " + said;
    slash("ping", ("\"" + team + "\"},{\"type\":4,\"value\":4").c_str(), "me"); if (!pinged(4, to_team) || !hidden || said != "Pinged 4 times.") return "/ping a role 4 times: " + said;
    slash("ping", ("4},{\"type\":9,\"value\":\"" + who + "\"").c_str(), "me"); if (!pinged(4, to_who) || said != "Pinged 4 times.") return "/ping with the amount first: " + said;
    type(L",ping <@100000000000000001> 999", "me"); if (!pinged(41, to_who) || said.find("Sent 40 of 50") != 0) return ",ping didn't stop when refused, or at 50: " + said;
    perms = "268435472"; roles.clear();   // a DM or group chat: no server, and the bot isn't in it
    auto dm = [&](int type, const std::string& data, const char* user, int where) {
        said.clear(); sent = {}; hidden = false; answer = 0;
        OnInteraction(b, ParseJson("{\"type\":" + std::to_string(type) + ",\"token\":\"t\",\"id\":\"" + cmd + "\",\"channel_id\":\"a\",\"context\":" + std::to_string(where) + ",\"user\":{\"id\":\"" + user + "\"},\"data\":" + data + "}"));
    };
    auto ping_dm = [&](int n, const char* user, int where = 2) { dm(2, "{\"name\":\"ping\",\"options\":[{\"type\":9,\"value\":\"" + who + "\"},{\"type\":4,\"value\":" + std::to_string(n) + "}]}", user, where); };
    auto more = [&] { return sent["components"].a.empty() ? std::string() : sent["components"].a[0]["components"].a[0]["custom_id"].s; };
    ping_dm(3, "friend"); if (!pinged(0, "") || !hidden) return "someone else could use /ping in a group chat";
    ping_dm(3, "me"); if (!pinged(3, to_who) || !hidden || said != "Pinged 3 times." || !more().empty()) return "/ping in a group chat: " + said;
    ping_dm(12, "me"); if (!pinged(5, to_who) || said.find("Pinged 5 times, 7 to go.") != 0 || more() != "ping " + who + " 7") return "/ping 12 in a group chat: " + said + " " + more();
    dm(3, "{\"custom_id\":\"" + more() + "\"}", "friend", 2); if (!pinged(0, "") || answer != 4 || !hidden) return "someone else could press \"Ping more\"";
    dm(3, "{\"custom_id\":\"ping " + who + " 7\"}", "me", 2); if (!pinged(5, to_who) || answer != 6 || more() != "ping " + who + " 2") return "\"Ping 5 more\": " + said + " " + more();
    dm(3, "{\"custom_id\":\"" + more() + "\"}", "me", 2); if (!pinged(2, to_who) || said != "Pinged 2 times." || !more().empty()) return "\"Ping 2 more\": " + said + " " + more();
    ping_dm(12, "me", 1); if (!pinged(12, to_who) || said != "Pinged 12 times.") return "/ping in a DM with the bot: " + said;
    reset(); dm(2, "{\"name\":\"purge\",\"options\":[]}", "me", 2); if (msgs.size() != 620 || !hidden || said.find("**Shift**") == std::string::npos) return "/purge in a group chat: " + said;
    J list = ParseJson(Commands());
    for (const char* n : {"gif", "purge", "remove", "ping", "p", "cmds"}) if (std::none_of(list.a.begin(), list.a.end(), [&](const J& x) { return x["name"].s == n && x["options"].t == J::Arr; })) return "missing from the / menu: " + std::string(n);
    for (auto& x : list.a) for (auto& o : x["options"].a) if (x["description"].s.empty() || x["description"].s.size() > 100 || o["description"].s.empty() || o["description"].s.size() > 100) return "Discord would refuse the text of /" + x["name"].s;
    for (auto& x : list.a) if (x["integration_types"].a.size() != 2 || x["contexts"].a.size() != 3 || x["default_member_permissions"].t != J::Null) return "/" + x["name"].s + " doesn't show everywhere /p does";
    if (list.a.size() != std::size(kNames)) return "the / menu has " + std::to_string(list.a.size()) + " commands";
    auto fix = [](const std::string& cfg) { return InstallFix(ParseJson("{\"integration_types_config\":" + cfg + "}")); };
    const std::string cmds_only = R"({"oauth2_install_params":{"scopes":["applications.commands"],"permissions":"0"}})", both = R"({"oauth2_install_params":{"scopes":["applications.commands","bot"],"permissions":"268692496"}})", basic = R"({"oauth2_install_params":{"scopes":["applications.commands","bot"],"permissions":"117760"}})";
    if (fix("{\"0\":" + cmds_only + ",\"1\":" + cmds_only + "}") != "{\"integration_types_config\":{\"0\":" + both + ",\"1\":" + cmds_only + "}}") return "Add App: " + fix("{\"0\":" + cmds_only + ",\"1\":" + cmds_only + "}");
    if (fix("{\"0\":" + basic + "}") != "{\"integration_types_config\":{\"0\":" + both + "}}") return "Add App: basic rights stayed";
    if (fix("{\"0\":{},\"1\":{}}") != "{\"integration_types_config\":{\"0\":" + both + ",\"1\":{}}}" || !fix("{\"0\":" + both + ",\"1\":" + cmds_only + "}").empty() || !fix("{\"1\":{}}").empty() || !InstallFix(J{}).empty()) return "Add App: changed what it shouldn't";
    std::string u;
    BotCmd vs;
    if (!ReadInteraction(ParseJson(R"({"user":{"id":"me"},"data":{"name":"val","options":[{"type":1,"name":"shop"}]}})"), &u, &vs) || Low(Trim(vs.arg)) != L"shop") return "/val shop isn't read as the shop";
    Embed shop = ValShop(*b, ParseJson(R"({"data":[{"bundle_uuid":"none","bundle_price":5100,"seconds_remaining":60,"items":[{"name":"A Card","base_price":375},{"name":"A Vandal","base_price":1775}]},)"
                                       R"({"bundle_uuid":"none","bundle_price":900,"whole_sale_only":true,"seconds_remaining":60,"items":[{"name":"B Buddy","base_price":475}]}]})"), L"").e;
    if (shop.title != L"Featured bundles" || shop.desc.find(L"**Featured bundle** \u00b7 **5100 VP** \u00b7 ends <t:") != 0 || shop.desc.find(L":R>\nA Vandal 1775 \u00b7 A Card 375\n\n**") == std::wstring::npos ||
        shop.desc.find(L"only as a set") == std::wstring::npos || shop.desc.find(L"475") != std::wstring::npos) return ",val shop: " + U8(shop.desc);
    if (ValShop(*b, J{}, L"").e.desc.empty()) return ",val shop says nothing when there are no bundles";
    auto on = [&] { std::string o; for (auto& x : sent["components"].a.empty() ? sent["components"].a : sent["components"].a[0]["components"].a) o += x["custom_id"].s + (x["style"].n == 1 ? "*|" : "|"); return o; };
    auto press = [&](const char* tab, const char* who) {
        said.clear(); sent = {}; hidden = false; answer = 0;
        OnInteraction(b, ParseJson(std::string("{\"type\":3,\"token\":\"t\",\"id\":\"1\",\"member\":{\"user\":{\"id\":\"") + who + "\"}},\"data\":{\"component_type\":2,\"custom_id\":\"" + tab + "\"}}"));
    };
    for (const wchar_t* t : {L",val shop", L",val shop daily", L",val  SHOP  Accessories "}) { type(t, "friend"); if (said != "shop featured" || !on().empty()) return "someone else could see the user's shop: " + said; }
    slash("val", "\"shop daily\"", "friend");
    if (said != "shop featured" || !on().empty()) return "someone else could see the user's shop with /: " + said;
    press("shop daily", "friend");
    if (!said.empty() || answer != 4 || !hidden) return "someone else could press the tabs: " + said;
    type(L",val shop", "me");
    if (said != "shop daily" || on() != "shop daily*|shop accessories|shop featured|") return ",val shop for the user: " + said + " " + on();
    press("shop accessories", "me");
    if (said != "shop accessories" || answer != 6 || on() != "shop daily|shop accessories*|shop featured|") return "the accessories tab: " + said + " " + on();
    press("something else", "me");
    if (!said.empty() || answer) return "an unknown button did something";
    const J store = ParseJson(R"({"SkinsPanelLayout":{"SingleItemStoreOffers":[{"OfferID":"none","Cost":{"85ad13f7":1775}},{"OfferID":"none","Cost":{"85ad13f7":2175}}],"SingleItemOffersRemainingDurationInSeconds":60},)"
                              R"("AccessoryStore":{"AccessoryStoreOffers":[{"Offer":{"OfferID":"x","Cost":{"85ca954a":4000},"Rewards":[{"ItemTypeID":"d5f120f8-ff8c-4aac-92ea-f2b5acbe9475","ItemID":"none","Quantity":1}]}},{"Offer":{"Cost":{"85ca954a":5000},"Rewards":[{"ItemTypeID":"new"}]}}],"AccessoryStoreRemainingDurationInSeconds":60}})");
    shop = MyCards(*b, store, false, L"").e;
    if (shop.desc.find(L"New ones <t:") != 0 || shop.desc.find(L":R>\n**A new skin** \u00b7 1775 VP\n**A new skin** \u00b7 2175 VP") == std::wstring::npos || MyCards(*b, J{}, false, L"").e.desc.empty()) return "daily skins: " + U8(shop.desc);
    shop = MyCards(*b, store, true, L"").e;
    if (shop.desc.find(L"\n**A new accessory** \u00b7 4000 KC \u00b7 Spray\n**A new accessory** \u00b7 5000 KC \u00b7 Accessory") == std::wstring::npos) return "accessories: " + U8(shop.desc);
    for (const char* bad : {"", "x.example/", "na.example"}) if (ValMine(*b, J{}, bad, false, L"").e.desc.find(L"region") == std::wstring::npos) return "the Riot login could go to " + std::string(bad);
    if (RiotAccess(L"https://playvalorant.com/opt_in#access_token=a.B-1_c&x=1") != "a.B-1_c" || !RiotAccess(L"https://playvalorant.com/opt_in#error=no").empty() || !RiotAccess(L"x#access_token=a\r\nHost: b&").empty()) return "reads the wrong thing from Riot's page";
    if (!RiotSaved()) {   // signing in to Riot once (never on a copy that has a real sign-in)
        const wchar_t* key = L"riot_ask"; const std::wstring ini = Ini();
        auto has = [](const J& m) { std::string o; for (auto& row : m["components"].a) for (auto& x : row["components"].a) o += x["custom_id"].s + "|"; return o; };
        auto shows = [&](const J& m, const char* t) { return m["embeds"].a.size() == 1 && m["embeds"].a[0]["description"].s.find(t) != std::string::npos; };
        WritePrivateProfileStringW(L"Discord", key, nullptr, ini.c_str());
        b->closed = true; asked = {};
        slash("val", "\"shop\"", "friend");
        if (said != "shop featured" || asked.t == J::Obj) return "someone else was asked to sign in: " + said;
        slash("val", "\"shop\"", "me");
        if (said.find(kNoLogin) == std::string::npos || asked["flags"].n != 64 || has(asked) != "riot in|riot never|") return "no private prompt after /val shop: " + said + " " + has(asked);
        asked = {}; type(L",val shop", "me");
        if (asked.t == J::Obj || said.find("`/val signin`") == std::string::npos) return "a typed ,val shop: " + said;
        press("shop accessories", "me");
        if (has(asked) != "riot in|riot never|" || sent["attachments"].t != J::Arr || !sent["attachments"].a.empty()) return "no private prompt after a tab, or the last picture stayed";
        press("riot in", "friend");
        if (answer != 4 || !hidden || !said.empty()) return "someone else could sign in";
        press("riot in", "me");
        if (answer != 7 || !shows(at_once, "Stay signed in") || said.find("window closed") == std::string::npos || !has(sent).empty()) return "closing the sign-in window: " + said;
        b->signs = true; press("riot in", "me");
        if (said.find("You're signed in") == std::string::npos) return "signing in: " + said;
        press("riot never", "me"); asked = {}; slash("val", "\"shop\"", "me");
        if (asked.t == J::Obj) return "asked again after \"Don't show again\"";
        type(L",val shop", "me");
        if (said.find("signin") != std::string::npos) return "still mentions signing in after \"Don't show again\"";
        WritePrivateProfileStringW(L"Discord", key, nullptr, ini.c_str());
        slash("val", "\"signin\"", "friend");
        if (!hidden || answer != 4 || !has(at_once).empty() || !shows(at_once, "Only the bot's owner")) return "someone else could use /val signin";
        slash("val", "\"signin\"", "me");
        if (!hidden || answer != 4 || has(at_once) != "riot in|riot never|") return "/val signin: " + has(at_once);
        type(L",val signin", "me");
        if (said.find("`/val signin`") == std::string::npos) return ",val signin: " + said;
        CreateDirectoryW(RiotDir().c_str(), nullptr); WriteAll(RiotDir() + L"\\x", "x");
        slash("val", "\"signin\"", "me");
        if (has(at_once) != "riot in|riot out|") return "/val signin when signed in: " + has(at_once);
        asked = {}; slash("val", "\"shop\"", "me");
        if (has(asked) != "riot in|riot never|" || asked["embeds"].a[0]["title"].s.find("has ended") == std::string::npos) return "a sign-in that ran out: " + has(asked);
        press("riot out", "me");
        if (RiotSaved() || said.find("Signed out") != 0) return "signing out left the sign-in on the PC: " + said;
        b->closed = b->signs = false;
    }
    auto pick = [](const char* json) { return FindMedia(ParseJson(json)).url; };
    if (pick(R"({"token":"t","data":{"name":"gif","options":[{"type":11,"name":"file","value":"7"}],"resolved":{"attachments":{"7":{"content_type":"video/mp4","url":"https://cdn.discordapp.com/ephemeral-attachments/1/7/a.mp4"}}}}})") != "https://cdn.discordapp.com/ephemeral-attachments/1/7/a.mp4") return "/gif: attachment";
    if (pick(R"({"attachments":[{"content_type":"text/plain","url":"https://cdn.discordapp.com/a.txt"},{"content_type":"video/mp4","url":"https://cdn.discordapp.com/a.mp4"}],"referenced_message":{"attachments":[{"content_type":"image/png","url":"https://cdn.discordapp.com/b.png"}]}})") != "https://cdn.discordapp.com/a.mp4") return ",gif: attachment";
    if (pick(R"({"attachments":[],"referenced_message":{"components":[{"type":17,"components":[{"type":10},{"type":12,"items":[{"media":{"content_type":"video/mp4","url":"https://cdn.discordapp.com/c.mp4"}}]}]}]}})") != "https://cdn.discordapp.com/c.mp4") return ",gif: reply to a clip";
    if (pick(R"({"embeds":[{"image":{"url":"https://example.com/x.png","proxy_url":"https://images-ext-1.discordapp.net/x.png","height":5}}]})") != "https://images-ext-1.discordapp.net/x.png") return ",gif: linked picture";
    for (const char* bad : {"https://example.com/x.png", "http://cdn.discordapp.com/x.png", "https://cdn.discordapp.com@example.com/x.png", "https://cdn.discordapp.com.example.com/x.png", "https://images-ext-1.example.com/x.png"})
        if (!pick(("{\"attachments\":[{\"content_type\":\"image/png\",\"url\":\"" + std::string(bad) + "\"}]}").c_str()).empty()) return ",gif would open " + std::string(bad);
    return "";
}
#endif

// ---------------------------------------------------------------- for the updater (src/update.cpp): same HTTPS and JSON code
int WebGet(const std::string& url, std::string* out) {
    Bot b;
    b.ses = WinHttpOpen(L"tone deaf", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    int code = b.ses ? b.Web(url, out) : 0;
    if (b.ses) WinHttpCloseHandle(b.ses);
    return code;
}
bool ReadRelease(const std::string& json, std::wstring* version, std::string* url, std::string* sha256) {
    J r = ParseJson(json);
    std::string tag = r["tag_name"].s;
    if (tag.empty() || tag[0] != 'v') return false;
    for (auto& a : r["assets"].a) {
        std::string dig = a["digest"].s;
        if (a["name"].s != "tone-deaf-setup.exe" || dig.rfind("sha256:", 0) != 0 || dig.size() != 71) continue;   // no checksum: don't trust it
        *version = W(tag.substr(1)); *url = a["browser_download_url"].s; *sha256 = dig.substr(7);
        return url->rfind("https://github.com/soui1l/tone-deaf/releases/download/", 0) == 0;
    }
    return false;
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
