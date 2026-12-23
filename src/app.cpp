// TAO.exe: tray app + window. Always-on recorder (instant replay, file recording, screenshots, hotkeys); the window
// (library, editor, settings) opens on demand and frees everything when closed.
//   TAO.exe                            start (window, or tray only if "start minimized" is on)
//   TAO.exe --minimized                start in the tray (used by "Launch on Windows startup")
//   TAO.exe --bench <sec> <out.json>   headless: record N seconds, write CPU/RAM/frame stats (bench/medal)
//   TAO.exe --selftest <out.txt>       record, save a clip, read it back with Windows' demuxer, PASS/FAIL
//   TAO.exe --shrink <in> <out> <bytes> the clip bot: a copy of a clip under Discord's upload limit
//   TAO.exe --gif <in> <out> <bytes>    the clip bot: a picture or video as a GIF under that size
//   TAO.exe --card <base>              the clip bot: one stats card (,val ,dl ,ow), asked in base.req, answered in base.json + base.png
#include "app.h"
#include "library.h"
#include <shellapi.h>
#include <shlobj.h>
#include <psapi.h>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <ctime>

static std::wstring g_dir;
static std::mutex g_log_m;
const std::wstring& ExeDir() { return g_dir; }

void Log(const char* fmt, ...) {
    char msg[1024];
    va_list ap; va_start(ap, fmt); vsnprintf(msg, sizeof msg, fmt, ap); va_end(ap);
    SYSTEMTIME t; GetLocalTime(&t);
    std::lock_guard<std::mutex> l(g_log_m);
    std::wstring path = g_dir + L"\\tone-deaf.log";
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa) && fa.nFileSizeLow > (4u << 20))  // keep the log small
        MoveFileExW(path.c_str(), (g_dir + L"\\tone-deaf.old.log").c_str(), MOVEFILE_REPLACE_EXISTING);
    if (FILE* f = _wfopen(path.c_str(), L"a")) {
        fprintf(f, "%02d:%02d:%02d.%03d %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, msg);
        fclose(f);
    }
}

static App* g_app = nullptr;
App& TheApp() { return *g_app; }
bool AppReady() { return g_app && g_app->hwnd; }

namespace {
UINT g_taskbar_created = 0;
enum { kMenuOpen = 200, kMenuSave, kMenuRec, kMenuPause, kMenuShot, kMenuFolder, kMenuExit };
int64_t g_last_cpu = 0, g_last_t = 0;
uint64_t g_last_bytes = 0, g_last_rec_bytes = 0;
int64_t g_last_frames = 0, g_last_dropped = 0;

std::wstring Sanitize(std::wstring s) {
    for (auto& c : s) if (wcschr(L"\\/:*?\"<>|", c) || c < 32) c = L'_';
    while (!s.empty() && (s.back() == L' ' || s.back() == L'.')) s.pop_back();
    return s.empty() ? L"tone deaf" : s;
}

int64_t ProcessCpu() {
    FILETIME c, e, k, u; GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    return (((int64_t)k.dwHighDateTime << 32) | k.dwLowDateTime) + (((int64_t)u.dwHighDateTime << 32) | u.dwLowDateTime);
}

void SetStartup(bool on) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE | KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return;
    if (on) {
        wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring v = L"\"" + std::wstring(exe) + L"\" --minimized";
        RegDeleteValueW(k, L"TAO");   // the name before 0.2.1
        RegSetValueExW(k, L"tone deaf", 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
    } else { RegDeleteValueW(k, L"tone deaf"); RegDeleteValueW(k, L"TAO"); }
    RegCloseKey(k);
}
}  // namespace

// ---------------------------------------------------------------- engine

Settings App::Effective() const {
    Settings e = s;
    for (auto& g : s.profiles) {
        if (current_game_exe.empty() || _wcsicmp(g.exe.c_str(), current_game_exe.c_str()) != 0) continue;
        if (g.fps) e.fps = g.fps;
        if (g.height) { e.width = (g.height * 16 / 9) & ~1; e.height = g.height; }
        if (g.video_kbps) e.video_kbps = g.video_kbps;
        if (g.seconds) e.seconds = g.seconds;
        if (g.mic >= 0) e.mic = g.mic != 0;
        if (g.system >= 0) e.system_audio = g.system != 0;
        if (!g.shot_format.empty()) e.shot_format = g.shot_format;
    }
    if (e.source == L"window" && e.window.empty()) e.window = current_game_exe;   // "the game's window"
    return e;
}

void LogMem(const std::wstring& what) {
    PROCESS_MEMORY_COUNTERS_EX pm{}; GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pm, sizeof pm);
    size_t ring = 0;
    if (g_app) { ring = g_app->video.track.ring.Bytes(); for (Track* t : g_app->audio) ring += t->ring.Bytes(); }
    Log("mem %-22ls private %4.0f MB = replay buffer %3.0f MB + rest %4.0f MB  (working set %4.0f MB)", what.c_str(),
        pm.PrivateUsage / 1048576.0, ring / 1048576.0, (pm.PrivateUsage - ring) / 1048576.0, pm.WorkingSetSize / 1048576.0);
}

// Memory touched only at start-up (driver/encoder set-up, the GPU's frame surfaces on integrated graphics) stays in
// the working set until Windows needs it; handing it back right away drops TAO from ~140 MB to ~10 MB + the replay
// buffer in Task Manager. Nothing in use is freed: pages TAO touches again come straight back.
static void TrimMemory() { SetProcessWorkingSetSizeEx(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1, 0); }

