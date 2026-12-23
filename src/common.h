// TAO engine shared types. Pipeline:
//   video: Desktop Duplication, or an opted-in game's own frames (game capture: tao_hook.dll, shared GPU texture)
//          -> GPU VideoProcessor (scale + BGRA->NV12) -> hardware H.264/HEVC MFT (NVENC/AMF/QSV) -> Ring
//   audio: WASAPI (loopback + mic, separate tracks) -> AAC MFT -> Ring
//   save:  snapshot Rings -> MP4 (Media Foundation passthrough mux, no re-encode) -> atomic rename
// Everything ships with Windows: no FFmpeg, no runtime DLLs.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <mftransform.h>
#include <mfreadwrite.h>
#include <strmif.h>
#include <wrl/client.h>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>
using Microsoft::WRL::ComPtr;

void Log(const char* fmt, ...);
// D3D11 device for the window/editor (video.cpp): on the GPU the recorder uses, else the one driving monitor m, else the
// default. On hybrid laptops a device on the other GPU loads a second graphics driver into TAO and wakes that GPU.
HRESULT CreateDeviceFor(HMONITOR m, UINT flags, ID3D11Device** dev, ID3D11DeviceContext** ctx);
void LogMem(const std::wstring& what);   // tao.log: private bytes split into replay buffer + everything else (app.cpp)
const std::wstring& ExeDir();
constexpr UINT kTellMsg = WM_APP + 3;  // engine -> tray: lParam = new std::pair<title, text> for a notification
#define HR(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) { Log("%s:%d %s -> 0x%08lx", __FILE__, __LINE__, #x, (unsigned long)hr_); return hr_; } } while (0)

// 100 ns ticks since process start, from QPC. One clock for video and audio = A/V sync.
int64_t Now100ns();
int64_t QpcTo100ns(int64_t qpc_100ns_abs);  // WASAPI QPC positions (absolute 100 ns) -> our clock

// Encoded bytes live in blocks of their own pages, filled in order: when the last packet of a block is dropped, the block
// goes straight back to Windows. (One heap block per packet left holes: 15-33 MB
// extra once a busy buffer went quiet, in a simulated hour; this way 4 MB.)
struct Block {
    uint8_t* p; size_t cap, used = 0;
    explicit Block(size_t n) : p((uint8_t*)VirtualAlloc(nullptr, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)), cap(p ? n : 0) {}
    ~Block() { if (p) VirtualFree(p, 0, MEM_RELEASE); }
    Block(const Block&) = delete; Block& operator=(const Block&) = delete;
};
struct Packet { int64_t pts, dur; bool key; std::span<const uint8_t> data; std::shared_ptr<Block> block; };   // data points into block
using PacketPtr = std::shared_ptr<const Packet>;

// Rolling window of encoded packets. Trims whole GOPs so a save can always start on a keyframe.
class Ring {
public:
    void Push(PacketPtr p, int64_t window);
    std::vector<PacketPtr> Snapshot();
    size_t Bytes();
private:
    std::mutex m_;
    std::deque<PacketPtr> q_;
    size_t bytes_ = 0;
};

struct Track {
    explicit Track(size_t block_size) : block_size(block_size) {}
    const size_t block_size;
    std::shared_ptr<Block> block;   // being filled (the encoding thread only)
    HRESULT Put(Packet& p, const uint8_t* d, size_t n) {   // copy a packet's bytes in; then Push it
        if (!block || block->cap - block->used < n) block = std::make_shared<Block>(n > block_size ? n : block_size);
        if (!block->p) { block.reset(); return E_OUTOFMEMORY; }
        memcpy(block->p + block->used, d, n);
        p.data = {block->p + block->used, n}; p.block = block; block->used += n;
        return S_OK;
    }
    std::mutex type_m;
    ComPtr<IMFMediaType> type;  // compressed type used by the muxer; set once the first packet exists
    Ring ring;
    std::atomic<uint64_t> bytes{0};                 // all encoded bytes so far (bitrate statistic)
    std::mutex tap_m;
    std::function<void(const PacketPtr&)> tap;      // file recorder, while one is running
    void Push(PacketPtr p, int64_t window) {
        bytes += p->data.size();
        { std::lock_guard<std::mutex> l(tap_m); if (tap) tap(p); }
        ring.Push(std::move(p), window);
    }
};

