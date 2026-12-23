// Settings: tao.ini next to TAO.exe (portable: copy the folder and everything comes along). The app writes it; people
// can still edit it in Notepad. One table binds every option to its section/key, so load and save never drift apart.
#include "common.h"
#include <shlobj.h>
#include <algorithm>

const std::vector<ActionDef>& Actions() {
    // Defaults avoid NVIDIA's own keys (Alt+F9/F10/F1, Alt+Z) and Windows' (Win+Alt+R/G, PrintScreen).
    static const std::vector<ActionDef> a = {
        {L"save", L"Save instant replay (short)", L"Alt+F11"},
        {L"save_long", L"Save instant replay (long)", L"Alt+F12"},
        {L"rec_start", L"Start recording", L"Ctrl+Alt+F9"},
        {L"rec_stop", L"Stop recording", L"Ctrl+Alt+F10"},
        {L"rec_pause", L"Pause recording", L"Ctrl+Alt+F11"},
        {L"rec_resume", L"Resume recording", L"Ctrl+Alt+F12"},
        {L"rec_cancel", L"Cancel current recording", L"Ctrl+Alt+X"},
        {L"mic_toggle", L"Mute / unmute microphone", L"Ctrl+Alt+M"},
        {L"ptt", L"Push-to-talk (hold)", L""},
        {L"overlay", L"Show / hide overlay", L"Ctrl+Alt+O"},
        {L"screenshot", L"Take screenshot", L"Alt+F8"},
        {L"editor", L"Open last clip in the editor", L"Ctrl+Alt+E"},
        {L"bookmark", L"Add bookmark", L"Ctrl+Alt+B"},
    };
    return a;
}