HRESULT App::StartEngine() {
    if (engine_on) return S_OK;
    Settings e = Effective();
    engine_error.clear();
    video.notify = hwnd;
    HRESULT hr = video.Start(e);
    if (FAILED(hr)) {
        engine_error = L"Recording could not start (error 0x" + [&] { wchar_t b[16]; swprintf(b, 16, L"%08lX", (unsigned long)hr); return std::wstring(b); }() +
                       L"). Details are in tone-deaf.log next to tone-deaf.exe.";
        Log("engine start failed 0x%08lx", (unsigned long)hr);
        return hr;
    }
    audio.clear(); audio_names.clear();
    if (e.system_audio) { sys.stats = &video.stats; sys.Start(AudioSource::kSystem, e); audio.push_back(&sys.track); audio_names.push_back(L"System audio"); }
    if (e.mic) { mic.stats = &video.stats; mic.Start(AudioSource::kMic, e); audio.push_back(&mic.track); audio_names.push_back(L"Microphone"); }
    if (e.game_track) {
        game_audio = std::make_unique<AudioSource>(); game_audio->stats = &video.stats;
        game_audio->Start(AudioSource::kProcess, e, [this] { return current_game_pid.load(); });
        audio.push_back(&game_audio->track); audio_names.push_back(L"Game");
    }
    if (e.discord_track) {
        discord_audio = std::make_unique<AudioSource>(); discord_audio->stats = &video.stats;
        discord_audio->Start(AudioSource::kProcess, e, [] { return FindDiscordPid(); });
        audio.push_back(&discord_audio->track); audio_names.push_back(L"Discord");
    }
    engine_on = true;
    engine_since = Now100ns();
    rec.want_keyframe = [this] { video.ForceKeyframe(); };
    UpdateTray();
    SetTimer(hwnd, 4, 3000, nullptr);   // trim once the encoder has warmed up
    return S_OK;
}

void App::StopEngine() {
    if (rec.Active()) StopRecording(false);
    if (!engine_on) return;
    // A restart that hangs freezes the recorder: if it's slow, the log says at which step.
    auto step = std::make_shared<std::atomic<const char*>>("waiting for a clip to finish saving");
    std::thread([step] {
        for (int i = 0; i < 80 && *step; i++) Sleep(100);
        if (const char* s = *step) Log("engine stop is slow (8 s): %s", s);
    }).detach();
    while (saving) Sleep(10);  // never cut a clip in half
    *step = "stopping the audio";
    game_audio.reset(); discord_audio.reset();
    sys.Stop(); mic.Stop();
    *step = "stopping the video";
    video.Stop();
    *step = nullptr;
    // fresh objects: the rings and encoder state start clean on the next start
    video.~VideoEngine(); new (&video) VideoEngine();
    sys.~AudioSource(); new (&sys) AudioSource();
    mic.~AudioSource(); new (&mic) AudioSource();
    audio.clear(); audio_names.clear();
    engine_on = false;
    UpdateTray();
}

void App::Apply(const Settings& ns) {
    Settings old = s;
    s = ns;
    if (tray && old.ui_theme != s.ui_theme) {   // the tray icon follows the ASCII theme
        nid.hIcon = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(ThemeIconRes(s.ui_theme)), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }
    if (s.codec != L"hevc" && s.codec != L"av1") s.codec = L"h264";
    s.hevc = s.codec == L"hevc";
    s.games.clear();
    for (auto& g : s.profiles) if (g.capture && !g.hidden) s.games.push_back(g.exe);
    s.hotkey = s.Hotkey(L"save");
    SaveSettings(ini, s);
    if (remote) { LinkSend(false, kCmdReload, L""); return; }   // the recorder applies what changed
    bool restart = old.fps != s.fps || old.width != s.width || old.height != s.height || old.video_kbps != s.video_kbps ||
                   old.keyframe_sec != s.keyframe_sec || old.codec != s.codec || old.encoder != s.encoder || old.rate != s.rate ||
                   old.source != s.source || old.monitor != s.monitor || old.window != s.window || old.system_audio != s.system_audio ||
                   old.mic != s.mic || old.mic_device != s.mic_device || old.out_device != s.out_device || old.audio_kbps != s.audio_kbps ||
                   old.sample_rate != s.sample_rate || old.replay != s.replay || old.seconds != s.seconds || old.long_seconds != s.long_seconds ||
                   old.games != s.games || old.game_track != s.game_track || old.discord_track != s.discord_track ||
                   old.noise_suppress != s.noise_suppress || old.echo_cancel != s.echo_cancel;
    if (restart) {
        StopEngine();
        if (s.replay) StartEngine();
    }
    sys.SetGain(s.system_vol / 100.f); mic.SetGain(mic_muted ? 0.f : s.mic_vol / 100.f);
    if (game_audio) game_audio->SetGain(s.game_vol / 100.f);
    if (discord_audio) discord_audio->SetGain(s.discord_vol / 100.f);
    sys.sync_ms = mic.sync_ms = s.sync_ms;
    if (game_audio) game_audio->sync_ms = s.sync_ms;
    if (discord_audio) discord_audio->sync_ms = s.sync_ms;
    mic.monitor_on = s.monitor_mic;
    mic.SetGate(s.noise_gate, s.gate_db);
    mic.ptt_mode = s.ptt;
    video.SetInputStyle(s.input);
    hotkeys.Apply(hwnd, s, L"");
    SetStartup(s.start_with_windows);
    OverlayUpdate();
    UpdateTray();
    MainWindowRefresh();
}

// ---------------------------------------------------------------- actions

