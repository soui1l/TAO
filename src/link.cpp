// The window runs as its own process (TAO.exe --ui) so closing it gives back everything it used: GPU devices, video
// decoders, thumbnails, driver caches. The recorder (tray process) publishes its state in shared memory; the window
// sends actions as WM_COPYDATA. While the window runs it owns the clip library and the recorder hands it new clips.
#include "app.h"
#include "library.h"

namespace {
struct Status {
    volatile LONG seq;   // odd while the recorder writes
    DWORD pid;
    uint8_t engine_on, replay_paused, mic_muted, ptt_down, overlay_visible, rec_on, rec_paused, game, window, has_game, has_discord;
    double rec_seconds;
    uint64_t rec_bytes;
    int64_t frames, dropped, encoded, late, busy, enc_us;
    float source_fps, level[4], peak[4];
    wchar_t current_game[96], current_game_exe[96], encoder[96], codec[8], error[256], last_clip[MAX_PATH];
    wchar_t audio_status[4][160];
    wchar_t hotkeys[2048];   // "key\tstatus\n" lines
    wchar_t bot[256];        // clip bot status
    int perf_n;
    PerfSample perf[900];
};
HANDLE g_map = nullptr, g_wait = nullptr;
Status* g_st = nullptr;
std::wstring g_inst;

void Put(wchar_t* dst, size_t n, const std::wstring& s) { wcsncpy(dst, s.c_str(), n - 1); dst[n - 1] = 0; }
}  // namespace

void LinkInit(const std::wstring& inst, bool recorder) {
    g_inst = inst;
    std::wstring name = L"Local\\" + inst + L".status";
    g_map = recorder ? CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Status), name.c_str())
                     : OpenFileMappingW(FILE_MAP_READ, FALSE, name.c_str());
    if (g_map) g_st = (Status*)MapViewOfFile(g_map, recorder ? FILE_MAP_WRITE : FILE_MAP_READ, 0, 0, sizeof(Status));
    if (!g_st) Log("link: no shared status (0x%08lx)", GetLastError());
}

void LinkPublish(App& a) {
    if (!g_st || !g_map) return;
    Status& s = *g_st;
    InterlockedIncrement(&s.seq);
    s.pid = GetCurrentProcessId();
    s.engine_on = a.engine_on; s.replay_paused = a.replay_paused; s.mic_muted = a.mic_muted; s.ptt_down = a.ptt_down; s.overlay_visible = a.overlay_visible;
    s.rec_on = a.rec.Active(); s.rec_paused = a.rec.Paused(); s.rec_seconds = s.rec_on ? a.rec.Seconds() : 0; s.rec_bytes = a.rec.Bytes();
    auto& st = a.video.stats;
    s.frames = st.frames; s.dropped = st.dropped; s.encoded = st.encoded; s.late = st.late; s.busy = st.busy; s.enc_us = st.enc_us;
    s.source_fps = st.source_fps; s.game = st.game; s.window = st.window;
    AudioSource* src[4] = {&a.sys, &a.mic, a.game_audio.get(), a.discord_audio.get()};
    for (int i = 0; i < 4; i++) {
        s.level[i] = src[i] ? src[i]->level.load() : 0; s.peak[i] = src[i] ? src[i]->peak.load() : 0;
        Put(s.audio_status[i], 160, src[i] ? src[i]->Status() : L"");
    }
    s.has_game = a.game_audio != nullptr; s.has_discord = a.discord_audio != nullptr;
    Put(s.current_game, 96, a.current_game); Put(s.current_game_exe, 96, a.current_game_exe);
    Put(s.encoder, 96, a.video.encoder_name); Put(s.codec, 8, a.video.codec_used);
    Put(s.error, 256, a.engine_error); Put(s.last_clip, MAX_PATH, a.last_clip);
    std::wstring hk;
    for (auto& kv : a.hotkeys.status) hk += kv.first + L"\t" + kv.second + L"\n";
    Put(s.hotkeys, 2048, hk);
    Put(s.bot, 256, BotStatus());
    s.perf_n = (int)std::min<size_t>(900, a.perf.size());
    if (s.perf_n) memcpy(s.perf, a.perf.data() + a.perf.size() - s.perf_n, s.perf_n * sizeof(PerfSample));
    InterlockedIncrement(&s.seq);
}

