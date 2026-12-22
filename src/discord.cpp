// Discord Rich Presence (Settings > Discord): "TAO" on the user's Discord profile, with the game and what TAO is
// doing. Talks only to the Discord app on this PC through its local pipe (\\.\pipe\discord-ipc-N); TAO itself makes
// no internet connection. Protocol: frames of {int32 opcode, int32 length, UTF-8 JSON}; 0 handshake, 1 command, 2 close.
#include "common.h"
#include <algorithm>
#include <cstdio>

std::string DiscordActivityJson(const DiscordState& s);

namespace {
constexpr const char* kAppId = "1583451939943751702";   // the "TAO" application in the Discord Developer Portal

// Never destroyed: the worker is detached and may still be waiting when the process exits (Discord clears the
// activity itself when our pid goes away).
struct Shared { std::mutex m; std::condition_variable cv; DiscordState want; bool changed = false, started = false; };
Shared& G() { static Shared* g = new Shared; return *g; }

std::string U8(const std::wstring& w) {
    std::string s(WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), (int)s.size(), nullptr, nullptr);
    return s;
}
std::string Json(const std::wstring& w) {   // quoted JSON string
    std::string o = "\"";
    for (unsigned char c : U8(w)) {
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
        else if (c < 0x20) { char b[8]; snprintf(b, 8, "\\u%04x", c); o += b; }
        else o += (char)c;
    }
    return o + "\"";
}

struct Pipe {
    HANDLE h = INVALID_HANDLE_VALUE;
    bool Open() {
        for (int i = 0; i < 10 && h == INVALID_HANDLE_VALUE; i++) {
            wchar_t n[40]; swprintf(n, 40, L"\\\\.\\pipe\\discord-ipc-%d", i);
            h = CreateFileW(n, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        }
        return h != INVALID_HANDLE_VALUE;
    }
    void Close() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); h = INVALID_HANDLE_VALUE; }
    bool Send(int op, const std::string& json) {
        std::string f(8 + json.size(), '\0');
        int32_t hd[2] = {op, (int32_t)json.size()};
        memcpy(f.data(), hd, 8); memcpy(f.data() + 8, json.data(), json.size());
        DWORD n = 0;
        return WriteFile(h, f.data(), (DWORD)f.size(), &n, nullptr) && n == f.size();
    }
    bool Recv(std::string* out) {   // one reply frame (Discord answers every frame we send)
        int32_t hd[2]; DWORD n = 0;
        if (!ReadFile(h, hd, 8, &n, nullptr) || n != 8 || hd[1] < 0 || hd[1] > (1 << 20)) return false;
        out->assign(hd[1], '\0');
        for (DWORD got = 0; got < (DWORD)hd[1]; got += n)
            if (!ReadFile(h, out->data() + got, hd[1] - got, &n, nullptr) || !n) return false;
        return hd[0] != 2;   // 2 = Discord closed the connection
    }
};

// Who's signed in to the Discord app on this PC (the handshake's READY says): the clip bot answers only them, because
// the clips it posts are the ones on this PC. Remembered in cache\discord-users.txt for when Discord is closed.
std::mutex g_um;
std::vector<std::string> g_users;
bool g_users_loaded = false;
std::wstring UsersFile() { return ExeDir() + L"\\cache\\discord-users.txt"; }
void LoadUsers() {   // under g_um
    if (g_users_loaded) return;
    g_users_loaded = true;
    if (FILE* f = _wfopen(UsersFile().c_str(), L"r")) {
        char line[64];
        while (fgets(line, sizeof line, f)) { std::string id; for (char* c = line; *c >= '0' && *c <= '9'; c++) id += *c; if (id.size() >= 5) g_users.push_back(id); }
        fclose(f);
    }
}
void LearnUser(const std::string& ready) {
    size_t u = ready.find("\"user\":"), i = u == std::string::npos ? u : ready.find("\"id\":\"", u);
    if (i == std::string::npos) return;
    std::string id;
    for (i += 6; i < ready.size() && ready[i] >= '0' && ready[i] <= '9'; i++) id += ready[i];
    if (id.size() < 5) return;
    std::lock_guard<std::mutex> l(g_um);
    LoadUsers();
    if (!g_users.empty() && g_users.back() == id) return;
    std::erase(g_users, id);
    g_users.push_back(id);   // the latest is last
    CreateDirectoryW((ExeDir() + L"\\cache").c_str(), nullptr);
    if (FILE* f = _wfopen(UsersFile().c_str(), L"w")) { for (auto& u : g_users) fprintf(f, "%s\n", u.c_str()); fclose(f); }
    Log("discord: learned this PC's Discord account");
}