// Per-game recording profile: [Game.<exe>] in tao.ini. 0 / -1 / "" = use the global setting.
struct GameProfile {
    std::wstring exe, name, path;       // exe file name (the key), display name, full path (custom path)
    bool capture = false;               // game capture (hook) opt-in
    bool auto_record = false;           // start a full recording while it runs
    int fps = 0, height = 0, video_kbps = 0, seconds = 0;
    int mic = -1, system = -1;
    std::wstring hk_save, shot_format;  // per-game save hotkey / screenshot format
    bool hidden = false;                // removed by the user: detection won't list it again
};

// Keyboard + mouse drawn into the recorded video, never on screen (src/inputviz.cpp; Settings > Overlay).
struct InputStyle {
    bool keys = false, mouse = false;
    int pos = 2, scale = 100;   // pos: 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right; scale in %
    std::wstring key = L"111318", press = L"2F50D8", text = L"FFFFFF";   // RRGGBB; text also colours the outlines
    bool On() const { return keys || mouse; }
};
struct ID2D1DeviceContext; struct IDWriteFactory;
uint32_t InputHeld();   // one bit per panel key + mouse button, held right now
void InputPanelSize(const InputStyle& st, float s, float* w, float* h);   // s: size multiplier (1 = 1080p at 100%)
void DrawInputPanel(ID2D1DeviceContext* dc, IDWriteFactory* dw, float x, float y, float s, const InputStyle& st, uint32_t held);
struct InputViz;
struct InputVizDeleter { void operator()(InputViz* v) const; };
InputViz* NewInputViz(const InputStyle& st);
void InputVizStyle(InputViz* v, const InputStyle& st);   // any thread
bool InputVizDraw(InputViz* v, ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* nv12, int w, int h);  // false: off

// Discord Rich Presence (src/discord.cpp). mode: 0 instant replay on, 1 recording, 2 paused, 3 not recording.
struct DiscordState {
    bool on = false, show_game = true;
    int mode = 3;
    std::wstring game, url;
    int64_t since = 0;   // unix seconds: Discord shows the time elapsed since then
    bool operator==(const DiscordState&) const = default;
};
void DiscordUpdate(const DiscordState& s);   // cheap when nothing changed: call it as often as you like
bool DiscordRunning();                         // the Discord app is open on this PC
std::string DiscordActivityJson(const DiscordState& s);   // what goes to Discord ("null" = clear)
const char* DiscordAppId();                    // the tao app in the Discord Developer Portal (presence + clip bot)
std::vector<std::string> DiscordLocalUsers();  // Discord accounts that have been signed in to the Discord app on this PC, the latest last
bool DiscordProbeUser();                       // ask the Discord app on this PC who's signed in (false: Discord isn't open)

// Clip bot (src/bot.cpp): the user's own Discord bot posts their clips (",p name" / "/p name"). Runs in the recorder
// while it's on. The token is kept DPAPI-encrypted in tao.ini: only this Windows user on this PC can read it.
void BotUpdate(bool on, const std::wstring& token_blob, const std::wstring& valorant_key_blob);   // cheap when nothing changed
void RelayUpdate(bool on);                                  // everyone else's PC: answer this person's /p from the clips here
bool BotRelayOk(const std::string& message_json, const std::string& me);   // Discord's copy of a /p: typed by me, and not answered yet
std::wstring BotStatus();                                   // one line for Settings > Discord
std::wstring BotProtectToken(const std::wstring& token);    // -> what goes in tao.ini ("" on failure)
std::string BotUnprotectToken(const std::wstring& blob);
int ShrinkClip(const std::wstring& in, const std::wstring& out, double limit_bytes);   // TAO.exe --shrink; 0 = done
int MakeGif(const std::wstring& in, const std::wstring& out, double limit_bytes);      // tone-deaf.exe --gif (src/editor.cpp); 0 = done
int BotRiotSignIn();                                                                   // tone-deaf.exe --riot: Riot's sign-in page in a window; 0 = signed in
bool WebSignInHere();                                                                  // src/webview.cpp: this PC has the browser for it
std::wstring WebSignIn(const std::wstring& url, const std::wstring& done, const std::wstring& profile, const wchar_t* title, DWORD ms);
struct BotCmd { std::wstring name, arg; };
bool BotParse(const std::wstring& text, BotCmd* out);       // ",p clutch" -> {p, clutch}
int BotScore(const std::wstring& name, const std::wstring& query);   // 0 = no match, higher = better
bool BotReadInteraction(const std::string& json, std::wstring* user, BotCmd* c);   // a / command's user and command
std::string BotClipCard(const std::wstring& name, const std::wstring& game, double dur, int height, int fps, int64_t mtime);   // self-test: a clip post's parts, "flags|title|video|details"
bool BotValId(const std::wstring& arg, std::wstring* name, std::wstring* tag, std::wstring* view);   // ,val [profile|match] "name#tag"
std::wstring BotValLine(const std::string& match_json, const std::string& puuid);   // one Valorant match as one line
bool BotDlId(const std::wstring& arg, std::wstring* who, std::wstring* view);       // ,dl [profile|match] "Steam name, ID or link"
bool BotOwId(const std::wstring& arg, std::wstring* who, std::wstring* view);       // ,ow [profile|comp|heroes] "BattleTag, Steam name, ID or link"
std::wstring BotDlLine(const std::string& history_json);                            // the newest Deadlock match as one line
constexpr unsigned long long kBotRights = 268692496;   // what the bot asks for when it's added: see channels, send, embed links, attach files, read history, manage messages, channels and roles, and ping any role (,ping)
int BotPurgeCount(const std::wstring& arg);                                         // ,purge [1-500]: how many, 0 = not a number
bool BotBulkOk(const std::string& id, const std::string& now_id);                   // a message new enough for Discord to delete in bulk
std::string BotServerTest();                                                        // self-test: ,purge ,remove ,ping ,gif on a pretend Discord; "" = passed
int BotCard(const std::wstring& base, const std::wstring& valorant_key_blob);       // tone-deaf.exe --card; 0 = done

