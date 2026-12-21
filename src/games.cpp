// Game detection, per-game profiles and the once-a-second policies (auto-record, inactivity pause, privacy pause).
// Detection is cheap by design: it only looks at the foreground window, and only inspects a process when that window
// changes. A process counts as a game if the user listed it, if it lives in a Steam/Epic/GOG/Xbox library folder, or
// if it covers a whole monitor and has a 3D API loaded (browsers and video players excluded).
#include "app.h"
#include "games.h"
#include "library.h"
#include <psapi.h>
#include <tlhelp32.h>
#include <shlobj.h>
#include <algorithm>

namespace {
std::wstring Lower(std::wstring s) { for (auto& c : s) c = towlower(c); return s; }
std::wstring FileName(const std::wstring& p) { return p.substr(p.find_last_of(L"\\/") + 1); }

const wchar_t* kNotGames[] = {L"explorer.exe", L"chrome.exe", L"msedge.exe", L"firefox.exe", L"opera.exe", L"brave.exe", L"vlc.exe",
                              L"mpc-hc64.exe", L"mpc-be64.exe", L"potplayermini64.exe", L"wmplayer.exe", L"video.ui.exe", L"teams.exe",
                              L"ms-teams.exe", L"powerpnt.exe", L"discord.exe", L"steam.exe", L"steamwebhelper.exe", L"epicgameslauncher.exe",
                              L"tao.exe", L"tone-deaf.exe", L"applicationframehost.exe", L"searchhost.exe", L"startmenuexperiencehost.exe", L"lockapp.exe",
                              L"shellexperiencehost.exe", L"textinputhost.exe", L"obs64.exe", L"medal.exe", L"code.exe", L"devenv.exe",
                              L"snippingtool.exe", L"screenclippinghost.exe", L"sharex.exe", L"photos.exe", L"microsoft.photos.exe", L"mspaint.exe",
                              L"magnify.exe", L"spotify.exe", L"claude.exe", L"slack.exe", L"notion.exe", L"obsidian.exe", L"whatsapp.exe",
                              L"telegram.exe", L"signal.exe", L"figma.exe"};   // full-screen overlays, viewers and desktop apps that use the GPU but aren't games

std::wstring ProcessPath(DWORD pid) {
    std::wstring r;
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t b[MAX_PATH * 2]; DWORD n = MAX_PATH * 2;
        if (QueryFullProcessImageNameW(p, 0, b, &n)) r = b;
        CloseHandle(p);
    }
    return r;
}

bool Has3D(DWORD pid) {
    HANDLE p = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!p) return false;
    HMODULE mods[1024]; DWORD need = 0; bool found = false;
    if (EnumProcessModulesEx(p, mods, sizeof mods, &need, LIST_MODULES_ALL)) {
        for (DWORD i = 0; i < std::min<DWORD>(need / sizeof(HMODULE), 1024) && !found; i++) {
            wchar_t n[MAX_PATH];
            if (GetModuleBaseNameW(p, mods[i], n, MAX_PATH)) {
                std::wstring l = Lower(n);
                found = l == L"d3d11.dll" || l == L"d3d12.dll" || l == L"vulkan-1.dll" || l == L"d3d9.dll" || l == L"opengl32.dll";
            }
        }
    }
    CloseHandle(p);
    return found;
}

bool InLibraryFolder(const std::wstring& path) {
    std::wstring l = Lower(path);
    return l.find(L"\\steamapps\\common\\") != std::wstring::npos || l.find(L"\\epic games\\") != std::wstring::npos ||
           l.find(L"\\gog galaxy\\games\\") != std::wstring::npos || l.find(L"\\gog games\\") != std::wstring::npos ||
           l.find(L"\\xboxgames\\") != std::wstring::npos || l.find(L"\\riot games\\") != std::wstring::npos ||
           l.find(L"\\ubisoft game launcher\\games\\") != std::wstring::npos || l.find(L"\\ea games\\") != std::wstring::npos;
}