namespace {
std::wstring Get(const std::wstring& f, const wchar_t* sec, const wchar_t* key, const wchar_t* def) {
    wchar_t buf[4096]; GetPrivateProfileStringW(sec, key, def, buf, 4096, f.c_str()); return buf;
}
void Put(const std::wstring& f, const wchar_t* sec, const wchar_t* key, const std::wstring& v) { WritePrivateProfileStringW(sec, key, v.c_str(), f.c_str()); }

struct Bind { const wchar_t* sec; const wchar_t* key; char t; void* p; int lo, hi; };  // t: i int, b bool, s string
std::vector<Bind> Binds(Settings& s) {
    return {
        {L"Recording", L"replay", 'b', &s.replay}, {L"Recording", L"auto_record", 'b', &s.auto_record}, {L"Recording", L"seconds", 'i', &s.seconds, 15, 180},
        {L"Recording", L"long_seconds", 'i', &s.long_seconds, 15, 180}, {L"Recording", L"fps", 'i', &s.fps, 10, 240},
        {L"Recording", L"width", 'i', &s.width, 0, 7680}, {L"Recording", L"height", 'i', &s.height, 0, 4320},
        {L"Recording", L"preset", 's', &s.preset}, {L"Recording", L"video_kbps", 'i', &s.video_kbps, 500, 200000},
        {L"Recording", L"keyframe_sec", 'i', &s.keyframe_sec, 1, 10}, {L"Recording", L"codec", 's', &s.codec},
        {L"Recording", L"encoder", 's', &s.encoder}, {L"Recording", L"rate", 's', &s.rate}, {L"Recording", L"source", 's', &s.source},
        {L"Recording", L"monitor", 'i', &s.monitor, 1, 16}, {L"Recording", L"window", 's', &s.window},
        {L"Audio", L"system", 'b', &s.system_audio}, {L"Audio", L"mic", 'b', &s.mic}, {L"Audio", L"mic_in_replay", 'b', &s.mic_in_replay},
        {L"Audio", L"game_track", 'b', &s.game_track}, {L"Audio", L"discord_track", 'b', &s.discord_track},
        {L"Audio", L"system_vol", 'i', &s.system_vol, 0, 200}, {L"Audio", L"mic_vol", 'i', &s.mic_vol, 0, 200},
        {L"Audio", L"game_vol", 'i', &s.game_vol, 0, 200}, {L"Audio", L"discord_vol", 'i', &s.discord_vol, 0, 200},
        {L"Audio", L"audio_kbps", 'i', &s.audio_kbps, 96, 192}, {L"Audio", L"sample_rate", 'i', &s.sample_rate, 44100, 48000},
        {L"Audio", L"sync_ms", 'i', &s.sync_ms, -500, 500}, {L"Audio", L"mic_device", 's', &s.mic_device},
        {L"Audio", L"out_device", 's', &s.out_device}, {L"Audio", L"noise_gate", 'b', &s.noise_gate}, {L"Audio", L"gate_db", 'i', &s.gate_db, -80, -10},
        {L"Audio", L"noise_suppress", 'b', &s.noise_suppress}, {L"Audio", L"echo_cancel", 'b', &s.echo_cancel},
        {L"Audio", L"monitor_mic", 'b', &s.monitor_mic}, {L"Audio", L"ptt", 'b', &s.ptt},
        {L"Clips", L"output_dir", 's', &s.out_dir}, {L"Clips", L"screenshot_dir", 's', &s.shot_dir},
        {L"Clips", L"screenshot_format", 's', &s.shot_format}, {L"Clips", L"screenshot_clipboard", 'b', &s.shot_clipboard},
        {L"Clips", L"cleanup_days", 'i', &s.cleanup_days, 0, 3650}, {L"Clips", L"cleanup_gb", 'i', &s.cleanup_gb, 0, 100000},
        {L"Clips", L"cleanup_keep_favorites", 'b', &s.cleanup_keep_fav}, {L"Clips", L"cleanup", 'b', &s.cleanup},
        {L"Clips", L"cleanup_unopened_days", 'i', &s.cleanup_unopened, 0, 3650},
        {L"General", L"notify", 'b', &s.notify}, {L"General", L"start_with_windows", 'b', &s.start_with_windows},
        {L"General", L"start_minimized", 'b', &s.start_minimized}, {L"General", L"close_to_tray", 'b', &s.close_to_tray},
        {L"General", L"inactive_minutes", 'i', &s.inactive_min, 0, 600}, {L"General", L"privacy_apps", 's', &s.privacy_apps},
        {L"General", L"accent", 's', &s.accent}, {L"General", L"ui_tone", 'i', &s.ui_tone, 0, 2}, {L"General", L"ui_font", 'i', &s.ui_font, 0, 2}, {L"General", L"ui_round", 'i', &s.ui_round, 0, 1}, {L"General", L"ui_motion", 'i', &s.ui_motion, 0, 2}, {L"General", L"ui_ascii", 'b', &s.ui_ascii}, {L"General", L"ui_splash", 'b', &s.ui_splash}, {L"General", L"ui_rev", 'i', &s.ui_rev, 0, 99}, {L"General", L"ui_theme", 'i', &s.ui_theme, 0, 3}, {L"General", L"hidden_nav", 's', &s.hidden_nav},
        {L"General", L"library_layout", 'i', &s.library_layout, 0, 1}, {L"General", L"sidebar_hover", 'b', &s.sidebar_hover}, {L"General", L"bg_gradient", 'b', &s.bg_gradient}, {L"General", L"bg_picture", 'b', &s.bg_picture}, {L"General", L"bg_image", 's', &s.bg_image}, {L"General", L"home_banner", 's', &s.home_banner}, {L"General", L"top_bar", 'i', &s.top_style, 0, 2}, {L"General", L"clips_cat", 'i', &s.home_cat, 0, 2},
        {L"Audio", L"clip_sound", 'b', &s.clip_sound}, {L"Audio", L"clip_sound_vol", 'i', &s.clip_sound_vol, 0, 100},
        {L"Audio", L"clip_sound_file", 's', &s.clip_sound_file}, {L"Overlay", L"clip_popup", 'b', &s.clip_popup},
        {L"Overlay", L"enabled", 'b', &s.overlay}, {L"Overlay", L"position", 'i', &s.overlay_pos, 0, 3},
        {L"Overlay", L"scale", 'i', &s.overlay_scale, 50, 250}, {L"Overlay", L"opacity", 'i', &s.overlay_opacity, 20, 100},
        {L"Overlay", L"show_recording", 'b', &s.ov_rec}, {L"Overlay", L"show_time", 'b', &s.ov_time}, {L"Overlay", L"show_mic", 'b', &s.ov_mic},
        {L"Overlay", L"show_fps", 'b', &s.ov_fps}, {L"Overlay", L"show_game", 'b', &s.ov_game}, {L"Overlay", L"show_performance", 'b', &s.ov_perf},
        {L"InputOverlay", L"keys", 'b', &s.input.keys}, {L"InputOverlay", L"mouse", 'b', &s.input.mouse},
        {L"InputOverlay", L"position", 'i', &s.input.pos, 0, 3}, {L"InputOverlay", L"scale", 'i', &s.input.scale, 50, 200},
        {L"InputOverlay", L"key_color", 's', &s.input.key},
        {L"InputOverlay", L"pressed_color", 's', &s.input.press}, {L"InputOverlay", L"text_color", 's', &s.input.text},
        {L"Discord", L"rich_presence", 'b', &s.discord_rpc}, {L"Discord", L"show_game", 'b', &s.discord_game}, {L"Discord", L"button_link", 's', &s.discord_url},
        {L"Discord", L"clip_bot", 'b', &s.bot}, {L"Discord", L"clip_bot_token", 's', &s.bot_token}, {L"Discord", L"valorant_key", 's', &s.val_key},
        {L"Discord", L"post_my_clips", 'b', &s.post_clips}
    };
}

std::wstring Trim(std::wstring v) { v.erase(0, v.find_first_not_of(L" \t")); v.erase(v.find_last_not_of(L" \t") + 1); return v; }
std::vector<std::wstring> Split(const std::wstring& s) {
    std::vector<std::wstring> out;
    for (size_t p = 0; p <= s.size();) {
        size_t e = s.find(L',', p); if (e == std::wstring::npos) e = s.size();
        std::wstring t = Trim(s.substr(p, e - p)); if (!t.empty()) out.push_back(t);
        p = e + 1;
    }
    return out;
}
std::vector<std::wstring> GameSections(const std::wstring& f) {
    std::vector<wchar_t> buf(65536);
    DWORD n = GetPrivateProfileSectionNamesW(buf.data(), (DWORD)buf.size(), f.c_str());
    std::vector<std::wstring> out;
    for (DWORD i = 0; i < n;) { std::wstring s = buf.data() + i; i += (DWORD)s.size() + 1; if (s.rfind(L"Game.", 0) == 0) out.push_back(s); }
    return out;
}
std::wstring Known(REFKNOWNFOLDERID id, const wchar_t* sub, const std::wstring& fallback) {
    PWSTR p = nullptr; std::wstring r = fallback;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) r = std::wstring(p) + sub;
    CoTaskMemFree(p);
    return r;
}
}  // namespace