bool LinkPull(App& a) {
    static Status s;   // 40 KB: not on the stack
    static LONG last = -1;
    if (!g_st) return false;
    bool ok = false;
    for (int i = 0; i < 100 && !ok; i++) {   // seqlock: retry while the recorder is mid-write
        LONG q = g_st->seq;
        MemoryBarrier();
        if (q & 1) { YieldProcessor(); continue; }
        memcpy(&s, g_st, sizeof s);
        MemoryBarrier();
        ok = g_st->seq == q;
    }
    if (!ok || s.seq == last) return false;
    last = s.seq;
    a.recorder_pid = s.pid;
    a.engine_on = s.engine_on; a.replay_paused = s.replay_paused; a.mic_muted = s.mic_muted; a.ptt_down = s.ptt_down; a.overlay_visible = s.overlay_visible;
    a.rec.remote = true;
    a.rec.mirror = {s.rec_on != 0, s.rec_paused != 0, s.rec_seconds, s.rec_bytes};
    auto& st = a.video.stats;
    st.frames = s.frames; st.dropped = s.dropped; st.encoded = s.encoded; st.late = s.late; st.busy = s.busy; st.enc_us = s.enc_us;
    st.source_fps = s.source_fps; st.game = s.game != 0; st.window = s.window != 0;
    if (s.has_game != (a.game_audio != nullptr)) a.game_audio.reset(s.has_game ? new AudioSource() : nullptr);
    if (s.has_discord != (a.discord_audio != nullptr)) a.discord_audio.reset(s.has_discord ? new AudioSource() : nullptr);
    AudioSource* src[4] = {&a.sys, &a.mic, a.game_audio.get(), a.discord_audio.get()};
    for (int i = 0; i < 4; i++)
        if (src[i]) { src[i]->level = s.level[i]; src[i]->peak = s.peak[i]; src[i]->SetStatus(s.audio_status[i]); }
    a.current_game = s.current_game; a.current_game_exe = s.current_game_exe;
    a.video.encoder_name = s.encoder; a.video.codec_used = s.codec;
    a.engine_error = s.error; a.last_clip = s.last_clip; a.bot_status = s.bot;
    a.hotkeys.status.clear();
    for (std::wstring hk = s.hotkeys; !hk.empty();) {
        size_t e = hk.find(L'\n'), t = hk.find(L'\t');
        if (t < e) a.hotkeys.status[hk.substr(0, t)] = hk.substr(t + 1, e - t - 1);
        hk.erase(0, e == std::wstring::npos ? hk.size() : e + 1);
    }
    a.perf.assign(s.perf, s.perf + s.perf_n);
    return true;
}

// wParam carries the sender's window so the receiver can check it comes from its own counterpart process.
bool LinkSend(bool to_window, ULONG_PTR cmd, const std::wstring& arg) {
    HWND w = FindWindowW(to_window ? L"TAO.ui" : L"TAO", g_inst.c_str());
    if (!w) return false;
    COPYDATASTRUCT cd{cmd, (DWORD)((arg.size() + 1) * sizeof(wchar_t)), (void*)arg.c_str()};
    DWORD_PTR r = 0;
    return SendMessageTimeoutW(w, WM_COPYDATA, (WPARAM)TheApp().hwnd, (LPARAM)&cd, SMTO_ABORTIFHUNG, 3000, &r) && r;
}

// Is the window's process this same TAO.exe? Only TAO's own processes may send commands.
static bool SameExe(HWND w) {
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    HANDLE h = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
    if (!h) return false;
    wchar_t theirs[MAX_PATH], ours[MAX_PATH]; DWORD n = MAX_PATH;
    bool same = QueryFullProcessImageNameW(h, 0, theirs, &n) && GetModuleFileNameW(nullptr, ours, MAX_PATH) && _wcsicmp(theirs, ours) == 0;
    CloseHandle(h);
    return same;
}