bool CoversMonitor(HWND w) {
    RECT r; if (!GetWindowRect(w, &r)) return false;
    MONITORINFO mi{sizeof mi}; GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi);
    return r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top && r.right >= mi.rcMonitor.right && r.bottom >= mi.rcMonitor.bottom;
}

std::wstring FriendlyName(const std::wstring& path) {  // the exe's "File description", else its file name
    DWORD h = 0, n = GetFileVersionInfoSizeW(path.c_str(), &h);
    std::wstring name;
    if (n) {
        std::vector<BYTE> b(n);
        struct Lang { WORD lang, cp; }* tr = nullptr; UINT tl = 0;
        if (GetFileVersionInfoW(path.c_str(), 0, n, b.data()) && VerQueryValueW(b.data(), L"\\VarFileInfo\\Translation", (void**)&tr, &tl) && tl >= sizeof(Lang)) {
            wchar_t key[64]; swprintf(key, 64, L"\\StringFileInfo\\%04x%04x\\FileDescription", tr->lang, tr->cp);
            wchar_t* v = nullptr; UINT vl = 0;
            if (VerQueryValueW(b.data(), key, (void**)&v, &vl) && vl > 1) name = v;
        }
    }
    while (!name.empty() && name.back() == L' ') name.pop_back();
    if (name.empty() || name.size() > 48) { name = FileName(path); name = name.substr(0, name.find_last_of(L'.')); }
    return name;
}

HWND g_last_fg = nullptr;
DWORD g_game_pid = 0;
HANDLE g_game_proc = nullptr;
bool g_auto_started = false, g_privacy = false, g_idle = false;
}  // namespace

static void EndGame(App& a) {
    Log("game ended: %ls", a.current_game.c_str());
    if (g_auto_started && a.rec.Active()) a.StopRecording(false);
    g_auto_started = false;
    std::wstring old_exe = a.current_game_exe;
    a.current_game.clear(); a.current_game_exe.clear();
    if (g_game_proc) CloseHandle(g_game_proc);
    g_game_proc = nullptr; g_game_pid = 0;
    a.current_game_pid = 0;
    Library::Get().gaming = false;
    SetTimer(a.hwnd, 4, (std::max(a.s.seconds, a.s.long_seconds) + 30) * 1000, nullptr);   // once the game has left the buffer: trim (src/app.cpp)
    // back to the global settings if the profile had changed the engine
    auto it = std::find_if(a.s.profiles.begin(), a.s.profiles.end(), [&](auto& g) { return _wcsicmp(g.exe.c_str(), old_exe.c_str()) == 0; });
    // Game mode needs no restart here: the engine already falls back to the display when the game's window goes (and
    // returns to it if the game comes back). Restarting while that window capture was still live froze the recorder
    // (2026-12-19: status stuck on the game, settings and the clip hotkey ignored). Only a quality profile restarts.
    if (it != a.s.profiles.end() && (it->fps || it->height || it->video_kbps || it->seconds || it->mic >= 0 || it->system >= 0) && a.engine_on && !a.rec.Active()) {
        a.StopEngine(); if (a.s.replay) a.StartEngine();
    }
    a.hotkeys.Apply(a.hwnd, a.s, L"");
    OverlayUpdate(); MainWindowRefresh();
}