void Worker() {
    Pipe p;
    DiscordState shown; bool have_shown = false;
    int64_t last_send = 0, last_try = 0;
    for (int nonce = 1;; nonce++) {   // runs for the life of the recorder
        DiscordState want;
        {
            std::unique_lock<std::mutex> l(G().m);
            G().cv.wait_for(l, std::chrono::seconds(15), [] { return G().changed; });
            G().changed = false;
            want = G().want;
        }
        if (have_shown && want == shown && p.h != INVALID_HANDLE_VALUE) continue;
        if (!want.on && p.h == INVALID_HANDLE_VALUE) { shown = want; have_shown = true; continue; }
        int64_t now = GetTickCount64();
        if (p.h == INVALID_HANDLE_VALUE) {
            if (now - last_try < 15000 && last_try) continue;   // Discord not running: look again every 15 s
            last_try = now;
            std::string r;
            if (!p.Open()) continue;
            if (!p.Send(0, std::string("{\"v\":1,\"client_id\":\"") + kAppId + "\"}") || !p.Recv(&r)) { p.Close(); continue; }
            Log("discord: connected");
            LearnUser(r);
            have_shown = false;
        }
        if (now - last_send < 4000) {   // Discord allows 5 updates per 20 s: wait out the rest, then send the latest
            Sleep((DWORD)(4000 - (now - last_send)));
            std::lock_guard<std::mutex> l(G().m); want = G().want;
        }
        std::string cmd = "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":" + std::to_string(GetCurrentProcessId()) +
                          ",\"activity\":" + DiscordActivityJson(want) + "},\"nonce\":\"" + std::to_string(nonce) + "\"}";
        std::string r;
        if (!p.Send(1, cmd) || !p.Recv(&r)) { Log("discord: disconnected"); p.Close(); have_shown = false; continue; }
        if (r.find("\"evt\":\"ERROR\"") != std::string::npos) Log("discord: %s", r.substr(0, 300).c_str());
        last_send = GetTickCount64();
        shown = want; have_shown = true;
        if (!want.on) { p.Send(2, "{}"); p.Close(); }   // turned off: activity cleared, let go of the pipe
    }
}
}  // namespace

std::string DiscordActivityJson(const DiscordState& s) {
    if (!s.on) return "null";
    std::string a = "{\"details\":\"xoxo\"";   // like the user's card: "xoxo" under the app's name, the timer, the button
    if (s.since > 0) a += ",\"timestamps\":{\"start\":" + std::to_string(s.since * 1000) + "}";   // milliseconds
    a += ",\"assets\":{\"large_image\":\"tao\",\"large_text\":\"tao: clip your games\"}";
    if (s.url.rfind(L"https://", 0) == 0 && s.url.size() < 500 && s.url.find_first_of(L" \"") == std::wstring::npos)
        a += ",\"buttons\":[{\"label\":\"use tone deaf\",\"url\":" + Json(s.url) + "}]";
    return a + "}";
}

void DiscordUpdate(const DiscordState& s) {
    std::lock_guard<std::mutex> l(G().m);
    if (!G().started) { if (!s.on) return; G().started = true; std::thread(Worker).detach(); }
    if (s == G().want) return;
    G().want = s; G().changed = true;
    G().cv.notify_one();
}

const char* DiscordAppId() { return kAppId; }

std::vector<std::string> DiscordLocalUsers() { std::lock_guard<std::mutex> l(g_um); LoadUsers(); return g_users; }

bool DiscordProbeUser() {   // a quick handshake just to see who's signed in (for when the profile status is off)
    { std::lock_guard<std::mutex> l(G().m); if (G().started && G().want.on) return false; }   // the status connection learns it
    static std::atomic<int64_t> next{0}; static std::atomic<bool> ok{false};   // Discord lets the third one in a row wait 30 s: until then, the last answer
    int64_t due = next, now = GetTickCount64();
    if (now < due || !next.compare_exchange_strong(due, now + 30000)) return ok;
    Pipe p;
    std::string r;
    ok = p.Open() && p.Send(0, std::string("{\"v\":1,\"client_id\":\"") + kAppId + "\"}") && p.Recv(&r);
    p.Close();
    if (ok) LearnUser(r);
    return ok;
}

bool DiscordRunning() { return GetFileAttributesW(L"\\\\.\\pipe\\discord-ipc-0") != INVALID_FILE_ATTRIBUTES; }