// "<Game> <N>": N = one more than the highest number already used for that game in the folder (never reuses a
// deleted clip's number). No game: "Desktop <N>".
std::wstring App::NewClipPath(const wchar_t* ext, const std::wstring& dir) {
    std::wstring name = Sanitize(current_game.empty() ? L"Desktop" : current_game);
    int top = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\" + name + L" *").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            std::wstring f = fd.cFileName, rest = f.substr(name.size() + 1);
            size_t digits = 0;
            while (digits < rest.size() && iswdigit(rest[digits])) digits++;
            if (digits && digits < 9 && (digits == rest.size() || rest[digits] == L'.')) top = std::max(top, _wtoi(rest.substr(0, digits).c_str()));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::wstring p;
    do p = dir + L"\\" + name + L" " + std::to_wstring(++top) + ext;
    while (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES);
    return p;
}

bool App::Forward(const wchar_t* action) {
    if (!remote) return false;
    if (!LinkSend(false, kCmdAction, action)) Log("recorder not reachable for %ls", action);
    return true;
}

void App::HotkeysPause() { if (remote) LinkSend(false, kCmdHotkeysOff, L""); else hotkeys.Unregister(); }
void App::HotkeysResume() {
    if (remote) { LinkSend(false, kCmdHotkeysOn, L""); return; }
    std::wstring game_key;   // the running game's own save key, if its profile has one
    for (auto& g : s.profiles) if (!current_game_exe.empty() && _wcsicmp(g.exe.c_str(), current_game_exe.c_str()) == 0) game_key = g.hk_save;
    hotkeys.Apply(hwnd, s, game_key);
}

// Recorder: a new clip goes to the library; while the window process runs it owns the library, so it gets the clip.
static void AddToLibrary(App& a, const std::wstring& path, const std::wstring& game, const std::vector<double>& marks, bool cleanup) {
    if (a.ui_proc) {
        std::wstring m; for (double x : marks) { wchar_t b[32]; swprintf(b, 32, L"%.2f;", x); m += b; }
        if (LinkSend(true, kCmdLibAdd, path + L"\n" + game + L"\n" + m)) return;   // ponytail: if the window doesn't answer, its rescan finds the file (without game/bookmarks)
    }
    Library::Get().Add(path, game, marks);
    if (cleanup) Library::Get().Cleanup(a.s);
}

void App::SaveReplay(bool long_clip) {
    if (Forward(long_clip ? L"save_long" : L"save")) return;
    if (!engine_on || !s.replay) { Notify(L"Instant replay is off", L"Turn it on in tone deaf (Recording page) to save clips."); return; }
    if (saving.exchange(true)) return;  // one save at a time; a double press is the same clip anyway
    PlayClipSound(s);
    Settings e = Effective();
    int seconds = long_clip ? e.long_seconds : e.seconds;
    std::wstring path = NewClipPath(L".mp4", s.out_dir), game = current_game;
    std::vector<Track*> tracks;
    for (size_t i = 0; i < audio.size(); i++) if (audio[i] != &mic.track || s.mic_in_replay) tracks.push_back(audio[i]);
    std::vector<double> marks = bookmarks;
    std::thread([this, path, game, seconds, tracks, marks] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        int64_t t = Now100ns(), base = 0;
        HRESULT hr = SaveClip(path, video.track, tracks, seconds, &base);
        Log("save %ls -> 0x%08lx in %lld ms", path.c_str(), (unsigned long)hr, (long long)((Now100ns() - t) / 10000));
        CoUninitialize();
        saving = false;
        RunOnMain([this, hr, path, game, marks, base, seconds] {
            if (FAILED(hr)) { Notify(L"Clip not saved", hr == MF_E_NOT_INITIALIZED ? L"Nothing recorded yet." : L"See tone-deaf.log for details."); return; }
            last_clip = path;
            std::vector<double> rel;
            for (double m : marks) { double r = m - base / 1e7; if (r >= 0 && r <= seconds + 2) rel.push_back(r); }
            AddToLibrary(*this, path, game, rel, true);
            if (s.clip_popup) { Log("clip saved: %ls", path.c_str()); ClipPopup(L"Clip saved", game.empty() ? L"Desktop" : game); }
            else Notify(L"Clip saved", path.substr(path.find_last_of(L'\\') + 1) + L"  (click to show)");
            MainWindowRefresh();
            SetTimer(hwnd, 4, 4000, nullptr);   // after the popup: the muxer's buffers go back too
        });
    }).detach();
}

void App::Screenshot() {
    if (Forward(L"screenshot")) return;
    if (!engine_on) { Notify(L"Screenshots need tone deaf recording", L"Turn on instant replay or start a recording first."); return; }
    Settings e = Effective();
    bool jpeg = e.shot_format == L"jpg" || e.shot_format == L"jpeg";
    std::wstring path = NewClipPath(jpeg ? L".jpg" : L".png", s.shot_dir), game = current_game;
    bool clip = s.shot_clipboard;
    PlayClipSound(s);
    video.RequestScreenshot([this, path, jpeg, clip, game](std::vector<uint8_t>&& px, UINT w, UINT h) {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        HRESULT hr = px.empty() ? E_FAIL : SaveImage(path, px.data(), w, h, w * 4, jpeg);
        CoUninitialize();
        auto shared = std::make_shared<std::vector<uint8_t>>(std::move(px));
        RunOnMain([this, hr, path, clip, game, shared, w, h] {
            if (FAILED(hr)) { Notify(L"Screenshot failed", L"See tone-deaf.log for details."); Log("screenshot failed 0x%08lx", (unsigned long)hr); return; }
            if (clip) CopyImageToClipboard(hwnd, shared->data(), w, h);
            AddToLibrary(*this, path, game, {}, false);
            if (s.clip_popup) ClipPopup(clip ? L"Screenshot saved and copied" : L"Screenshot saved", game.empty() ? L"Desktop" : game);
            else Notify(L"Screenshot saved", path.substr(path.find_last_of(L'\\') + 1) + (clip ? L" (also copied)" : L""));
            MainWindowRefresh();
        });
    });
}