inline const wchar_t* kGetUrl = L"https://github.com/soui1l/tone-deaf";   // the Discord "get" button for everyone but the owner
inline int ThemeIconRes(int theme) { return theme >= 0 && theme < 3 ? 11 + theme : 1; }   // icon resource for an ASCII theme (1 = the app icon)

struct Settings {
    // video
    bool replay = true;                 // instant replay buffer on
    bool auto_record = false;           // start a file recording whenever a game is detected (stops when it closes)
    int seconds = 30, long_seconds = 60;
    int fps = 60, width = 1920, height = 1080;  // width/height 0 = native size of the source
    std::wstring preset = L"custom";    // performance|balanced|high|max|custom
    int video_kbps = 20000, keyframe_sec = 1;
    std::wstring codec = L"h264", encoder = L"auto", rate = L"cbr";  // h264|hevc|av1, auto|nvidia|amd|intel|software, cbr|vbr
    std::wstring source = L"monitor";   // monitor|window
    int monitor = 1;                    // 1 = main display, 2.. = the others left to right
    std::wstring window;                // window capture target: exe name
    bool hevc = false;                  // derived from codec
    // audio
    bool system_audio = true, mic = true, mic_in_replay = true, game_track = false, discord_track = false;
    int system_vol = 100, mic_vol = 100, game_vol = 100, discord_vol = 100, audio_kbps = 160, sample_rate = 48000, sync_ms = 0;
    std::wstring mic_device, out_device;  // endpoint ids, "" = Windows default
    bool noise_gate = false, noise_suppress = false, echo_cancel = false, monitor_mic = false, ptt = false;
    int gate_db = -45;
    // clips & screenshots
    std::wstring out_dir, shot_dir, shot_format = L"png";
    bool shot_clipboard = false;
    bool cleanup = false;               // auto-delete; its rules (0 = that rule is off): age, storage cap, days since last opened
    int cleanup_days = 0, cleanup_gb = 0, cleanup_unopened = 0;
    bool cleanup_keep_fav = true;
    // general
    bool notify = true, start_with_windows = false, start_minimized = true, close_to_tray = true;
    int inactive_min = 0;               // pause replay after N minutes without input (0 = never)
    std::wstring privacy_apps;          // pause recording while one of these exes is in front (comma list)
    std::wstring accent = L"4C7DFF", hidden_nav;
    int ui_tone = 0, ui_font = 0, ui_round = 0, ui_motion = 2;   // tone: 0 ink, 1 graphite, 2 midnight; heading font: 0 condensed, 1 grotesk, 2 mono; corners: 0 sharp, 1 soft; motion: 0 off, 1 calm, 2 full
    bool ui_ascii = true, ui_splash = true;   // the ASCII field behind the pages; the startup animation
    int ui_theme = 0;                   // ASCII theme: 0 flowers, 1 koi, 2 eye, 3 custom (your accent, tone and background)
    int ui_rev = 0;                     // 2 = settings already moved to the tone deaf look (0.2 UI)
    int library_layout = 0;             // 0 grid, 1 list
    bool sidebar_hover = false;         // the icon sidebar slides open with page names when the mouse is over it
    bool bg_gradient = false;
    bool bg_picture = false;            // background picture (copied next to TAO.exe), blurred and dimmed like frosted glass
    std::wstring bg_image;
    int top_style = 0, home_cat = 0;    // top bar: 0 pill, 1 the pill is a lying cat (default), 2 one bar across the top; Home cat: 0 off, 1 on the clips card (default), 2 peeking
    std::wstring home_banner;           // picture shown at the top of Home instead of the status cards (copied next to TAO.exe)           // window background: solid black (default) or a gradient tinted with the accent color
    bool clip_sound = true, clip_popup = true;   // when a clip/screenshot is saved: play a sound, show a popup on screen
    int clip_sound_vol = 70;            // %
    std::wstring clip_sound_file;       // own sound (copied next to TAO.exe, max 5 s); empty = TAO's built-in sound
    // overlay
    bool overlay = false, ov_rec = true, ov_time = true, ov_mic = true, ov_fps = true, ov_game = true, ov_perf = false;
    int overlay_pos = 1, overlay_scale = 100, overlay_opacity = 85;  // pos: 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right
    InputStyle input;                   // keyboard + mouse in clips
    // Discord: "TAO" on the user's Discord profile (only via the Discord app on this PC); optional download button
    bool discord_rpc = true, discord_game = true;
    std::wstring discord_url = kGetUrl;   // the "use tone deaf" button
    bool bot = false;                   // clip bot (Settings > Discord)
    std::wstring bot_token;             // DPAPI-encrypted ("dpapi:...")
    std::wstring val_key;               // HenrikDev API key for ,val, DPAPI-encrypted like the token
    bool post_clips = true;             // /p in Discord posts this PC's clips, for the account signed in here (not on the bot owner's PC: the bot does it)
    // hotkeys: action key -> combo ("" = off)
    std::vector<std::pair<std::wstring, std::wstring>> hotkeys;
    // games
    std::vector<GameProfile> profiles;
    std::vector<std::wstring> games;    // derived: exes opted in to game capture
    std::wstring hotkey;                // derived: save-replay combo, for messages
    std::wstring Hotkey(const std::wstring& action) const {
        for (auto& h : hotkeys) if (h.first == action) return h.second;
        return L"";
    }
};
// How much the replay rings keep: the longer of the two replay lengths (a few seconds when instant replay is off and
// the engine only runs for a file recording).
inline int64_t ReplayWindow(const Settings& s, int extra) {
    int sec = s.replay ? (s.seconds > s.long_seconds ? s.seconds : s.long_seconds) : 1;
    return (int64_t)(sec + extra) * 10000000;
}
Settings LoadSettings(const std::wstring& ini);
void SaveSettings(const std::wstring& ini, const Settings& s);
struct ActionDef { const wchar_t* key; const wchar_t* name; const wchar_t* def; };
const std::vector<ActionDef>& Actions();  // every hotkey-able action, with its default key

