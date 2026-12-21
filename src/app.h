// The app layer: one App object owns the engine (video + audio + replay rings), the file recorder, hotkeys, tray,
// overlay and performance history. The window (src/ui) and the tray both call App; engine threads talk back by
// posting messages to App's hidden window, so all app state is touched on the main thread only.
#pragma once
#include "common.h"
#include <shellapi.h>
#include <shlobj.h>
#include <map>

constexpr UINT kActionMsg = WM_APP + 10;   // wParam = action index (Actions()), lParam = 1 down / 0 up
constexpr UINT kShowMsg = WM_APP + 11;     // a second TAO.exe asks the running one to open its window
constexpr UINT kDoneMsg = WM_APP + 12;     // worker finished: lParam = new std::function<void()> to run on the main thread
constexpr UINT kUiExitMsg = WM_APP + 13;   // the window process ended (src/link.cpp)
// WM_COPYDATA commands between the window process and the recorder (src/link.cpp)
enum : ULONG_PTR { kCmdAction = 1, kCmdReload, kCmdHotkeysOff, kCmdHotkeysOn, kCmdNotify, kCmdExit,   // window -> recorder
                   kCmdLibAdd = 20, kCmdShow, kCmdQuit };                                              // recorder -> window
constexpr UINT kTrayMsg = WM_APP + 1;

// Continuous recording to a file (the "Start recording" button), fed by the same encoder as the replay buffer, so
// recording while the replay runs costs no extra encoding. Fragmented MP4: a crash leaves a playable file.
class Recorder {
public:
    HRESULT Start(const std::wstring& path, Track& video, std::vector<Track*> audio, const std::vector<std::wstring>& names);
    void Stop(bool cancel);
    void Pause();
    void Resume();
    bool Active() const { return remote ? mirror.on : active_.load(); }
    bool Paused() const { return remote ? mirror.paused : paused_.load(); }
    double Seconds() const;
    uint64_t Bytes() const { return remote ? mirror.bytes : bytes_.load(); }
    bool remote = false;   // window process: the recorder runs in the tray process, these show its state
    struct Mirror { bool on, paused; double secs; uint64_t bytes; } mirror{};
    std::wstring Path() const { return path_; }
    std::function<void()> want_keyframe;   // set by App: ask the encoder for a keyframe (start / resume)
private:
    void Tap(int stream, const PacketPtr& p);
    void Writer();
    struct Item { int stream; PacketPtr p; int64_t t; };  // t = time in the file
    std::vector<Track*> tracks_;
    std::wstring path_, part_;
    std::thread th_;
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<Item> q_;
    std::atomic<bool> active_{false}, paused_{false}, stop_{false}, cancel_{false};
    std::atomic<uint64_t> bytes_{0};
    // timeline (written by the tap threads under m_)
    bool started_ = false, resume_wait_ = false;
    int64_t base_ = 0, offset_ = 0, pause_at_ = 0, last_pts_ = 0;
    int64_t wall_start_ = 0, paused_total_ = 0, pause_wall_ = 0;
    bool crash_safe_ = false;
};

struct PerfSample {
    float cpu, ram_mb, fps, dropped, kbps, buffer_mb, enc_ms, disk_mbps;
    uint8_t mode;  // 0 idle, 1 instant replay, 2 recording
};

class Hotkeys {
public:
    void Apply(HWND hwnd, const Settings& s, const std::wstring& game_save);   // (re)registers everything
    void Unregister();
    std::map<std::wstring, std::wstring> status;  // action key -> "" ok, else why it isn't active
    static bool Parse(std::wstring s, UINT* mods, UINT* vk);
    static std::wstring Format(UINT mods, UINT vk);
};

class App {
public:
    Settings s;
    std::wstring ini;
    VideoEngine video;
    AudioSource sys, mic;
    std::unique_ptr<AudioSource> game_audio, discord_audio;   // per-app tracks (process loopback), when turned on
    std::vector<Track*> audio;
    std::vector<std::wstring> audio_names;
    Recorder rec;
    Hotkeys hotkeys;
    HWND hwnd = nullptr;
    NOTIFYICONDATAW nid{};
    std::wstring last_clip, current_game, current_game_exe, engine_error;
    std::wstring bot_status;                // window process: the clip bot's status, from the recorder
    std::atomic<DWORD> current_game_pid{0};
    std::atomic<bool> saving{false};
    bool engine_on = false, mic_muted = false, ptt_down = false, overlay_visible = true, replay_paused = false;
    std::vector<double> bookmarks;          // seconds on the engine clock, for the clip being recorded / buffered
    std::vector<PerfSample> perf;           // 1 sample per second, last 15 minutes
    int64_t engine_since = 0;
    bool tray = false;        // the recorder process: the window runs as a separate process (TAO.exe --ui)
    bool remote = false;      // the window process: state comes from the recorder, actions go to it
    DWORD recorder_pid = 0;   // window process: the recorder's process id
    HANDLE ui_proc = nullptr; // recorder: the window process while it runs