void App::StartRecording() {
    if (Forward(L"rec_start")) return;
    if (rec.Active()) return;
    if (!engine_on && FAILED(StartEngine())) { Notify(L"Recording could not start", engine_error); return; }
    std::wstring path = NewClipPath(L".mp4", s.out_dir);
    // The encoder publishes its format with the first keyframe; right after a (re)start that can take a moment.
    for (int i = 0; i < 40; i++) {
        HRESULT hr = rec.Start(path, video.track, audio, audio_names);
        if (hr != MF_E_NOT_INITIALIZED) {
            if (FAILED(hr)) { Notify(L"Recording could not start", L"See tone-deaf.log for details."); return; }
            bookmarks.clear();
            Notify(L"Recording started", L"Saving to " + path.substr(path.find_last_of(L'\\') + 1));
            UpdateTray(); OverlayUpdate(); MainWindowRefresh();
            return;
        }
        Sleep(50);
    }
    Notify(L"Recording could not start", L"The encoder produced no frames yet. Try again in a moment.");
}

void App::StopRecording(bool cancel) {
    if (Forward(cancel ? L"rec_cancel" : L"rec_stop")) return;
    if (!rec.Active()) return;
    std::wstring path = rec.Path();
    double secs = rec.Seconds();
    rec.Stop(cancel);
    if (!cancel) {
        last_clip = path;
        std::vector<double> rel;
        AddToLibrary(*this, path, current_game, rel, false);
        Notify(L"Recording saved", path.substr(path.find_last_of(L'\\') + 1) + L" (" + std::to_wstring((int)secs) + L" s)");
    } else Notify(L"Recording cancelled", L"Nothing was saved.");
    if (!s.replay && engine_on) StopEngine();
    UpdateTray(); OverlayUpdate(); MainWindowRefresh();
}

void App::PauseRecording() { if (Forward(L"rec_pause")) return; if (rec.Active() && !rec.Paused()) { rec.Pause(); UpdateTray(); OverlayUpdate(); MainWindowRefresh(); } }
void App::ResumeRecording() { if (Forward(L"rec_resume")) return; if (rec.Active() && rec.Paused()) { rec.Resume(); UpdateTray(); OverlayUpdate(); MainWindowRefresh(); } }

void App::ToggleMic() {
    if (Forward(L"mic_toggle")) return;
    mic_muted = !mic_muted;
    mic.SetGain(mic_muted ? 0.f : s.mic_vol / 100.f);
    OverlayUpdate(); MainWindowRefresh();
}

void App::Bookmark() {
    if (Forward(L"bookmark")) return;
    bookmarks.push_back(Now100ns() / 1e7);
    if (bookmarks.size() > 500) bookmarks.erase(bookmarks.begin());
    Notify(L"Bookmark added", L"It shows on the clip's timeline in the editor.");
}

void App::OpenEditorLast() {
    if (last_clip.empty()) { auto r = Library::Get().Recent(1, false); if (!r.empty()) last_clip = r[0].path; }
    if (last_clip.empty()) { Notify(L"No clip yet", L"Save a clip first."); return; }
    OpenEditorWith(last_clip);
}

void App::OnAction(int index, bool down) {
    const auto& acts = Actions();
    if (index < 0 || index >= (int)acts.size()) return;
    std::wstring k = acts[index].key;
    if (k == L"ptt") { ptt_down = down; mic.SetPtt(down); OverlayUpdate(); return; }
    if (!down) return;
    if (k == L"save") SaveReplay(false);
    else if (k == L"save_long") SaveReplay(true);
    else if (k == L"rec_start") StartRecording();
    else if (k == L"rec_stop") StopRecording(false);
    else if (k == L"rec_pause") PauseRecording();
    else if (k == L"rec_resume") ResumeRecording();
    else if (k == L"rec_cancel") StopRecording(true);
    else if (k == L"mic_toggle") ToggleMic();
    else if (k == L"overlay") { overlay_visible = !overlay_visible; OverlayUpdate(); }
    else if (k == L"screenshot") Screenshot();
    else if (k == L"editor") OpenEditorLast();
    else if (k == L"bookmark") Bookmark();
}

void App::Notify(const std::wstring& title, const std::wstring& text) {
    Log("notify: %ls: %ls", title.c_str(), text.c_str());
    if (MainWindowOpen() && GetForegroundWindow() && GetWindowThreadProcessId(GetForegroundWindow(), nullptr) == GetCurrentThreadId()) {
        extern void WindowToast(const std::wstring&); WindowToast(title + L": " + text);
        return;
    }
    if (remote) { LinkSend(false, kCmdNotify, title + L"\n" + text); return; }   // the recorder owns the tray icon
    if (!s.notify) return;
    NOTIFYICONDATAW n = nid;
    n.uFlags = NIF_INFO;
    n.dwInfoFlags = NIIF_USER | NIIF_LARGE_ICON | NIIF_NOSOUND;
    n.hBalloonIcon = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, 64, 64, 0);
    wcsncpy(n.szInfoTitle, title.c_str(), 63);
    wcsncpy(n.szInfo, text.c_str(), 255);
    Shell_NotifyIconW(NIM_MODIFY, &n);
}