struct Stats {
    std::atomic<int64_t> frames{0}, dropped{0}, encoded{0}, audio_packets{0}, game_frames{0}, late{0}, busy{0};  // dropped = late (loop woke too late) + busy (encoder had no free input)
    std::atomic<int64_t> enc_us{0};
    std::atomic<float> source_fps{0};  // frames/s the source shows: game presents (game capture) or desktop updates (screen)  // encoding latency: frame handed to the encoder -> compressed packet out (smoothed)
    std::atomic<bool> game{false};  // true while recording a game's own frames instead of the screen
    std::atomic<bool> window{false};  // true while recording one window (Windows.Graphics.Capture)
};

#include "hook_shared.h"
DWORD FindGame(const std::vector<std::wstring>& games, std::wstring* name, std::wstring* path);
const wchar_t* AntiCheat(const std::wstring& name, const std::wstring& path);  // why hooking is refused, or nullptr
bool InjectHook(DWORD pid);

// Window capture (src/wgc.cpp, Windows.Graphics.Capture)
struct WinCap;
struct WinCapDeleter { void operator()(WinCap* w) const; };
WinCap* StartWindowCapture(ID3D11Device* dev, HWND hwnd);        // nullptr if the window can't be captured
ID3D11Texture2D* NextWindowFrame(WinCap* w, UINT* cw, UINT* ch); // newest frame since the last call, or nullptr
HWND WindowCaptureTarget(WinCap* w);
HWND FindProgramWindow(const std::wstring& exe);
RECT WindowClientCrop(HWND h, UINT cw, UINT ch);   // the part of a cw x ch window-capture frame that is the game (no title bar/borders)