Settings LoadSettings(const std::wstring& f) {
    Settings s;
    bool fresh = GetFileAttributesW(f.c_str()) == INVALID_FILE_ATTRIBUTES;
    if (fresh) {
        if (FILE* fp = _wfopen(f.c_str(), L"wb")) {
            fputs("; TAO settings. TAO's Settings pages write this file; you can also edit it here (restart TAO after).\r\n", fp);
            fclose(fp);
        }
    }
    for (auto& b : Binds(s)) {
        if (b.t == 's') { auto* p = (std::wstring*)b.p; *p = Get(f, b.sec, b.key, p->c_str()); }
        else {
            int def = b.t == 'b' ? *(bool*)b.p : *(int*)b.p, v = GetPrivateProfileIntW(b.sec, b.key, def, f.c_str());
            if (b.t == 'b') *(bool*)b.p = v != 0; else *(int*)b.p = std::clamp(v, b.lo, b.hi);
        }
    }
    if (Get(f, L"Clips", L"cleanup", L"").empty()) s.cleanup = s.cleanup_days > 0 || s.cleanup_gb > 0;   // up to 0.3.12 there was no switch: a rule that was set stays on
    // Older tao.ini files: [General] output_dir / hotkey, [GameCapture] games.
    if (s.out_dir.empty()) s.out_dir = Get(f, L"General", L"output_dir", L"");
    std::wstring legacy_hk = Get(f, L"General", L"hotkey", L"");
    for (auto& a : Actions()) {
        std::wstring v = Get(f, L"Hotkeys", a.key, L"\x01");
        if (v == L"\x01") v = (std::wstring(a.key) == L"save" && !legacy_hk.empty()) ? legacy_hk : a.def;
        s.hotkeys.push_back({a.key, v});
    }
    for (auto& sec : GameSections(f)) {
        GameProfile g;
        g.exe = sec.substr(5);
        g.name = Get(f, sec.c_str(), L"name", g.exe.c_str());
        g.path = Get(f, sec.c_str(), L"path", L"");
        auto gi = [&](const wchar_t* k, int d) { return (int)GetPrivateProfileIntW(sec.c_str(), k, d, f.c_str()); };
        g.capture = gi(L"game_capture", 0) != 0; g.auto_record = gi(L"auto_record", 0) != 0; g.hidden = gi(L"hidden", 0) != 0;
        g.fps = gi(L"fps", 0); g.height = gi(L"height", 0); g.video_kbps = gi(L"video_kbps", 0); g.seconds = gi(L"seconds", 0);
        g.mic = gi(L"mic", -1); g.system = gi(L"system", -1);
        g.hk_save = Get(f, sec.c_str(), L"hotkey_save", L""); g.shot_format = Get(f, sec.c_str(), L"screenshot_format", L"");
        s.profiles.push_back(g);
    }
    for (auto& exe : Split(Get(f, L"GameCapture", L"games", L""))) {
        auto it = std::find_if(s.profiles.begin(), s.profiles.end(), [&](auto& g) { return _wcsicmp(g.exe.c_str(), exe.c_str()) == 0; });
        if (it == s.profiles.end()) { GameProfile g; g.exe = g.name = exe; g.capture = true; s.profiles.push_back(g); }
        else it->capture = true;
    }
    if (s.out_dir.empty()) s.out_dir = Known(FOLDERID_Videos, L"\\tone deaf", ExeDir() + L"\\Clips");
    if (s.shot_dir.empty()) s.shot_dir = Known(FOLDERID_Pictures, L"\\tone deaf", ExeDir() + L"\\Screenshots");
    SHCreateDirectoryExW(nullptr, s.out_dir.c_str(), nullptr);
    SHCreateDirectoryExW(nullptr, s.shot_dir.c_str(), nullptr);
    if (s.ui_rev < 2) {   // first start of the tone deaf UI: the old default purple and the cats give way to the new look (Appearance brings them back)
        if (s.accent == L"7C6CF6") s.accent = L"4C7DFF";
        s.top_style = 0; s.home_cat = 0; s.ui_rev = 2; fresh = true;
    }
    if (s.input.key == L"3A3A40" && s.input.press == L"C8D46A") { InputStyle now; s.input.key = now.key; s.input.press = now.press; }   // the keyboard's colours up to 0.3.4, never changed
    if (s.codec != L"hevc" && s.codec != L"av1") s.codec = L"h264";
    s.hevc = s.codec == L"hevc";
    s.games.clear();
    for (auto& g : s.profiles) if (g.capture && !g.hidden) s.games.push_back(g.exe);
    s.hotkey = s.Hotkey(L"save");
    for (std::wstring* p : {&s.home_banner, &s.bg_image, &s.clip_sound_file}) {   // the folder moved (0.2.1 rename, a copied folder): the same file next to the exe
        size_t k = p->find_last_of(L'\\');
        if (k == std::wstring::npos || GetFileAttributesW(p->c_str()) != INVALID_FILE_ATTRIBUTES) continue;
        std::wstring here = ExeDir() + p->substr(k);
        if (GetFileAttributesW(here.c_str()) != INVALID_FILE_ATTRIBUTES) *p = here;
    }
    if (s.discord_url == L"https://github.com/soui1l/TAO") s.discord_url = kGetUrl;   // the repo was renamed
    if (fresh) SaveSettings(f, s);
    return s;
}