void App::UpdateTray() {
    if (!hwnd || remote) return;
    std::wstring tip = rec.Active() ? (rec.Paused() ? L"tone deaf - recording paused" : L"tone deaf - recording")
                     : engine_on && s.replay ? L"tone deaf - instant replay on (" + s.Hotkey(L"save") + L")" : L"tone deaf - idle";
    wcsncpy(nid.szTip, tip.c_str(), 127);
    nid.uFlags = NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void App::SamplePerf() {
    int64_t cpu = ProcessCpu(), t = Now100ns();
    struct : PROCESS_MEMORY_COUNTERS_EX { SIZE_T PrivateWorkingSetSize; ULONG64 SharedCommitUsage; } pm{};   // _EX2 (not in our SDK headers)
    pm.cb = sizeof pm;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pm, sizeof pm)) GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pm, sizeof(PROCESS_MEMORY_COUNTERS_EX));
    uint64_t bytes = video.track.bytes;
    for (Track* a : audio) bytes += a->bytes;
    int64_t frames = video.stats.frames, dropped = video.stats.dropped;
    uint64_t rb = rec.Bytes();
    if (g_last_t) {
        double secs = (t - g_last_t) / 1e7;
        PerfSample p{};
        p.cpu = (float)(100.0 * (cpu - g_last_cpu) / (t - g_last_t) / std::thread::hardware_concurrency());
        p.ram_mb = (pm.PrivateWorkingSetSize ? pm.PrivateWorkingSetSize : pm.WorkingSetSize) / 1048576.f;   // Task Manager's "Memory" column
        p.fps = engine_on ? (float)((frames - g_last_frames) / secs) : 0;
        p.dropped = engine_on ? (float)(dropped - g_last_dropped) : 0;
        p.kbps = engine_on && bytes >= g_last_bytes ? (float)((bytes - g_last_bytes) * 8 / 1000.0 / secs) : 0;
        size_t ring = video.track.ring.Bytes();
        for (Track* a : audio) ring += a->ring.Bytes();
        p.buffer_mb = ring / 1048576.f;
        p.enc_ms = (float)video.stats.enc_us / 1000.f;
        p.disk_mbps = rb >= g_last_rec_bytes ? (float)((rb - g_last_rec_bytes) / 1048576.0 / secs) : 0;
        p.mode = rec.Active() ? 2 : engine_on && s.replay ? 1 : 0;
        perf.push_back(p);
        if (perf.size() > 900) perf.erase(perf.begin());
    }
    g_last_cpu = cpu; g_last_t = t; g_last_bytes = bytes; g_last_frames = frames; g_last_dropped = dropped; g_last_rec_bytes = rb;
}

// ---------------------------------------------------------------- tray window

static void AddTray(App& a) {
    a.nid.cbSize = sizeof a.nid; a.nid.hWnd = a.hwnd; a.nid.uID = 1;
    a.nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    a.nid.uCallbackMessage = kTrayMsg;
    a.nid.hIcon = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(ThemeIconRes(a.s.ui_theme)), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wcscpy(a.nid.szTip, L"tone deaf");
    Shell_NotifyIconW(NIM_ADD, &a.nid);
    a.UpdateTray();
}