// Both windows' WM_COPYDATA; handled after returning, so the sender isn't kept waiting.
LRESULT LinkReceive(App& a, WPARAM from, LPARAM l) {
    auto* cd = (const COPYDATASTRUCT*)l;
    if (!SameExe((HWND)from) || cd->cbData < sizeof(wchar_t) || cd->cbData % sizeof(wchar_t) || cd->cbData > 65536) return FALSE;
    std::wstring arg((const wchar_t*)cd->lpData, cd->cbData / sizeof(wchar_t) - 1);
    ULONG_PTR cmd = cd->dwData;
    a.RunOnMain([&a, cmd, arg] { LinkCommand(a, cmd, arg); });
    return TRUE;
}

void LinkCommand(App& a, ULONG_PTR cmd, const std::wstring& arg) {
    auto lines = [&] { std::vector<std::wstring> v; size_t p = 0; for (size_t e; (e = arg.find(L'\n', p)) != std::wstring::npos; p = e + 1) v.push_back(arg.substr(p, e - p)); v.push_back(arg.substr(p)); return v; };
    switch (cmd) {
    // window -> recorder
    case kCmdAction:
        for (size_t i = 0; i < Actions().size(); i++) if (arg == Actions()[i].key) a.OnAction((int)i, true);
        break;
    case kCmdReload: a.Apply(LoadSettings(a.ini)); break;
    case kCmdHotkeysOff: a.HotkeysPause(); break;
    case kCmdHotkeysOn: a.HotkeysResume(); break;
    case kCmdNotify: { auto v = lines(); a.Notify(v[0], v.size() > 1 ? v[1] : L""); break; }
    case kCmdExit: DestroyWindow(a.hwnd); break;
    // recorder -> window
    case kCmdLibAdd: {
        auto v = lines();
        if (v.size() < 3) break;
        std::vector<double> marks;
        for (size_t p = 0; p < v[2].size();) { size_t e = v[2].find(L';', p); if (e == std::wstring::npos) e = v[2].size(); if (e > p) marks.push_back(_wtof(v[2].substr(p, e - p).c_str())); p = e + 1; }
        Library::Get().Add(v[0], v[1], marks);
        Library::Get().Cleanup(a.s);
        MainWindowRefresh();
        break;
    }
    case kCmdShow: { auto v = lines(); if (v.size() > 1 && !v[1].empty()) OpenEditorWith(v[1]); else OpenMainWindow(_wtoi(v[0].c_str())); break; }
    case kCmdQuit: CloseMainWindow(); break;
    }
}

// Recorder: open the window process, or bring it forward if it's already running.
void LinkOpenUi(App& a, int page, const std::wstring& clip) {
    if (a.ui_proc && WaitForSingleObject(a.ui_proc, 0) == WAIT_TIMEOUT) {
        AllowSetForegroundWindow(GetProcessId(a.ui_proc));
        LinkSend(true, kCmdShow, std::to_wstring(page) + L"\n" + clip);
        return;
    }
    Library::Get().Flush();
    Library::Get().suspended = true;   // the window owns library.db until it exits
    LinkPublish(a);
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --ui " + std::to_wstring(page) + (clip.empty() ? L"" : L" \"" + clip + L"\"");
    STARTUPINFOW si{sizeof si}; PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, ExeDir().c_str(), &si, &pi)) {
        Log("could not start the window process (%lu)", GetLastError());
        Library::Get().suspended = false;
        return;
    }
    CloseHandle(pi.hThread);
    a.ui_proc = pi.hProcess;
    AllowSetForegroundWindow(pi.dwProcessId);
    RegisterWaitForSingleObject(&g_wait, pi.hProcess, [](PVOID, BOOLEAN) { PostMessageW(TheApp().hwnd, kUiExitMsg, 0, 0); }, nullptr, INFINITE, WT_EXECUTEONLYONCE);
    SetTimer(a.hwnd, 3, 100, nullptr);   // publish 10x a second while the window is open (meters, recording time)
}

// Recorder: the window process ended (closed or crashed): take the library back.
void LinkUiExited(App& a) {
    if (g_wait) { UnregisterWait(g_wait); g_wait = nullptr; }
    if (a.ui_proc) { CloseHandle(a.ui_proc); a.ui_proc = nullptr; }
    KillTimer(a.hwnd, 3);
    Library::Get().suspended = false;
    Library::Get().Reload();
    Log("window process exited");
}