void SaveSettings(const std::wstring& f, const Settings& in) {
    Settings s = in;  // Binds() needs non-const pointers
    for (auto& b : Binds(s)) {
        if (b.t == 's') Put(f, b.sec, b.key, *(std::wstring*)b.p);
        else Put(f, b.sec, b.key, std::to_wstring(b.t == 'b' ? (int)*(bool*)b.p : *(int*)b.p));
    }
    for (auto& h : s.hotkeys) Put(f, L"Hotkeys", h.first.c_str(), h.second);
    WritePrivateProfileStringW(L"GameCapture", nullptr, nullptr, f.c_str());   // replaced by per-game sections
    WritePrivateProfileStringW(L"General", L"hotkey", nullptr, f.c_str());
    WritePrivateProfileStringW(L"General", L"output_dir", nullptr, f.c_str());
    for (auto& sec : GameSections(f)) {
        bool keep = std::any_of(s.profiles.begin(), s.profiles.end(), [&](auto& g) { return L"Game." + g.exe == sec; });
        if (!keep) WritePrivateProfileStringW(sec.c_str(), nullptr, nullptr, f.c_str());
    }
    for (auto& g : s.profiles) {
        std::wstring sec = L"Game." + g.exe;
        auto pi = [&](const wchar_t* k, int v) { Put(f, sec.c_str(), k, std::to_wstring(v)); };
        Put(f, sec.c_str(), L"name", g.name); Put(f, sec.c_str(), L"path", g.path);
        pi(L"game_capture", g.capture); pi(L"auto_record", g.auto_record); pi(L"hidden", g.hidden);
        pi(L"fps", g.fps); pi(L"height", g.height); pi(L"video_kbps", g.video_kbps); pi(L"seconds", g.seconds);
        pi(L"mic", g.mic); pi(L"system", g.system);
        Put(f, sec.c_str(), L"hotkey_save", g.hk_save); Put(f, sec.c_str(), L"screenshot_format", g.shot_format);
    }
}