static void BeginGame(App& a, DWORD pid, const std::wstring& path) {
    std::wstring exe = FileName(path);
    auto it = std::find_if(a.s.profiles.begin(), a.s.profiles.end(), [&](auto& g) { return _wcsicmp(g.exe.c_str(), exe.c_str()) == 0; });
    if (it != a.s.profiles.end() && it->hidden) return;   // the user removed it from the library: not a game
    if (it == a.s.profiles.end()) {                        // first time: add it to the library with default settings
        GameProfile g; g.exe = exe; g.name = FriendlyName(path); g.path = path;
        a.s.profiles.push_back(g);
        SaveSettings(a.ini, a.s);
        it = a.s.profiles.end() - 1;
    } else if (it->path.empty()) { it->path = path; SaveSettings(a.ini, a.s); }
    a.current_game = it->name; a.current_game_exe = exe;
    g_game_pid = pid; a.current_game_pid = pid;
    g_game_proc = OpenProcess(SYNCHRONIZE, FALSE, pid);
    Library::Get().gaming = true;
    Log("game detected: %ls (%ls)", a.current_game.c_str(), path.c_str());
    bool engine_change = it->fps || it->height || it->video_kbps || it->seconds || it->mic >= 0 || it->system >= 0 ||
                         (a.s.source == L"window" && a.s.window.empty());   // Game mode: switch to this game's window
    if (engine_change && a.engine_on && !a.rec.Active()) { a.StopEngine(); a.StartEngine(); }   // apply the game's quality profile
    if (!it->hk_save.empty()) a.hotkeys.Apply(a.hwnd, a.s, it->hk_save);
    if ((it->auto_record || a.s.auto_record) && !a.rec.Active()) { a.StartRecording(); g_auto_started = a.rec.Active(); }
    OverlayUpdate(); MainWindowRefresh();
}

void PolicyTick() {
    App& a = TheApp();
    // 1. game ended?
    if (g_game_proc && WaitForSingleObject(g_game_proc, 0) != WAIT_TIMEOUT) EndGame(a);
    // 2. new foreground window: is it a game?
    HWND fg = GetForegroundWindow();
    std::wstring fg_exe;
    if (fg && fg != g_last_fg) {
        g_last_fg = fg;
        DWORD pid = 0; GetWindowThreadProcessId(fg, &pid);
        if (pid && pid != GetCurrentProcessId() && pid != g_game_pid) {
            std::wstring path = ProcessPath(pid), exe = Lower(FileName(path));
            bool listed = std::any_of(a.s.profiles.begin(), a.s.profiles.end(), [&](auto& g) { return !g.hidden && _wcsicmp(g.exe.c_str(), exe.c_str()) == 0; });
            bool blocked = std::any_of(std::begin(kNotGames), std::end(kNotGames), [&](const wchar_t* n) { return exe == n; });
            if (!path.empty() && !blocked && (listed || InLibraryFolder(path) || (CoversMonitor(fg) && Has3D(pid)))) {
                if (g_game_proc) EndGame(a);
                BeginGame(a, pid, path);
            }
        }
    }
    if (fg) { DWORD pid = 0; GetWindowThreadProcessId(fg, &pid); fg_exe = Lower(FileName(ProcessPath(pid))); }
    // 3. privacy apps in front -> pause (video frames stop, audio muted, recording paused)
    bool privacy = false;
    if (!a.s.privacy_apps.empty() && !fg_exe.empty()) {
        std::wstring list = Lower(a.s.privacy_apps);
        for (size_t p = 0; p <= list.size();) {
            size_t e = list.find(L',', p); if (e == std::wstring::npos) e = list.size();
            std::wstring t = list.substr(p, e - p); t.erase(0, t.find_first_not_of(L' ')); t.erase(t.find_last_not_of(L' ') + 1);
            if (!t.empty() && (t == fg_exe || t + L".exe" == fg_exe)) privacy = true;
            p = e + 1;
        }
    }
    // 4. inactivity: no keyboard/mouse input for N minutes (games count as activity while one is running)
    bool idle = false;
    if (a.s.inactive_min > 0 && a.current_game.empty()) {
        LASTINPUTINFO li{sizeof li};
        if (GetLastInputInfo(&li)) idle = GetTickCount() - li.dwTime > (DWORD)a.s.inactive_min * 60000;
    }
    bool pause = privacy || idle;
    if (pause != (g_privacy || g_idle)) {
        a.replay_paused = pause;
        a.video.SetPaused(pause);
        a.sys.SetGain(pause ? 0.f : a.s.system_vol / 100.f);
        a.mic.SetGain(pause || a.mic_muted ? 0.f : a.s.mic_vol / 100.f);
        if (a.game_audio) a.game_audio->SetGain(pause ? 0.f : a.s.game_vol / 100.f);
        if (a.discord_audio) a.discord_audio->SetGain(pause ? 0.f : a.s.discord_vol / 100.f);
        if (pause) a.PauseRecording(); else a.ResumeRecording();
        a.Notify(pause ? L"tone deaf paused" : L"tone deaf resumed", pause ? (privacy ? L"A privacy app is in front: nothing is being recorded." : L"No activity: recording paused until you're back.")
                                               : L"Recording again.");
        MainWindowRefresh();
    }
    g_privacy = privacy; g_idle = idle;
}