// Screenshot result: full-resolution BGRA pixels of the recorded source (empty on failure).
using ShotFn = std::function<void(std::vector<uint8_t>&& bgra, UINT w, UINT h)>;

class VideoEngine {
public:
    ~VideoEngine();
    HRESULT Start(const Settings& s);
    void Stop();
    void ForceKeyframe() { want_key_ = true; }       // next frame becomes a keyframe (file recording start/resume)
    void RequestScreenshot(ShotFn done);             // answered on the capture thread with the next source frame
    void SetPaused(bool p) { paused_ = p; }          // privacy/inactivity pause: frames stop going to the encoder
    void SetInputStyle(const InputStyle& st) { if (iv_) InputVizStyle(iv_.get(), st); }  // live: no restart
    Track track{2 << 20};
    Stats stats;
    std::wstring encoder_name;
    std::atomic<HWND> notify{nullptr};
    int out_w = 0, out_h = 0;                        // recording size actually used (native resolves here)
    std::wstring codec_used;                         // what the encoder really produces (after fallbacks)
private:
    struct Proc {  // one VideoProcessor per source size
        ComPtr<ID3D11VideoProcessorEnumerator> ven;
        ComPtr<ID3D11VideoProcessor> vp;
        ComPtr<ID3D11VideoProcessorOutputView> out;  // writes into latest_
    };
    HRESULT Init();
    HRESULT MakeProc(UINT w, UINT h, UINT rotation, Proc& p);
    void Letterbox(Proc& p, UINT w, UINT h);   // where a w x h picture lands in the recording (black bars if needed)
    HRESULT OpenGameFrames();
    HRESULT OpenDuplication();
    void PollGame();
    bool GameFrame();
    void CloseGame(bool refuse);
    void Tell(const wchar_t* title, const std::wstring& text);
    void TakeShot(ID3D11Texture2D* src);
    void ShotFromGdi();
    std::atomic<bool> want_key_{false}, paused_{false};
    // What the capture thread is doing right now; a stop that takes too long logs it (shared: outlives the engine).
    std::shared_ptr<std::atomic<const char*>> phase_ = std::make_shared<std::atomic<const char*>>("starting");
    // window capture
    void PollWindow();
    std::unique_ptr<WinCap, WinCapDeleter> wgc_;
    std::unique_ptr<InputViz, InputVizDeleter> iv_;
    Proc win_;
    UINT win_w_ = 0, win_h_ = 0, crop_w_ = 0, crop_h_ = 0;
    ID3D11Texture2D* win_src_ = nullptr;
    ComPtr<ID3D11VideoProcessorInputView> win_view_;
    int64_t wgc_retry_ = 0;
    // software (CPU) encoder path: synchronous MFT fed from a CPU copy of the NV12 frame
    bool sync_ = false;
    int codec_ = 0;   // 0 H.264, 1 HEVC, 2 AV1
    ComPtr<ID3D11Texture2D> staging_;
    HRESULT SubmitSoftware(int64_t t, int64_t dur);
    ComPtr<ICodecAPI> api_;
    std::mutex shot_m_;
    ShotFn shot_cb_;
    std::atomic<int64_t> shot_since_{0};
    int64_t lat_pts_[16] = {}, lat_t_[16] = {};  // submit time per sample time, for the encoding-latency stat  // when a screenshot was requested (0 = none pending)
    HRESULT CreateEncoder();
    HRESULT DrainEncoder();
    HRESULT HandleOutput();
    void Loop();
    Settings s_;
    std::thread th_;
    std::atomic<bool> run_{false};
    ComPtr<IDXGIAdapter1> adapter_;
    ComPtr<IDXGIOutput1> output_;
    ComPtr<ID3D11Device> dev_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<IDXGIOutputDuplication> dup_;
    ComPtr<ID3D11VideoDevice> vdev_;
    ComPtr<ID3D11VideoContext> vctx_;
    Proc dda_, game_;
    ComPtr<ID3D11Texture2D> latest_;
    ID3D11Texture2D* cached_src_ = nullptr;  // DDA usually hands back the same texture: reuse its input view
    ComPtr<ID3D11VideoProcessorInputView> cached_view_;
    static constexpr int kPool = 8;
    ComPtr<ID3D11Texture2D> pool_tex_[kPool];
    ComPtr<IMFSample> pool_[kPool];
    ComPtr<IMFDXGIDeviceManager> devmgr_;
    ComPtr<IMFTransform> mft_;
    ComPtr<IMFMediaEventGenerator> events_;
    DWORD in_id_ = 0, out_id_ = 0;
    int credits_ = 0;
    bool provides_samples_ = true, have_header_ = false;
    DXGI_OUTPUT_DESC out_desc_{};
    // game capture
    HANDLE game_map_ = nullptr, game_proc_ = nullptr;
    HookShared* game_sh_ = nullptr;
    DWORD game_pid_ = 0, refused_pid_ = 0;
    int64_t game_since_ = 0;
    long game_gen_ = -1;
    bool game_active_ = false;  // first game frame arrived: duplication released until the game exits
    std::wstring game_name_;
    ComPtr<ID3D11Texture2D> game_tex_[kHookTex];           // the hook's frame textures (see hook_shared.h)
    ComPtr<ID3D11VideoProcessorInputView> game_view_[kHookTex];
    ComPtr<ID3D11Fence> game_fence_;                       // reaches n once the game's copy of frame n is finished
    int64_t game_taken_ = 0, health_ = 0;
};