static LRESULT CALLBACK AppProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    App& a = *g_app;
    if (m == g_taskbar_created && m) { AddTray(a); return 0; }  // Explorer restarted
    switch (m) {
    case WM_HOTKEY: if (w >= 100) a.OnAction((int)w - 100, true); return 0;
    case kActionMsg: a.OnAction((int)w, l != 0); return 0;
    case kShowMsg: OpenMainWindow(); return 0;
    case WM_COPYDATA: return LinkReceive(a, w, l);
    case kUiExitMsg: LinkUiExited(a); return 0;
    case kDoneMsg: { std::unique_ptr<std::function<void()>> f((std::function<void()>*)l); (*f)(); return 0; }
    case kTellMsg: {
        std::unique_ptr<std::pair<std::wstring, std::wstring>> t((std::pair<std::wstring, std::wstring>*)l);
        a.Notify(t->first, t->second);
        return 0;
    }
    case kTrayMsg:
        if (LOWORD(l) == NIN_BALLOONUSERCLICK && !a.last_clip.empty()) {
            std::wstring args = L"/select,\"" + a.last_clip + L"\"";
            ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
        } else if (LOWORD(l) == WM_LBUTTONUP || LOWORD(l) == WM_LBUTTONDBLCLK) OpenMainWindow();
        else if (LOWORD(l) == WM_RBUTTONUP || LOWORD(l) == WM_CONTEXTMENU) {
            // black, rounded (src/menu.cpp); glyphs are Segoe MDL2 Assets code points
            std::vector<MenuItem> items = {{kMenuOpen, L"Open tone deaf", 0xE80F}, {0, L"", 0, L"", true}};
            MenuItem save{kMenuSave, L"Save last " + std::to_wstring(a.Effective().seconds) + L" s", 0xE74E, a.s.Hotkey(L"save")};
            save.disabled = !(a.engine_on && a.s.replay);
            items.push_back(save);
            items.push_back({kMenuRec, a.rec.Active() ? L"Stop recording" : L"Start recording", (wchar_t)(a.rec.Active() ? 0xE71A : 0xE7C8), a.s.Hotkey(a.rec.Active() ? L"rec_stop" : L"rec_start")});
            if (a.rec.Active()) items.push_back({kMenuPause, a.rec.Paused() ? L"Resume recording" : L"Pause recording", (wchar_t)(a.rec.Paused() ? 0xE768 : 0xE769)});
            MenuItem shot{kMenuShot, L"Take screenshot", 0xE722, a.s.Hotkey(L"screenshot")};
            shot.disabled = !a.engine_on;
            items.push_back(shot);
            items.push_back({kMenuFolder, L"Open clips folder", 0xE8B7});
            items.push_back({0, L"", 0, L"", true});
            items.push_back({kMenuExit, L"Exit tone deaf", 0xE7E8});
            POINT p; GetCursorPos(&p);
            int cmd = PopupMenu(items, p);
            switch (cmd) {
            case kMenuOpen: OpenMainWindow(); break;
            case kMenuSave: a.SaveReplay(false); break;
            case kMenuRec: if (a.rec.Active()) a.StopRecording(); else a.StartRecording(); break;
            case kMenuPause: if (a.rec.Paused()) a.ResumeRecording(); else a.PauseRecording(); break;
            case kMenuShot: a.Screenshot(); break;
            case kMenuFolder: ShellExecuteW(nullptr, L"open", a.s.out_dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
            case kMenuExit: DestroyWindow(h); break;
            }
        }
        return 0;
    case WM_TIMER:
        if (w == 4) { KillTimer(h, 4); TrimMemory(); return 0; }
        if (w == 1) {
            a.SamplePerf();
            static int n = 0;
            if (++n % 60 == 0 && !a.perf.empty()) {
                auto& p = a.perf.back();
                Log("stats: frames=%lld dropped=%lld cpu=%.2f%% ram=%.0fMB buffer=%.1fMB", (long long)a.video.stats.frames.load(),
                    (long long)a.video.stats.dropped.load(), p.cpu, p.ram_mb, p.buffer_mb);
            }
            extern void PolicyTick(); PolicyTick();   // game detection, inactivity/privacy pause (src/games.cpp)
            {   // Discord profile: what TAO is doing, and since when (sent only when it changes)
                static DiscordState last; static int64_t since = _time64(nullptr);
                DiscordState ds;
                ds.on = a.s.discord_rpc; ds.show_game = a.s.discord_game; ds.url = a.s.bot_token.empty() ? kGetUrl : a.s.discord_url;   // only the owner (clip bot token on this PC) changes the button ds.game = a.current_game;
                ds.mode = a.rec.Active() ? (a.rec.Paused() ? 2 : 1) : !a.engine_on ? 3 : a.replay_paused ? 2 : 0;
                if (ds.mode != last.mode || ds.game != last.game) since = _time64(nullptr);
                ds.since = since; last = ds;
                DiscordUpdate(ds);
                RelayUpdate(a.s.post_clips && a.s.bot_token.empty());   // a friend's PC: answers its own person's /p
                BotUpdate(a.s.bot, a.s.bot_token, a.s.val_key);   // the clip bot: starts/stops when its settings change
            }
            if (a.rec.Active() || a.overlay_visible) OverlayUpdate();
            LinkPublish(a);
        }
        if (w == 3) LinkPublish(a);   // the window process is open: 10x a second
        return 0;
    case WM_QUERYENDSESSION: return TRUE;
    case WM_ENDSESSION: if (w) { a.StopRecording(false); a.StopEngine(); } return 0;   // Windows shutting down: finish the file
    case WM_DESTROY:
        CloseMainWindow();
        OverlayDestroy();
        a.hotkeys.Unregister();
        Shell_NotifyIconW(NIM_DELETE, &a.nid);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// ---------------------------------------------------------------- headless modes

static double CpuMs() { return ProcessCpu() / 1e4; }

static int Bench(App& a, int seconds, const std::wstring& out) {
    Sleep(3000);  // skip startup cost: measure steady-state recording only
    double c0 = CpuMs(); int64_t t0 = Now100ns(); int64_t f0 = a.video.stats.frames, d0 = a.video.stats.dropped, g0 = a.video.stats.game_frames, l0 = a.video.stats.late, b0 = a.video.stats.busy;
    Sleep(seconds * 1000);
    double cpu = CpuMs() - c0; double wall = (Now100ns() - t0) / 1e4;
    PROCESS_MEMORY_COUNTERS_EX pm{}; GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pm, sizeof pm);
    FILE* f = _wfopen(out.c_str(), L"w");
    if (!f) return 2;
    fprintf(f, "{\"seconds\":%.1f,\"frames\":%lld,\"dropped\":%lld,\"cpu_ms\":%.1f,\"cpu_pct_machine\":%.3f,"
               "\"working_set_mb\":%.1f,\"peak_working_set_mb\":%.1f,\"private_mb\":%.1f,\"ring_mb\":%.1f,\"encoder\":\"%ls\","
               "\"source\":\"%s\",\"game_frames\":%lld,\"late\":%lld,\"busy\":%lld}\n",
            wall / 1000, (long long)(a.video.stats.frames - f0), (long long)(a.video.stats.dropped - d0), cpu,
            100 * cpu / wall / std::thread::hardware_concurrency(), pm.WorkingSetSize / 1048576.0, pm.PeakWorkingSetSize / 1048576.0,
            pm.PrivateUsage / 1048576.0, (a.video.track.ring.Bytes() + a.sys.track.ring.Bytes() + a.mic.track.ring.Bytes()) / 1048576.0,
            a.video.encoder_name.c_str(), a.video.stats.game ? "game" : a.video.stats.window ? "window" : "screen", (long long)(a.video.stats.game_frames - g0),
            (long long)(a.video.stats.late - l0), (long long)(a.video.stats.busy - b0));
    fclose(f);
    return 0;
}

int SelfTest(App& a, const std::wstring& out);  // src/selftest.cpp
int LibraryTest(const std::wstring& out);

// ---------------------------------------------------------------- entry

// ---------------------------------------------------------------- window process (TAO.exe --ui)

static LRESULT CALLBACK UiProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    App& a = *g_app;
    switch (m) {
    case kDoneMsg: { std::unique_ptr<std::function<void()>> f((std::function<void()>*)l); (*f)(); return 0; }
    case WM_COPYDATA: return LinkReceive(a, w, l);
    case WM_TIMER: {
        static std::wstring shown;   // in the background only a change in what the window says is worth drawing (not the meters, 10x a second)
        if (LinkPull(a)) {
            std::wstring says = a.current_game + L"|" + a.engine_error + L"|" + std::to_wstring(a.engine_on | a.replay_paused << 1 | a.mic_muted << 2 | a.rec.Active() << 3 | a.rec.Paused() << 4)
                              + L"|" + std::to_wstring((int)a.rec.Seconds());
            if (MainWindowInFront() || says != shown) MainWindowRefresh();
            shown = says;
        }
        static int64_t ini_time = 0;   // the recorder saved settings (e.g. it added a game profile): reload them
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (GetFileAttributesExW(a.ini.c_str(), GetFileExInfoStandard, &fa)) {
            int64_t t = ((int64_t)fa.ftLastWriteTime.dwHighDateTime << 32) | fa.ftLastWriteTime.dwLowDateTime;
            if (ini_time && t != ini_time) { a.s = LoadSettings(a.ini); MainWindowRefresh(); }
            ini_time = t;
        }
        // window closed: exit (giving all its memory back) once nothing needs this process (an export finishing)
        if (!MainWindowOpen() && !EditorBusy()) PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(h, m, w, l);
}

static int RunWindowProcess(App& app, HINSTANCE inst, const wchar_t* inst_name, int argc, LPWSTR* argv) {
    HANDLE one = CreateMutexW(nullptr, TRUE, (std::wstring(L"Local\\") + inst_name + L".ui").c_str());
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;   // already open: the recorder brings that one forward
    app.remote = true;
    LinkInit(inst_name, false);
    LinkPull(app);
    WNDCLASSW wc{}; wc.lpfnWndProc = UiProc; wc.hInstance = inst; wc.lpszClassName = L"TAO.ui";
    RegisterClassW(&wc);
    app.hwnd = CreateWindowExW(0, L"TAO.ui", inst_name, WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    std::wstring clip = argc > 3 ? argv[3] : L"";
    if (!clip.empty()) OpenEditorWith(clip); else OpenMainWindow(argc > 2 ? _wtoi(argv[2]) : -1);
    SetTimer(app.hwnd, 1, 100, nullptr);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    Library::Get().Flush();
    MFShutdown();
    Log("window process exit");
    CloseHandle(one);
    return 0;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    g_dir = exe; g_dir.resize(g_dir.find_last_of(L'\\'));
    // 0.2.1 renamed the files: an older tao.ini / tao.log next to the exe carries over
    for (auto [from, to] : {std::pair{L"\\tao.ini", L"\\tone-deaf.ini"}, std::pair{L"\\tao.log", L"\\tone-deaf.log"}})
        if (GetFileAttributesW((g_dir + to).c_str()) == INVALID_FILE_ATTRIBUTES) MoveFileW((g_dir + from).c_str(), (g_dir + to).c_str());
    int argc = 0; LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring mode = argc > 1 ? argv[1] : L"";
    bool interactive = mode.empty() || mode == L"--minimized";
    bool shots = mode == L"--uishots" && argc > 2;
    if (mode == L"--testwindow") {   // self-test helper: a plain window on display 2 to capture, then be killed (never takes focus)
        WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = inst; wc.lpszClassName = L"TAO.testwindow";
        wc.hbrBackground = (HBRUSH)GetStockObject(GRAY_BRUSH);
        RegisterClassW(&wc);
        RECT r{0, 0, 640, 360}; DisplayRect(2, &r);
        HWND tw = CreateWindowExW(WS_EX_NOACTIVATE, wc.lpszClassName, L"tone deaf test window", WS_OVERLAPPEDWINDOW, r.left + 40, r.top + 40, 640, 360, nullptr, nullptr, inst, nullptr);   // with a title bar, like a windowed game
        ShowWindow(tw, SW_SHOWNOACTIVATE);
        MSG msg; while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
        return 0;
    }

    // One TAO per folder (a portable copy elsewhere is its own install with its own settings).
    uint64_t h = 1469598103934665603ull; for (wchar_t c : g_dir) { h ^= towlower(c); h *= 1099511628211ull; }
    wchar_t inst_name[64]; swprintf(inst_name, 64, L"TAO.%08llx", (unsigned long long)(h & 0xffffffffull));
    HANDLE single = nullptr;
    if (interactive) {
        single = CreateMutexW(nullptr, TRUE, (std::wstring(L"Local\\") + inst_name).c_str());
        if (GetLastError() == ERROR_ALREADY_EXISTS) {  // already running: bring its window up instead
            if (HWND other = FindWindowW(L"TAO", inst_name)) { AllowSetForegroundWindow(ASFW_ANY); PostMessageW(other, kShowMsg, 0, 0); }
            return 0;
        }
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);  // real pixel sizes for capture and a sharp UI
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    MFStartup(MF_VERSION);
    Log("TAO starting (%ls)", mode.empty() ? L"window" : mode.c_str());
    if (mode == L"--shrink" && argc > 4) {   // the clip bot: a copy of a clip under Discord's upload limit, then exit
        int rc = ShrinkClip(argv[2], argv[3], _wtof(argv[4]));
        MFShutdown();
        return rc;
    }
    if (mode == L"--gif" && argc > 4) {   // the clip bot: a picture or video as a GIF, then exit
        int rc = MakeGif(argv[2], argv[3], _wtof(argv[4]));
        MFShutdown();
        return rc;
    }
    if (mode == L"--riot") {   // the clip bot: sign in to Riot once, for the user's own Valorant shop, then exit
        int rc = BotRiotSignIn();
        MFShutdown();
        return rc;
    }
    if (mode == L"--card" && argc > 2) {   // the clip bot: look up and draw one stats card, then exit
        int rc = BotCard(argv[2], LoadSettings(g_dir + L"\\tone-deaf.ini").val_key);
        MFShutdown();
        return rc;
    }

    App app; g_app = &app;
    app.ini = g_dir + L"\\tone-deaf.ini";
    bool first_run = GetFileAttributesW(app.ini.c_str()) == INVALID_FILE_ATTRIBUTES;
    app.s = LoadSettings(app.ini);
    if (mode != L"--ui")
        if (int n = RecoverRecordings(app.s.out_dir)) Log("recovered %d recording(s)", n);
    if (interactive) Library::Get().media = false;   // the recorder never decodes video: thumbnails are the window process's job
    Library::Get().Open(g_dir, app.s);
    if (mode == L"--ui") return RunWindowProcess(app, inst, inst_name, argc, argv);

    if (shots) {  // render every page off-screen to PNGs (UI testing)
        extern void RenderPageShots(const std::wstring& dir, const std::wstring& clip, const std::wstring& only, int theme);
        WNDCLASSW wc{}; wc.lpfnWndProc = AppProc; wc.hInstance = inst; wc.lpszClassName = L"TAO";
        RegisterClassW(&wc);
        app.hwnd = CreateWindowExW(0, L"TAO", L"TAO.shots", WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
        std::wstring clip = argc > 3 ? argv[3] : L"";   // a given clip (e.g. a synthetic test video) instead of recording one
        if (!clip.empty()) {
        } else if (FindWindowW(L"TAO", inst_name)) {   // a recorder runs in this folder: test the way the window process works
            app.remote = true;
            Library::Get().suspended = true;      // the recorder owns library.db
            LinkInit(inst_name, false);
            LinkPull(app);
            std::wstring before = app.last_clip;
            if (!LinkSend(false, kCmdAction, L"save")) Log("uishots: recorder didn't take the save command");
            for (int i = 0; i < 50 && clip.empty(); i++) {   // the recorder saves a clip and publishes its path
                MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
                Sleep(200);
                if (LinkPull(app) && app.last_clip != before) clip = app.last_clip;
            }
            Log("uishots: linked to recorder pid %lu, clip %ls", app.recorder_pid, clip.c_str());
        } else {
            app.s.replay = true;
            app.StartEngine();
            for (int i = 0; i < 7; i++) { app.SamplePerf(); MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m); Sleep(1000); }
            wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp);
            clip = std::wstring(tmp) + L"tao_uishots.mp4";   // a fresh clip of whatever TAO records, for the editor
            if (FAILED(SaveClip(clip, app.video.track, app.audio, 5))) clip.clear();
        }
        RenderPageShots(argv[2], clip, argc > 4 ? argv[4] : L"", argc > 5 ? _wtoi(argv[5]) : -1);
        if (!clip.empty() && !app.remote && argc <= 3) DeleteFileW(clip.c_str());   // only the clip it recorded itself
        app.StopEngine();
        Library::Get().Flush();
        MFShutdown();
        return 0;
    }
#ifdef TD_SELFTEST
    if (mode == L"--selftest-library" && argc > 2) return LibraryTest(argv[2]);   // folders + auto-delete only: records nothing
#endif
    if (!interactive) {  // headless test modes always record
        app.s.replay = true;
        if (FAILED(app.StartEngine())) return 3;
        int rc = 0;
        if (mode == L"--bench" && argc > 3) rc = Bench(app, _wtoi(argv[2]), argv[3]);
#ifdef TD_SELFTEST   // only in test builds (build.ps1): people's copies carry no test code
        else if (mode == L"--selftest" && argc > 2) rc = SelfTest(app, argv[2]);
#endif
        app.StopEngine();
        MFShutdown();
        Log("TAO exit %d", rc);
        return rc;
    }

    WNDCLASSW wc{}; wc.lpfnWndProc = AppProc; wc.hInstance = inst; wc.lpszClassName = L"TAO";
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    RegisterClassW(&wc);
    g_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    app.hwnd = CreateWindowExW(0, L"TAO", inst_name, WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    ChangeWindowMessageFilterEx(app.hwnd, kShowMsg, MSGFLT_ALLOW, nullptr);
    app.tray = true;
    LinkInit(inst_name, true);
    AddTray(app);
    if (app.s.replay && FAILED(app.StartEngine())) app.Notify(L"tone deaf could not start recording", app.engine_error);
    app.Apply(app.s);  // hotkeys, startup entry, volumes
    for (auto& kv : app.hotkeys.status)
        if (!kv.second.empty() && kv.second != L"off") Log("hotkey %ls: %ls", kv.first.c_str(), kv.second.c_str());
    SetTimer(app.hwnd, 1, 1000, nullptr);
    LinkPublish(app);
    if (mode != L"--minimized" && (first_run || !app.s.start_minimized)) OpenMainWindow(first_run ? 0 : -1);
    else app.Notify(L"tone deaf is running", app.s.replay ? L"Press " + app.s.Hotkey(L"save") + L" to save the last " + std::to_wstring(app.s.seconds) + L" seconds."
                                                    : L"Open tone deaf from the tray icon.");
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    app.StopEngine();
    Library::Get().Flush();
    MFShutdown();
    Log("TAO exit");
    if (single) CloseHandle(single);
    return 0;
}