    HRESULT StartEngine();
    void StopEngine();
    void Apply(const Settings& ns);         // save tao.ini, restart only what changed, re-register hotkeys
    void SaveReplay(bool long_clip);
    void Screenshot();
    void StartRecording();
    void StopRecording(bool cancel = false);
    void PauseRecording();
    void ResumeRecording();
    void ToggleMic();
    void Bookmark();
    void OpenEditorLast();
    void HotkeysPause();                    // while the window records a new key combination
    void HotkeysResume();
    bool Forward(const wchar_t* action);    // window process: send the action to the recorder (true = sent, don't do it here)
    void Notify(const std::wstring& title, const std::wstring& text);
    void OnAction(int index, bool down);
    void RunOnMain(std::function<void()> f) { PostMessageW(hwnd, kDoneMsg, 0, (LPARAM) new std::function<void()>(std::move(f))); }
    std::wstring NewClipPath(const wchar_t* ext, const std::wstring& dir);
    void SamplePerf();
    void UpdateTray();
    Settings Effective() const;             // global settings with the running game's profile applied
};
App& TheApp();
bool AppReady();   // the tray window exists (false in headless test modes)

// images (src/image.cpp)
HRESULT SaveImage(const std::wstring& path, const uint8_t* bgra, UINT w, UINT h, UINT stride, bool jpeg, UINT max_w = 0);
bool CopyImageToClipboard(HWND owner, const uint8_t* bgra, UINT w, UINT h);
bool CopyFilesToClipboard(HWND owner, const std::vector<std::wstring>& files);
int RecoverRecordings(const std::wstring& dir);
// black, rounded popup menu (src/menu.cpp): returns the chosen id, 0 if dismissed
struct MenuItem { int id = 0; std::wstring text; wchar_t glyph = 0; std::wstring right; bool separator = false, danger = false, disabled = false; };
int PopupMenu(const std::vector<MenuItem>& items, POINT at);
void PopupMenuImage(const std::vector<MenuItem>& items, const std::wstring& png);   // test mode: the menu as a picture
// UI window (src/ui/window.cpp)
void OpenMainWindow(int page = -1);
bool MainWindowOpen();
bool MainWindowInFront();   // open, and tone deaf is the app in front
void MainWindowRefresh();
void MainWindowThumbChanged(const std::wstring& clip);   // the library made a new picture for this clip: drop the one in memory
void CloseMainWindow();
void OpenEditorWith(const std::wstring& clip);
// overlay (src/overlay.cpp)
void OverlayUpdate();
void OverlayDestroy();
bool DisplayRect(int number, RECT* out);   // display 1 = main, then left to right (same numbering as recording)
bool EditorBusy();
// clip sound + popup (src/sound.cpp, src/overlay.cpp)
void PlayClipSound(const Settings& s);
bool CheckSoundFile(const std::wstring& path, double* secs);   // readable? and its length
void ClipPopup(const std::wstring& title, const std::wstring& sub);   // on-screen note with the TAO logo, never in recordings   // an export is running (the window process finishes it before exiting)
// window process <-> recorder (src/link.cpp)
void LinkInit(const std::wstring& inst, bool recorder);
void LinkPublish(App& a);
bool LinkPull(App& a);
bool LinkSend(bool to_window, ULONG_PTR cmd, const std::wstring& arg);
LRESULT LinkReceive(App& a, WPARAM from, LPARAM copydata);
void LinkCommand(App& a, ULONG_PTR cmd, const std::wstring& arg);
void LinkOpenUi(App& a, int page, const std::wstring& clip);
void LinkUiExited(App& a);
// in-app updater (src/update.cpp), main thread
struct UpdateInfo { enum State { Idle, Working, Available } state = Idle; std::wstring version, note; };
const UpdateInfo& Update();
void UpdateCheck();
void UpdateInstall();
const std::wstring& AppVersion();
bool NewerVersion(const std::wstring& a, const std::wstring& b);
int WebGet(const std::string& url, std::string* out);   // src/bot.cpp: the HTTP status, 0 = no connection
bool ReadRelease(const std::string& json, std::wstring* version, std::string* url, std::string* sha256);   // GitHub's latest release and its installer
DWORD FindDiscordPid();   // src/games.cpp: Discord's main process (its sound plays in child processes)