class AudioSource {
public:
    enum Kind { kSystem, kMic, kProcess };
    AudioSource();
    ~AudioSource();
    // kProcess: `target` returns the process id to record (0 = none right now; the track stays silent until it appears).
    HRESULT Start(Kind kind, const Settings& s, std::function<DWORD()> target = nullptr);
    void Stop();
    std::wstring Status();                                 // e.g. which voice effects the mic offers, or "waiting for the app"
    void SetStatus(const std::wstring& s);                 // (also the window process mirroring the recorder's status)
    std::atomic<bool> monitor_on{false};                   // play the processed mic on the default output
    void SetGain(float g) { gain_ = g; }                    // volume (0 = muted)
    void SetPtt(bool down) { ptt_down_ = down; }
    void SetGate(bool on, int db);                         // noise gate: silence below db (dBFS)
    std::atomic<bool> ptt_mode{false};                     // push-to-talk: silent unless the key is held
    std::atomic<int> sync_ms{0};                           // shift this track later (+) or earlier (-)
    std::atomic<float> level{0}, peak{0};                  // 0..1 for the level meters
    Track track{128 << 10};
    Stats* stats = nullptr;
private:
    struct Monitor;
    void Loop();
    HRESULT Run();
    HRESULT EnsureEncoder();
    HRESULT Feed(const int16_t* pcm, UINT32 frames);
    void KeepContinuous();
    void Process(int16_t* pcm, UINT32 frames);
    const char* Name() const;
    Kind kind_ = kSystem;
    UINT32 rate_ = 48000;
    std::function<DWORD()> target_;
    std::unique_ptr<Monitor> monitor_;
    std::mutex status_m_;
    std::wstring status_;
    std::atomic<float> gain_{1}, gate_thr_{0.005f};
    std::atomic<bool> ptt_down_{false}, gate_on_{false};
    float gate_gain_ = 1, env_ = 0, peak_hold_ = 0;
    std::vector<int16_t> buf_;
    Settings s_;
    std::thread th_;
    std::atomic<bool> run_{false};
    ComPtr<IMFTransform> aac_;
    int64_t start_ = 0, written_ = 0;  // samples fed since start_ (our clock)
};

// (id, friendly name) of active audio endpoints; id "" is not included (callers add "Windows default").
std::vector<std::pair<std::wstring, std::wstring>> ListAudioDevices(bool capture);
std::vector<std::wstring> ListDisplays();   // "2560 x 1440 (main)", numbered 1.. in the engine's order
HRESULT SaveClip(const std::wstring& path, Track& video, std::vector<Track*> audio, int seconds, int64_t* base_out = nullptr);
HRESULT ProbeClip(const std::wstring& path, double* seconds, int* video_frames, int* audio_streams);