// ---------------------------------------------------------------- installed games (Games page, on demand)

namespace {
std::wstring RegStr(HKEY root, const wchar_t* key, const wchar_t* val) {
    wchar_t b[1024]; DWORD n = sizeof b;
    return RegGetValueW(root, key, val, RRF_RT_REG_SZ, nullptr, b, &n) == ERROR_SUCCESS ? b : L"";
}
std::string ReadAll(const std::wstring& p) {
    std::string s; FILE* f = _wfopen(p.c_str(), L"rb"); if (!f) return s;
    char b[16384]; size_t n; while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n); fclose(f); return s;
}
std::wstring W(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0); MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n); return w;
}
// "key" "value" pairs (Valve KeyValues) and "key": "value" (JSON) both work with this: find the quoted key, take the next quoted string.
std::string Quoted(const std::string& s, const std::string& key, size_t from = 0, size_t* end = nullptr) {
    size_t k = s.find("\"" + key + "\"", from);
    if (k == std::string::npos) return "";
    size_t a = s.find('"', k + key.size() + 2); if (a == std::string::npos) return "";
    size_t b = a + 1;
    std::string v;
    for (; b < s.size() && s[b] != '"'; b++) { if (s[b] == '\\' && b + 1 < s.size()) b++; v += s[b]; }
    if (end) *end = b;
    return v;
}
std::wstring BiggestExe(const std::wstring& dir, int depth = 0) {   // Steam doesn't record the exe: the biggest one is almost always the game
    std::wstring best; uint64_t best_size = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return L"";
    do {
        std::wstring n = fd.cFileName, l = Lower(n);
        if (n == L"." || n == L"..") continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth < 2 && l != L"redist" && l != L"_commonredist" && l != L"directx" && l != L"support") {
                std::wstring sub = BiggestExe(dir + L"\\" + n, depth + 1);
                uint64_t sz = 0; WIN32_FILE_ATTRIBUTE_DATA a;
                if (!sub.empty() && GetFileAttributesExW(sub.c_str(), GetFileExInfoStandard, &a)) sz = ((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow;
                if (sz > best_size) { best = sub; best_size = sz; }
            }
        } else if (l.size() > 4 && l.substr(l.size() - 4) == L".exe" && l.find(L"unins") == std::wstring::npos && l.find(L"crash") == std::wstring::npos &&
                   l.find(L"setup") == std::wstring::npos && l.find(L"redist") == std::wstring::npos && l.find(L"launcher") == std::wstring::npos) {
            uint64_t sz = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            if (sz > best_size) { best = dir + L"\\" + n; best_size = sz; }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return best;
}
}  // namespace

std::vector<InstalledGame> ScanInstalledGames() {
    std::vector<InstalledGame> out;
    // Steam
    std::wstring steam = RegStr(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath");
    for (auto& c : steam) if (c == L'/') c = L'\\';
    if (!steam.empty()) {
        std::string vdf = ReadAll(steam + L"\\steamapps\\libraryfolders.vdf");
        std::vector<std::wstring> libs = {steam};
        for (size_t p = 0;;) { size_t e; std::string path = Quoted(vdf, "path", p, &e); if (path.empty()) break; std::wstring w = W(path); for (auto& c : w) if (c == L'/') c = L'\\';
                               size_t d; while ((d = w.find(L"\\\\")) != std::wstring::npos) w.erase(d, 1); if (_wcsicmp(w.c_str(), steam.c_str()) != 0) libs.push_back(w); p = e + 1; }
        for (auto& lib : libs) {
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW((lib + L"\\steamapps\\appmanifest_*.acf").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) continue;
            do {
                std::string acf = ReadAll(lib + L"\\steamapps\\" + fd.cFileName);
                std::wstring name = W(Quoted(acf, "name")), dir = W(Quoted(acf, "installdir"));
                if (name.empty() || dir.empty() || name.find(L"Steamworks") != std::wstring::npos || name.find(L"Redistributable") != std::wstring::npos ||
                    name.find(L"Proton") == 0 || name.find(L"SteamVR") == 0) continue;
                std::wstring exe = BiggestExe(lib + L"\\steamapps\\common\\" + dir);
                if (!exe.empty()) out.push_back({name, FileName(exe), exe, L"Steam"});
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    // Epic Games Store
    {
        std::wstring dir = L"C:\\ProgramData\\Epic\\EpicGamesLauncher\\Data\\Manifests";
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((dir + L"\\*.item").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                std::string j = ReadAll(dir + L"\\" + fd.cFileName);
                std::wstring name = W(Quoted(j, "DisplayName")), loc = W(Quoted(j, "InstallLocation")), exe = W(Quoted(j, "LaunchExecutable"));
                for (auto& c : exe) if (c == L'/') c = L'\\';
                if (!name.empty() && !exe.empty()) out.push_back({name, FileName(exe), loc + L"\\" + exe, L"Epic"});
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    // GOG
    HKEY gog;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\GOG.com\\Games", 0, KEY_READ, &gog) == ERROR_SUCCESS) {
        wchar_t sub[256];
        for (DWORD i = 0; RegEnumKeyW(gog, i, sub, 256) == ERROR_SUCCESS; i++) {
            std::wstring key = std::wstring(L"SOFTWARE\\WOW6432Node\\GOG.com\\Games\\") + sub;
            std::wstring name = RegStr(HKEY_LOCAL_MACHINE, key.c_str(), L"gameName"), exe = RegStr(HKEY_LOCAL_MACHINE, key.c_str(), L"exe");
            if (!name.empty() && !exe.empty()) out.push_back({name, FileName(exe), exe, L"GOG"});
        }
        RegCloseKey(gog);
    }
    std::sort(out.begin(), out.end(), [](auto& a, auto& b) { return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0; });
    out.erase(std::unique(out.begin(), out.end(), [](auto& a, auto& b) { return _wcsicmp(a.exe.c_str(), b.exe.c_str()) == 0; }), out.end());
    return out;
}

// Discord plays voice chat from child processes of its main Discord.exe; process loopback of the root includes them.
DWORD FindDiscordPid() {
    static DWORD cached = 0;
    static int64_t at = 0;
    if (Now100ns() - at < 50000000 && (!cached || [] (DWORD p) { HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, p); bool alive = h && WaitForSingleObject(h, 0) == WAIT_TIMEOUT; if (h) CloseHandle(h); return alive; }(cached)))
        return cached;
    at = Now100ns(); cached = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    std::vector<PROCESSENTRY32W> ds;
    PROCESSENTRY32W pe{sizeof pe};
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        std::wstring n = Lower(pe.szExeFile);
        if (n == L"discord.exe" || n == L"discordptb.exe" || n == L"discordcanary.exe") ds.push_back(pe);
    }
    CloseHandle(snap);
    for (auto& p : ds) {
        bool child = std::any_of(ds.begin(), ds.end(), [&](auto& q) { return q.th32ProcessID == p.th32ParentProcessID; });
        if (!child) { cached = p.th32ProcessID; break; }
    }
    return cached;
}
