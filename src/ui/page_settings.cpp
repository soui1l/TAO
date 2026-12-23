// Recording, Audio and Settings pages. Changes apply immediately; the few that need the recorder restarted
// (resolution, encoder, devices...) wait for the Apply bar so the replay buffer isn't thrown away by surprise.
#include "pages.h"
#include "../library.h"
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>

namespace page {
namespace {
std::wstring Kbps(int k) { wchar_t b[32]; swprintf(b, 32, k >= 1000 ? L"%.1f Mbps" : L"%.0f kbps", k >= 1000 ? k / 1000.0 : (double)k); return b; }

// Bitrate that looks good for a size/fps/codec: ~0.15 bits per pixel per frame for H.264 (1080p60 -> ~19 Mbps).
int AutoKbps(int w, int h, int fps, const std::wstring& codec) {
    double k = (double)w * h * fps * 0.15 / 1000 * (codec == L"hevc" ? 0.6 : codec == L"av1" ? 0.5 : 1.0);
    return std::clamp((int)(k / 500 + 0.5) * 500, 2000, 150000);
}

struct Preset { const wchar_t* key; const wchar_t* name; int h, fps; double kbps_scale; const wchar_t* help; };
const Preset kPresets[] = {
    {L"performance", L"Performance", 720, 60, 0.85, L"720p 60 fps: lightest on older PCs, small files."},
    {L"balanced", L"Balanced", 1080, 60, 0.65, L"1080p 60 fps at a moderate bitrate: good quality, modest files."},
    {L"high", L"High quality", 1080, 60, 1.0, L"1080p 60 fps at a generous bitrate."},
    {L"max", L"Maximum", 0, 60, 1.6, L"Your display's full resolution, 60 fps, very high bitrate (big files)."},
    {L"custom", L"Custom", -1, -1, 0, L"Choose every value yourself below."},
};


// Rows are drawn in two passes so the card background sits under them: measure, then draw.
// A row of n checkboxes (colw wide each) that wraps to the width the row gets.
Rect GridRow(Ui& u, float x, float& y, float w, const std::wstring& label, const std::wstring& help, int n, float colw, float ctrl_w) {
    float cw = w - ctrl_w - 40 < (help.empty() ? 110 : 200) ? std::min(ctrl_w, w - 40) : ctrl_w;   // same rule as Row()
    int cols = std::max(1, (int)(cw / colw));
    return Row(u, x, y, w, label, help, ctrl_w, (n + cols - 1) / cols * 36.f + 20);
}
// Clip bot token: read from the clipboard (it's never shown or typed), then wiped from it.
std::wstring ClipboardText() {
    std::wstring t;
    if (!OpenClipboard(nullptr)) return t;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) if (auto p = (const wchar_t*)GlobalLock(h)) { t = p; GlobalUnlock(h); }
    CloseClipboard();
    t.erase(0, t.find_first_not_of(L" \t\r\n")); t.erase(t.find_last_not_of(L" \t\r\n") + 1);
    return t;
}
bool LooksLikeToken(const std::wstring& t) {   // three base64url parts: "MTU4...xyz.GaBcDe.abc..."
    if (t.size() < 50 || t.size() > 120 || std::count(t.begin(), t.end(), L'.') != 2) return false;
    return std::all_of(t.begin(), t.end(), [](wchar_t c) { return iswalnum(c) || c == L'.' || c == L'_' || c == L'-'; });
}
std::wstring AppId() { const char* id = DiscordAppId(); return std::wstring(id, id + strlen(id)); }

Rect Cell(Rect r, int i, float colw) { int cols = std::max(1, (int)(r.w / colw)); return {r.x + (i % cols) * colw, r.y + (i / cols) * 36.f, colw - 6, 32}; }

template <typename F> float CardBlock(Ui& u, float x, float y, float w, F rows) {
    float h = 0;
    { Rect clip{-10000, -10000, 1, 1}; u.PushClip(clip); float yy = y + 4; rows(yy, true); h = yy - y + 4; u.PopClip(); }
    Card(u, {x, y, w, h});
    float yy = y + 4; rows(yy, false);
    return y + h + 22;
}
}  // namespace

// =============================================================== Recording

void Recording(Ctx& c) {
    Ui& u = c.u; App& a = c.a; Settings& d = c.d;
    BeginScroll(u, Ui::Id(L"rec-scroll"), c.r);
    float x = c.r.x + 32, w = std::min(c.r.w - 64, 980.f), y = c.r.y + 28;
    Header(u, {x, y, w, 64}, L"Recording", L"Instant replay, video quality and what tone deaf records.");
    y += 80;

    y = Section(u, x, y, w, L"Instant replay", L"tone deaf keeps the last moments in memory (never on disk) so a hotkey can save them.");
    y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
        Rect r = Row(u, x, ry, w, L"Instant replay", L"Keep a rolling buffer while you play.", 60);
        if (!dry) { bool v = d.replay; if (u.Toggle(Ui::Id(L"r-replay"), r, &v)) { d.replay = v; Commit(c); } }
        Divider(u, x, ry, w);
        for (int k = 0; k < 2; k++) {
            int& val = k == 0 ? d.seconds : d.long_seconds;
            r = Row(u, x, ry, w, k == 0 ? L"Short replay" : L"Long replay",
                    (k == 0 ? L"Saved with " + a.s.Hotkey(L"save") : L"Saved with " + a.s.Hotkey(L"save_long")) + L". The buffer holds the longer of the two.", 300);
            if (!dry) {   // 15 s to 3 min in 5 s steps; applied when the slider is let go (it restarts the buffer)
                float v = (float)std::clamp(val, 15, 180);
                if (u.Slider(Ui::Id(k == 0 ? L"r-len" : L"r-llen"), {r.x, r.y, r.w - 90, r.h}, &v, 15, 180, 5)) { val = (int)v; Commit(c); }
                wchar_t t[32];
                if (val < 60) swprintf(t, 32, L"%d s", val); else if (val % 60) swprintf(t, 32, L"%d min %d s", val / 60, val % 60); else swprintf(t, 32, L"%d min", val / 60);
                u.Text({r.R() - 84, r.y, 84, r.h}, t, kSmallBold, u.th.text, kRight);
            }
            Divider(u, x, ry, w);
        }
        int longest = std::max(d.seconds, d.long_seconds);
        double mb = (d.video_kbps + (d.system_audio + d.mic) * d.audio_kbps) / 8.0 * longest / 1000.0;
        wchar_t est[160]; swprintf(est, 160, L"About %.0f MB of RAM for %d s at %ls. Nothing is written to disk until you save.", mb, longest, Kbps(d.video_kbps).c_str());
        Row(u, x, ry, w, L"Memory used by the buffer", est, 10);
    });

    y = Section(u, x, y, w, L"What to record");
    auto displays = ListDisplays();
    y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
        // Game or Desktop is picked with the switch at the top right of the window.
        Rect r = Row(u, x, ry, w, L"Display (Desktop mode)", L"Which screen Desktop mode records. Opted-in games are recorded straight from the game instead (Games page).", 300);
        int sel = std::clamp(d.monitor - 1, 0, std::max(0, (int)displays.size() - 1));
        if (!dry && u.Dropdown(Ui::Id(L"r-mon"), r, displays, &sel)) { d.monitor = sel + 1; Commit(c); }
        Divider(u, x, ry, w);
        r = Row(u, x, ry, w, L"Program (Game mode)", L"Game mode records only the detected game's window (even when covered). Enter an exe name to always record that program instead.", 300);
        if (!dry) { std::wstring t = d.window; if (u.TextInput(Ui::Id(L"r-win"), r, &t, L"Detected game", true)) { d.window = t; Commit(c); } }
        Divider(u, x, ry, w);
        r = Row(u, x, ry, w, L"Record games automatically", L"Start a recording to a file whenever tone deaf detects a game, and stop when it closes.", 60);
        if (!dry) { bool v = d.auto_record; if (u.Toggle(Ui::Id(L"r-auto"), r, &v)) { d.auto_record = v; Commit(c); } }
    });

    y = Section(u, x, y, w, L"Video quality", L"Hardware encoding on your graphics card: " + (a.video.encoder_name.empty() ? std::wstring(L"starts with the recorder") : a.video.encoder_name) + L".");
    y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
        int pi = 4;
        for (int i = 0; i < 5; i++) if (d.preset == kPresets[i].key) pi = i;
        Rect r = Row(u, x, ry, w, L"Quality preset", kPresets[pi].help, 300);
        std::vector<std::wstring> names; for (auto& p : kPresets) names.push_back(p.name);
        if (!dry && u.Dropdown(Ui::Id(L"r-preset"), r, names, &pi)) {
            d.preset = kPresets[pi].key;
            if (kPresets[pi].h >= 0) {
                d.height = kPresets[pi].h; d.width = d.height ? d.height * 16 / 9 : 0; d.fps = kPresets[pi].fps;
                int w2 = d.width ? d.width : 2560, h2 = d.height ? d.height : 1440;
                d.video_kbps = std::clamp((int)(AutoKbps(w2, h2, d.fps, d.codec) * kPresets[pi].kbps_scale / 500) * 500, 2000, 150000);
            }
            Commit(c);
        }
        Divider(u, x, ry, w);
        std::vector<std::wstring> res = {L"Native (display size)", L"720p (1280 x 720)", L"1080p (1920 x 1080)", L"1440p (2560 x 1440)", L"4K (3840 x 2160)", L"Custom"};
        int heights[] = {0, 720, 1080, 1440, 2160};
        int ri = 5;
        for (int i = 0; i < 5; i++) if (d.height == heights[i] && (heights[i] == 0 ? d.width == 0 : d.width == heights[i] * 16 / 9)) ri = i;
        r = Row(u, x, ry, w, L"Resolution", L"Clips are scaled on the graphics card; other shapes are letterboxed.", 300);
        if (!dry) {
            int sel = ri;
            if (u.Dropdown(Ui::Id(L"r-res"), {r.x, r.y, sel == 5 ? 140.f : r.w, r.h}, res, &sel)) {
                if (sel < 5) { d.height = heights[sel]; d.width = d.height ? d.height * 16 / 9 : 0; } else { d.width = 1600; d.height = 900; }
                d.preset = L"custom"; Commit(c);
            }
            if (sel == 5) {
                std::wstring tw = std::to_wstring(d.width), th = std::to_wstring(d.height);
                if (u.TextInput(Ui::Id(L"r-rw"), {r.x + 150, r.y, 70, r.h}, &tw, L"width", true)) { d.width = std::clamp(_wtoi(tw.c_str()), 320, 7680) & ~1; d.preset = L"custom"; Commit(c); }
                u.Text({r.x + 222, r.y, 14, r.h}, L"x", kBody, u.th.sub, kCenter);
                if (u.TextInput(Ui::Id(L"r-rh"), {r.x + 238, r.y, 62, r.h}, &th, L"height", true)) { d.height = std::clamp(_wtoi(th.c_str()), 240, 4320) & ~1; d.preset = L"custom"; Commit(c); }
            }
        }
        Divider(u, x, ry, w);
        int fpss[] = {30, 60, 90, 120, 144, 165, 240};
        int fi = 1; for (int i = 0; i < 7; i++) if (d.fps == fpss[i]) fi = i;
        r = Row(u, x, ry, w, L"Frame rate", L"Higher frame rates need more bitrate for the same quality. 240 fps needs a GPU encoder that supports it.", 300);
        if (!dry && u.Dropdown(Ui::Id(L"r-fps"), r, {L"30 fps", L"60 fps", L"90 fps", L"120 fps", L"144 fps", L"165 fps", L"240 fps"}, &fi)) { d.fps = fpss[fi]; d.preset = L"custom"; Commit(c); }
        Divider(u, x, ry, w);
        int ww = d.width ? d.width : 2560, hh = d.height ? d.height : 1440;
        int auto_k = AutoKbps(ww, hh, d.fps, d.codec);
        wchar_t bh[200]; swprintf(bh, 200, L"%ls. About %.0f MB per minute of video. Suggested for this size: %ls.", Kbps(d.video_kbps).c_str(), d.video_kbps * 60 / 8000.0, Kbps(auto_k).c_str());
        r = Row(u, x, ry, w, L"Bitrate", bh, 300);
        if (!dry) {
            float v = (float)d.video_kbps;
            if (u.Slider(Ui::Id(L"r-kbps"), {r.x, r.y, r.w - 70, r.h}, &v, 2000, 100000, 500)) { d.video_kbps = (int)v; d.preset = L"custom"; Commit(c); }
            if (u.Button(Ui::Id(L"r-kauto"), {r.R() - 62, r.y, 62, r.h}, L"Auto")) { d.video_kbps = auto_k; d.preset = L"custom"; Commit(c); }
        }
        Divider(u, x, ry, w);
        r = Row(u, x, ry, w, L"Codec", L"H.264 plays everywhere. HEVC is the same quality at ~60% of the size. AV1 is smaller still but needs a recent GPU (NVIDIA RTX 40, AMD RX 7000, Intel Arc) and newer players.", 300);
        int ci = d.codec == L"hevc" ? 1 : d.codec == L"av1" ? 2 : 0;
        if (!dry && u.Dropdown(Ui::Id(L"r-codec"), r, {L"H.264", L"HEVC", L"AV1"}, &ci)) { d.codec = ci == 1 ? L"hevc" : ci == 2 ? L"av1" : L"h264"; Commit(c); }
        Divider(u, x, ry, w);
        r = Row(u, x, ry, w, L"Encoder", L"Automatic uses the graphics card that drives the recorded display (NVIDIA NVENC, AMD AMF or Intel Quick Sync) and falls back to the CPU if it has none.", 300);
        int ei = d.encoder == L"software" ? 1 : 0;
        if (!dry && u.Dropdown(Ui::Id(L"r-enc"), r, {L"Automatic (GPU)", L"CPU (software)"}, &ei)) { d.encoder = ei ? L"software" : L"auto"; Commit(c); }
        Divider(u, x, ry, w);
        r = Row(u, x, ry, w, L"Rate control", L"Constant keeps the bitrate steady (predictable memory use). Variable lets fast scenes use up to 1.5x for better quality.", 300);
        int rc = d.rate == L"vbr" ? 1 : 0;
        if (!dry && u.Dropdown(Ui::Id(L"r-rc"), r, {L"Constant (CBR)", L"Variable (VBR)"}, &rc)) { d.rate = rc ? L"vbr" : L"cbr"; Commit(c); }
        Divider(u, x, ry, w);
        r = Row(u, x, ry, w, L"Keyframe interval", L"A saved clip starts on a keyframe, so it can begin up to this much earlier than asked. 1 second is best for clipping.", 300);
        int ki = std::clamp(d.keyframe_sec, 1, 5) - 1;
        if (!dry && u.Dropdown(Ui::Id(L"r-key"), r, {L"1 second", L"2 seconds", L"3 seconds", L"4 seconds", L"5 seconds"}, &ki)) { d.keyframe_sec = ki + 1; Commit(c); }
        Divider(u, x, ry, w);
        Row(u, x, ry, w, L"Color format", L"NV12 (4:2:0, BT.709): what every player, phone and website expects. HDR displays are recorded tone-mapped to SDR so clips look right everywhere.", 10);
        Divider(u, x, ry, w);
        Row(u, x, ry, w, L"Frame rate mode", L"Constant frame rate: exact audio sync and smooth editing. (Variable frame rate saves a little space but confuses editors.)", 10);
    });

    y = Section(u, x, y, w, L"Recording to a file", L"Start/stop with " + a.s.Hotkey(L"rec_start") + L" / " + a.s.Hotkey(L"rec_stop") + L". Uses the same encoder as instant replay: no extra load.");
    y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
        Rect r = Row(u, x, ry, w, a.rec.Active() ? L"Recording: " + FormatDuration(a.rec.Seconds()) + L" (" + FormatBytes(a.rec.Bytes()) + L")" : L"Not recording",
                     L"Recordings are crash-safe: if Windows or tone deaf stops suddenly, the file is recovered on the next start.", 300);
        if (!dry) {
            if (!a.rec.Active()) { if (u.Button(Ui::Id(L"r-start"), r, L"Start recording", icon::Record, true)) a.StartRecording(); }
            else {
                if (u.Button(Ui::Id(L"r-stop"), {r.x, r.y, 140, r.h}, L"Stop", icon::Stop, true)) a.StopRecording();
                if (u.Button(Ui::Id(L"r-pause"), {r.x + 150, r.y, 150, r.h}, a.rec.Paused() ? L"Resume" : L"Pause", a.rec.Paused() ? icon::Play : icon::Pause))
                    a.rec.Paused() ? a.ResumeRecording() : a.PauseRecording();
            }
        }
        Divider(u, x, ry, w);
        r = Row(u, x, ry, w, L"Clips folder", d.out_dir, 300);
        if (!dry && u.Button(Ui::Id(L"r-dir"), r, L"Change folder", icon::Folder)) {
            std::wstring p = PickFolder(nullptr, L"Where should tone deaf save clips?", d.out_dir);
            if (!p.empty()) { d.out_dir = p; Commit(c); Library::Get().SetRoots(d.out_dir, d.shot_dir); }
        }
    });
    EndScroll(u, Ui::Id(L"rec-scroll"), y + 60);
}

// =============================================================== Audio

void Audio(Ctx& c) {
    Ui& u = c.u; App& a = c.a; Settings& d = c.d;
    static std::vector<std::pair<std::wstring, std::wstring>> outs, mics;
    static int64_t listed = 0;
    if (NowMs() - listed > 10000) { outs = ListAudioDevices(false); mics = ListAudioDevices(true); listed = NowMs(); }
    if (a.engine_on) u.RequestFrame(60);  // live meters
    BeginScroll(u, Ui::Id(L"aud-scroll"), c.r);
    float x = c.r.x + 32, w = std::min(c.r.w - 64, 980.f), y = c.r.y + 28;
    Header(u, {x, y, w, 64}, L"Audio", L"Each source is recorded as its own track, so the editor can change them separately.");
    y += 80;

    auto device_row = [&](float& ry, bool dry, bool capture, std::wstring& dev, const wchar_t* id) {
        auto& list = capture ? mics : outs;
        std::vector<std::wstring> names = {L"Windows default"};
        int sel = 0;
        for (size_t i = 0; i < list.size(); i++) { names.push_back(list[i].second); if (list[i].first == dev) sel = (int)i + 1; }
        Rect r = Row(u, x, ry, w, capture ? L"Microphone" : L"Output device", capture ? L"Which microphone to record." : L"Record what plays on this device (speakers or headset).", 320);
        if (!dry && u.Dropdown(Ui::Id(id), r, names, &sel)) { dev = sel == 0 ? L"" : list[sel - 1].first; Commit(c); }
    };
    auto volume_row = [&](float& ry, bool dry, const wchar_t* label, int& vol, AudioSource* src, const wchar_t* id) {
        Rect r = Row(u, x, ry, w, label, L"", 420);
        if (dry) return;
        float v = (float)vol;
        if (u.Slider(Ui::Id(id), {r.x, r.y, 200, r.h}, &v, 0, 200, 1)) { vol = (int)v; Commit(c); }
        u.Text({r.x + 208, r.y, 50, r.h}, std::to_wstring(vol) + L"%", kSmallBold, u.th.text, kRight);
        if (src) u.Meter({r.x + 270, r.y + 14, 150, 8}, a.engine_on ? src->level.load() : 0, a.engine_on ? src->peak.load() : 0);
    };

    y = Section(u, x, y, w, L"System audio", L"Track 1: everything you hear (game, voice chat, music).");
    y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
        Rect r = Row(u, x, ry, w, L"Record system audio", L"", 60);
        if (!dry) { bool v = d.system_audio; if (u.Toggle(Ui::Id(L"a-sys"), r, &v)) { d.system_audio = v; Commit(c); } }
        Divider(u, x, ry, w);
        device_row(ry, dry, false, d.out_device, L"a-out");
        Divider(u, x, ry, w);
        volume_row(ry, dry, L"Volume", d.system_vol, &a.sys, L"a-sysv");
    });

    y = Section(u, x, y, w, L"Microphone", L"Track 2. Mute: " + a.s.Hotkey(L"mic_toggle") + (a.s.Hotkey(L"ptt").empty() ? L"" : L"   Push-to-talk: " + a.s.Hotkey(L"ptt")));
    y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
        Rect r = Row(u, x, ry, w, L"Record microphone", a.mic_muted ? L"Currently muted (" + a.s.Hotkey(L"mic_toggle") + L" to unmute)." : L"", 60);
        if (!dry) { bool v = d.mic; if (u.Toggle(Ui::Id(L"a-mic"), r, &v)) { d.mic = v; Commit(c); } }
        Divider(u, x, ry, w);
        device_row(ry, dry, true, d.mic_device, L"a-micdev");
        Divider(u, x, ry, w);
        volume_row(ry, dry, L"Volume", d.mic_vol, &a.mic, L"a-micv");
        Divider(u, x, ry, w);
        r = Row(u, x, ry, w, L"Include in instant replay clips", L"Off: replay clips get game audio only (file recordings still include the mic).", 60);
        if (!dry) { bool v = d.mic_in_replay; if (u.Toggle(Ui::Id(L"a-micrep"), r, &v)) { d.mic_in_replay = v; Commit(c); } }
        Divider(u, x, ry, w);
        r = Row(u, x, ry, w, L"Push-to-talk", L"The mic is silent unless you hold the push-to-talk key (set it in Settings > Hotkeys).", 60);
        if (!dry) { bool v = d.ptt; if (u.Toggle(Ui::Id(L"a-ptt"), r, &v)) { d.ptt = v; Commit(c); } }
        Divider(u, x, ry, w);
        r = Row(u, x, ry, w, L"Noise gate", L"Silences the mic below a level (keyboard clicks, fans). Watch the meter while quiet and set the line just above it.", 320);
        if (!dry) {
            bool v = d.noise_gate; if (u.Toggle(Ui::Id(L"a-gate"), {r.x, r.y, 50, r.h}, &v)) { d.noise_gate = v; Commit(c); }
            float g = (float)d.gate_db;
            if (u.Slider(Ui::Id(L"a-gatedb"), {r.x + 60, r.y, 190, r.h}, &g, -80, -10, 1)) { d.gate_db = (int)g; Commit(c); }
            u.Text({r.x + 256, r.y, 64, r.h}, std::to_wstring(d.gate_db) + L" dB", kSmallBold, u.th.text, kRight);
        }
        Divider(u, x, ry, w);
        r = Row(u, x, ry, w, L"Noise suppression", L"Windows' voice processing removes steady background noise from the mic.", 60);
        if (!dry) { bool v = d.noise_suppress; if (u.Toggle(Ui::Id(L"a-ns"), r, &v)) { d.noise_suppress = v; Commit(c); } }
        Divider(u, x, ry, w);
        r = Row(u, x, ry, w, L"Echo cancellation", L"Removes game/voice-chat sound that your mic picks up from speakers.", 60);
        if (!dry) { bool v = d.echo_cancel; if (u.Toggle(Ui::Id(L"a-aec"), r, &v)) { d.echo_cancel = v; Commit(c); } }
        if ((a.s.noise_suppress || a.s.echo_cancel) && a.engine_on && a.s.mic) {
            std::wstring st = a.mic.Status();
            if (!st.empty()) { Row(u, x, ry, w, L"Voice processing on this PC", st + L". The noise gate above always works.", 10); }
        }
        Divider(u, x, ry, w);
        r = Row(u, x, ry, w, L"Listen to microphone", L"Hear your mic (after gate/volume) on your output device, to check how you sound.", 60);
        if (!dry) { bool v = d.monitor_mic; if (u.Toggle(Ui::Id(L"a-mon"), r, &v)) { d.monitor_mic = v; Commit(c); } }
    });

    y = Section(u, x, y, w, L"Extra tracks", L"Separate tracks for the game and for Discord (Windows 10 2004 or newer).");
    y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
        Rect r = Row(u, x, ry, w, L"Game audio track", L"Only the detected game's sound, as its own track.", 60);
        if (!dry) { bool v = d.game_track; if (u.Toggle(Ui::Id(L"a-game"), r, &v)) { d.game_track = v; Commit(c); } }
        Divider(u, x, ry, w);
        volume_row(ry, dry, L"Game volume", d.game_vol, a.game_audio.get(), L"a-gamev");
        if (a.game_audio) Row(u, x, ry, w, L"Game track", a.game_audio->Status() + (a.current_game.empty() ? L"" : L" (" + a.current_game + L")"), 10);
        Divider(u, x, ry, w);
        r = Row(u, x, ry, w, L"Discord audio track", L"Only Discord (your friends' voices), as its own track.", 60);
        if (!dry) { bool v = d.discord_track; if (u.Toggle(Ui::Id(L"a-disc"), r, &v)) { d.discord_track = v; Commit(c); } }
        Divider(u, x, ry, w);
        volume_row(ry, dry, L"Discord volume", d.discord_vol, a.discord_audio.get(), L"a-discv");
        if (a.discord_audio) Row(u, x, ry, w, L"Discord track", a.discord_audio->Status(), 10);
    });

    y = Section(u, x, y, w, L"Clip sound", L"Plays when a clip or screenshot is saved. It's never recorded into your clips.");
    y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
        Rect r = Row(u, x, ry, w, L"Play a sound", L"", 60);
        if (!dry) { bool v = d.clip_sound; if (u.Toggle(Ui::Id(L"a-csnd"), r, &v)) { d.clip_sound = v; Commit(c); } }
        Divider(u, x, ry, w);
        r = Row(u, x, ry, w, L"Volume", L"", 320);
        if (!dry) {
            float v = (float)d.clip_sound_vol;
            if (u.Slider(Ui::Id(L"a-csvol"), {r.x, r.y, 200, r.h}, &v, 0, 100, 5)) { d.clip_sound_vol = (int)v; Commit(c); }
            u.Text({r.x + 206, r.y, 40, r.h}, std::to_wstring(d.clip_sound_vol) + L"%", kSmallBold, u.th.text, kRight);
            if (u.Button(Ui::Id(L"a-cstest"), {r.R() - 66, r.y, 66, r.h}, L"Test")) { Settings t = d; t.clip_sound = true; PlayClipSound(t); }
        }
        Divider(u, x, ry, w);
        std::wstring name = d.clip_sound_file.empty() ? L"tone deaf's sound" : d.clip_sound_file.substr(d.clip_sound_file.find_last_of(L'\\') + 1);
        r = Row(u, x, ry, w, L"Sound", name + L". Your own: an MP3 (or WAV/M4A) up to 5 seconds.", 320);
        if (!dry) {
            if (u.Button(Ui::Id(L"a-cspick"), {r.x, r.y, 170, r.h}, L"Choose MP3...", icon::Music)) {
                auto f = PickFiles(nullptr, false, L"Sounds", L"*.mp3;*.wav;*.m4a");
                double secs = 0;
                if (f.empty()) {}
                else if (!CheckSoundFile(f[0], &secs)) u.Toast(L"Windows couldn't read that file", true);
                else if (secs > 5.05) { wchar_t b[96]; swprintf(b, 96, L"That sound is %.1f s long. Pick one up to 5 seconds.", secs); u.Toast(b, true); }
                else {   // keep a copy next to TAO.exe, so moving or deleting the original doesn't break it
                    std::wstring ext = f[0].substr(f[0].find_last_of(L'.')), dst = ExeDir() + L"\\clip-sound" + ext;
                    if (_wcsicmp(f[0].c_str(), dst.c_str()) == 0 || CopyFileW(f[0].c_str(), dst.c_str(), FALSE)) {
                        d.clip_sound_file = dst; d.clip_sound = true; Commit(c); PlayClipSound(d);
                    } else u.Toast(L"Couldn't copy that file", true);
                }
            }
            if (!d.clip_sound_file.empty() && u.Button(Ui::Id(L"a-csdef"), {r.x + 180, r.y, 140, r.h}, L"Use tone deaf's")) { d.clip_sound_file.clear(); Commit(c); PlayClipSound(d); }
        }
    });

    y = Section(u, x, y, w, L"Quality and sync");
    y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
        Rect r = Row(u, x, ry, w, L"Audio bitrate", L"AAC. 160 kbps is transparent for game audio.", 300);
        int bi = d.audio_kbps >= 192 ? 3 : d.audio_kbps >= 160 ? 2 : d.audio_kbps >= 128 ? 1 : 0;
        static const int kAk[] = {96, 128, 160, 192};
        if (!dry && u.Dropdown(Ui::Id(L"a-kbps"), r, {L"96 kbps", L"128 kbps", L"160 kbps", L"192 kbps"}, &bi)) { d.audio_kbps = kAk[bi]; Commit(c); }
        Divider(u, x, ry, w);
        r = Row(u, x, ry, w, L"Sample rate", L"48 kHz matches video standards; 44.1 kHz matches music files.", 300);
        int si = d.sample_rate == 44100 ? 0 : 1;
        if (!dry && u.Dropdown(Ui::Id(L"a-rate"), r, {L"44.1 kHz", L"48 kHz"}, &si)) { d.sample_rate = si ? 48000 : 44100; Commit(c); }
        Divider(u, x, ry, w);
        r = Row(u, x, ry, w, L"Audio sync", L"If voices are early or late compared to the picture, shift audio here (+ = later).", 320);
        if (!dry) {
            float v = (float)d.sync_ms;
            if (u.Slider(Ui::Id(L"a-sync"), {r.x, r.y, 230, r.h}, &v, -500, 500, 10)) { d.sync_ms = (int)v; Commit(c); }
            u.Text({r.x + 236, r.y, 84, r.h}, std::to_wstring(d.sync_ms) + L" ms", kSmallBold, u.th.text, kRight);
        }
    });
    EndScroll(u, Ui::Id(L"aud-scroll"), y + 60);
}

// =============================================================== Settings

// Tabs group the settings sections (section numbers stay what SettingsTab callers use): General also holds
// Privacy, Backup and About.
static const struct { const wchar_t* name; int secs[4]; } kTabs[] = {
    {L"Recording", {0, -1, -1, -1}}, {L"Audio", {1, -1, -1, -1}}, {L"Hotkeys", {3, -1, -1, -1}}, {L"Clips & storage", {4, -1, -1, -1}},
    {L"Overlay", {5, -1, -1, -1}}, {L"Appearance", {7, -1, -1, -1}}, {L"Discord", {9, -1, -1, -1}}, {L"General", {2, 6, 8, 10}}};
constexpr int kTabCount = sizeof kTabs / sizeof *kTabs;
static int g_tab = 0;
static bool Show(int sec) { for (int s : kTabs[g_tab].secs) if (s == sec) return true; return false; }
void SettingsTab(int sec) { for (int t = 0; t < kTabCount; t++) for (int s : kTabs[t].secs) if (s == sec) g_tab = t; }
static bool g_owner_preview = false;
void SettingsOwnerPreview(bool on) { g_owner_preview = on; }

// One tab per group: only the open tab's settings are on screen.
void SettingsPage(Ctx& pc) {
    Ui& u = pc.u; App& a = pc.a; Settings& d = pc.d;
    const float list_w = 212;
    TitleText(u, {pc.r.x + 24, pc.r.y + 20, list_w - 24, 46}, L"Settings", kTitle, u.th.text, Ui::Id(L"settings-title"));
    float bar = -1;
    for (int i = 0; i < kTabCount; i++) {   // numbered tabs; an accent bar slides to the open one
        Rect r{pc.r.x + 14, pc.r.y + 84 + i * 40.f, list_w - 18, 36};
        bool on = g_tab == i, hv = u.Hover(r);
        if (hv) u.hand = true;
        float t = u.Anim(Ui::Id(kTabs[i].name, 91), on ? 1.f : hv ? 0.6f : 0.f);
        if (!on && t > 0) u.Fill(r, Alpha(u.th.hover, t), 8);
        if (on) bar = r.y;
        Color tc = on ? u.th.text : Mix(u.th.sub, u.th.text, t * 0.6f);
        wchar_t idx[8]; swprintf(idx, 8, L"%02d", i + 1);
        u.Text({r.x + 12, r.y, 24, r.h}, idx, kLabel, on ? u.th.accent : u.th.faint);
        u.Text({r.x + 42 + (on ? 0 : 2 * t), r.y, r.w - 46, r.h}, kTabs[i].name, on ? kBodyBold : kBody, tc);
        if (hv && u.pressed && !on) { g_tab = i; u.focus = 0; }
    }
    if (bar >= 0) { float by = u.Anim(Ui::Id(L"set-bar"), bar, 18); u.Fill({pc.r.x + 14, by + 9, 2.5f, 18}, u.th.accent, 1); }
    u.Line(pc.r.x + list_w + 8, pc.r.y + 24, pc.r.x + list_w + 8, pc.r.B() - 24, Alpha(u.th.line, 0.6f));
    Ctx c{u, a, {pc.r.x + list_w + 10, pc.r.y, pc.r.w - list_w - 10, pc.r.h}, d};
    if (!Show(5) && !Show(7)) ColorPickerClose(u);
    if (Show(0)) { Recording(c); return; }
    if (Show(1)) { Audio(c); return; }
    uint64_t sid = Ui::Id(L"set-scroll", g_tab);
    BeginScroll(u, sid, c.r);
    float x = c.r.x + 32, w = std::min(c.r.w - 64, 980.f), y = c.r.y + 28;
    int tops = 0;   // the first section of a tab gets the page header, the next ones a section title
    auto Top = [&](const std::wstring& title, const std::wstring& sub) {
        if (tops++ == 0) { Header(u, {x, y, w, 64}, title, sub); return y + 80; }
        float ny = y + 30;
        u.Text({x, ny, w, 30}, title, kHeading, u.th.text);
        if (!sub.empty()) u.Text({x, ny + 30, w, 20}, sub, kSmall, u.th.sub);
        return ny + (sub.empty() ? 42 : 60);
    };

    if (Show(2)) {
        y = Top(L"General", L"Startup, the tray and notifications.");
        y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
            struct T { const wchar_t* label; const wchar_t* help; bool* v; } ts[] = {
                {L"Launch on Windows startup", L"tone deaf starts in the tray when you sign in.", &d.start_with_windows},
                {L"Start minimized to the tray", L"Don't open this window when tone deaf starts.", &d.start_minimized},
                {L"Closing the window keeps tone deaf running", L"tone deaf stays in the tray and keeps recording. Off: closing the window exits tao.", &d.close_to_tray},
                {L"Notifications", L"Show a notification when a clip, recording or screenshot is saved.", &d.notify}};
            for (auto& t : ts) {
                Rect r = Row(u, x, ry, w, t.label, t.help, 60);
                if (!dry) { bool v = *t.v; if (u.Toggle(Ui::Id(t.label), r, &v)) { *t.v = v; Commit(c); } }
                Divider(u, x, ry, w);
            }
        });
    }

    if (Show(3)) {
        y = Top(L"Hotkeys", L"Click a key to change it, then press the new combination (Esc cancels, Backspace turns it off). Mouse buttons 4/5 work too.");
        y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
            for (auto& act : Actions()) {
                std::wstring key = act.key, cur;
                for (auto& h : d.hotkeys) if (h.first == key) cur = h.second;
                std::wstring st = a.hotkeys.status.count(key) ? a.hotkeys.status[key] : L"";
                Rect r = Row(u, x, ry, w, act.name, st == L"off" || st.empty() ? L"" : st, 330, 52);
                if (!dry) {
                    bool cap = KeyCaptureActive(key);
                    std::wstring label = cap ? L"Press keys..." : cur.empty() ? L"Not set" : cur;
                    if (u.Button(Ui::Id(key.c_str(), 31), {r.x, r.y, 220, r.h}, label, icon::Keyboard, cap)) BeginKeyCapture(key);
                    if (!st.empty() && st != L"off") u.Icon({r.x - 30, r.y, 26, r.h}, icon::Warning, u.th.warn, kIconSmall);
                    std::wstring combo;
                    if (TakeCapturedKey(key, &combo)) {
                        for (auto& h : d.hotkeys) if (h.first == key) h.second = combo;
                        Commit(c);
                        a.HotkeysResume();
                    }
                    if (u.Button(Ui::Id(key.c_str(), 32), {r.x + 230, r.y, 100, r.h}, L"Default")) {
                        for (auto& h : d.hotkeys) if (h.first == key) h.second = act.def;
                        Commit(c);
                    }
                }
                Divider(u, x, ry, w);
            }
        });
    }

    if (Show(4)) {
        y = Top(L"Clips & storage", L"Where clips and screenshots go, and auto-delete.");
        y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
            Rect r = Row(u, x, ry, w, L"Clips folder", d.out_dir, 200);
            if (!dry && u.Button(Ui::Id(L"s-clipdir"), r, L"Change", icon::Folder)) {
                std::wstring p = PickFolder(nullptr, L"Clips folder", d.out_dir);
                if (!p.empty()) { d.out_dir = p; Commit(c); Library::Get().SetRoots(d.out_dir, d.shot_dir); }
            }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Screenshots folder", d.shot_dir, 200);
            if (!dry && u.Button(Ui::Id(L"s-shotdir"), r, L"Change", icon::Folder)) {
                std::wstring p = PickFolder(nullptr, L"Screenshots folder", d.shot_dir);
                if (!p.empty()) { d.shot_dir = p; Commit(c); Library::Get().SetRoots(d.out_dir, d.shot_dir); }
            }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Screenshot format", L"PNG is lossless (bigger). JPEG is smaller and fine for sharing.", 200);
            int fi = d.shot_format == L"jpg" ? 1 : 0;
            if (!dry && u.Dropdown(Ui::Id(L"s-shotfmt"), r, {L"PNG", L"JPEG"}, &fi)) { d.shot_format = fi ? L"jpg" : L"png"; Commit(c); }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Copy screenshots to the clipboard", L"Paste straight into Discord or a chat after pressing " + a.s.Hotkey(L"screenshot") + L".", 60);
            if (!dry) { bool v = d.shot_clipboard; if (u.Toggle(Ui::Id(L"s-shotclip"), r, &v)) { d.shot_clipboard = v; Commit(c); } }
        });
        // A change that puts more clips up for deletion asks first, says how many, and then does it.
        auto Set = [&](std::function<void(Settings&)> set) {
            Settings n = d; set(n);
            auto due = Library::Get().Due(n), was = Library::Get().Due(d);
            bool more = std::any_of(due.begin(), due.end(), [&](auto& x) { return std::none_of(was.begin(), was.end(), [&](auto& y) { return y.path == x.path; }); });
            if (!more) { set(d); Commit(c); return; }
            uint64_t b = 0; for (auto& cl : due) b += cl.size;
            std::wstring what = due.size() == 1 ? L"1 clip" : std::to_wstring(due.size()) + L" clips";
            u.ShowModal({L"Delete " + what + L" now?", L"With this change your auto-delete rules match " + what + L" (" + FormatBytes(b) + L"). They are deleted permanently, not moved to the Recycle Bin.", L"Delete", L"Cancel", true,
                         [&u, &a, &d, set] { set(d); Settings s = a.s; set(s); a.Apply(s); u.Toast(std::to_wstring(Library::Get().Cleanup(s)) + L" file(s) deleted"); }});
        };
        auto Choice = [&](const wchar_t* id, Rect r, int Settings::*rule, std::vector<std::pair<int, std::wstring>> opts, const wchar_t* unit) {
            int sel = -1;
            for (size_t i = 0; i < opts.size(); i++) if (opts[i].first == d.*rule) sel = (int)i;
            if (sel < 0) { sel = (int)opts.size(); opts.push_back({d.*rule, std::to_wstring(d.*rule) + unit}); }   // typed into the settings file
            std::vector<std::wstring> names; for (auto& o : opts) names.push_back(o.second);
            if (u.Dropdown(Ui::Id(id), r, names, &sel)) { int v = opts[sel].first; Set([rule, v](Settings& s) { s.*rule = v; }); }
        };
        y = Section(u, x, y, w, L"Auto-delete");
        y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
            Rect r = Row(u, x, ry, w, L"Auto-delete clips", L"Clears out clips and screenshots by the rules you pick, each time a clip is saved. They are deleted permanently. Imported files and clips in auto-delete safe folders are never touched.", 60);
            if (!dry) { bool v = d.cleanup; if (u.Toggle(Ui::Id(L"s-cleanup"), r, &v)) Set([v](Settings& s) { s.cleanup = v; }); }
            if (!d.cleanup) return;
            Divider(u, x, ry, w);
            uint64_t used = Library::Get().TotalBytes(true), cap = (uint64_t)d.cleanup_gb << 30;
            r = Row(u, x, ry, w, L"Storage cap", FormatBytes(used) + (cap ? L" of " + std::to_wstring(d.cleanup_gb) + L" GB used. " : L" used. ") +
                    (cap && used > cap ? L"What's left is protected or from the last day." : L"Over the cap, the oldest clips are deleted first."), 200);
            if (!dry) Choice(L"s-gb", r, &Settings::cleanup_gb, {{0, L"No limit"}, {10, L"10 GB"}, {25, L"25 GB"}, {50, L"50 GB"}, {75, L"75 GB"}, {100, L"100 GB"}, {150, L"150 GB"}, {175, L"175 GB"}, {200, L"200 GB"}, {250, L"250 GB"}, {500, L"500 GB"}, {1000, L"1000 GB"}}, L" GB");
            const std::vector<std::pair<int, std::wstring>> ages = {{0, L"Never"}, {7, L"1 week"}, {14, L"2 weeks"}, {30, L"1 month"}, {60, L"2 months"}, {90, L"3 months"}, {180, L"6 months"}, {365, L"1 year"}};
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Delete clips not opened for", L"Since you last played or edited it here. A clip you never opened counts from when it was added.", 200);
            if (!dry) Choice(L"s-unopened", r, &Settings::cleanup_unopened, ages, L" days");
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Delete clips older than", L"Since it was recorded, opened or not.", 200);
            if (!dry) Choice(L"s-days", r, &Settings::cleanup_days, ages, L" days");
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Never auto-delete favorites", L"Starred clips are kept by every rule.", 60);
            if (!dry) { bool v = d.cleanup_keep_fav; if (u.Toggle(Ui::Id(L"s-keepfav"), r, &v)) Set([v](Settings& s) { s.cleanup_keep_fav = v; }); }
        });
    }

    if (Show(5)) {
        y = Top(L"Overlay", L"Your keys and mouse drawn into clips, and a status bar over your game.");
        y = Section(u, x, y, w, L"Keyboard & mouse in clips", L"Drawn into your clips and recordings only, never on your screen.");
        y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
            InputStyle& in = d.input;
            Rect r = Row(u, x, ry, w, L"Keyboard", L"The left side: Esc and 1-5, Tab, Caps Lock, Shift, Ctrl, Alt, Space and the letters up to T, G and B.", 60);
            if (!dry) { bool v = in.keys; if (u.Toggle(Ui::Id(L"i-keys"), r, &v)) { in.keys = v; Commit(c); } }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Mouse", L"Left, right, wheel and the two side buttons.", 60);
            if (!dry) { bool v = in.mouse; if (u.Toggle(Ui::Id(L"i-mouse"), r, &v)) { in.mouse = v; Commit(c); } }
            if (!in.On()) return;
            Divider(u, x, ry, w);
            float pw, ph; InputPanelSize(in, 1, &pw, &ph);
            float ps = std::min(1.f, std::min(440.f, w - 80) / pw);   // big sizes shrink to fit here
            r = Row(u, x, ry, w, L"Preview", L"Press the keys or click to try it.", pw * ps + 24, ph * ps + 44);
            if (!dry) {
                u.Gradient(r, Hex(0x35577A), Hex(0x7A5A35), 10);   // stands in for game footage
                DrawInputPanel(u.Dc(), u.Dw(), r.x + 12, r.y + 12, ps, in, InputHeld());
                u.RequestFrame(33);
            }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Position", L"Corner of the video.", 300);
            if (!dry && u.Dropdown(Ui::Id(L"i-pos"), r, {L"Top left", L"Top right", L"Bottom left", L"Bottom right"}, &in.pos)) Commit(c);
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Size", L"", 300);
            if (!dry) { float v = (float)in.scale; if (u.Slider(Ui::Id(L"i-size"), {r.x, r.y, 240, r.h}, &v, 50, 200, 5)) { in.scale = (int)v; Commit(c); }
                        u.Text({r.x + 246, r.y, 54, r.h}, std::to_wstring(in.scale) + L"%", kSmallBold, u.th.text, kRight); }
            struct Cr { const wchar_t* n; const wchar_t* help; std::wstring* v; } crs[] = {
                {L"Keys", L"The mouse too.", &in.key}, {L"Pressed", L"Keys and mouse buttons while held.", &in.press},
                {L"Letters and outlines", L"", &in.text}};
            for (auto& cr : crs) {   // a chip with the colour; click it for the picker
                Divider(u, x, ry, w);
                r = Row(u, x, ry, w, cr.n, cr.help, 200);
                if (dry) continue;
                Rect chip{r.x, r.y, r.w, r.h};
                bool hv = u.Hover(chip);
                if (hv) u.hand = true;
                u.Fill(chip, hv ? u.th.hover : u.th.card2, 10);
                Rect sw{chip.x + 9, chip.y + (chip.h - 22) / 2, 22, 22};
                u.Fill(sw, Hex(wcstoul(cr.v->c_str(), nullptr, 16)), 6);
                u.Stroke(sw, u.th.line, 6, 1);
                u.Text({chip.x + 42, chip.y, chip.w - 50, chip.h}, L"#" + *cr.v, kBody, u.th.text);
                if (hv && u.pressed) ColorPickerOpen(u, cr.v);
            }
        });

        y = Section(u, x, y, w, L"Status bar over your game", L"Never captured in clips. Toggle with " + a.s.Hotkey(L"overlay") + L".");
        y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
            Rect r = Row(u, x, ry, w, L"Popup when a clip is saved", L"The tone deaf logo and the game's name, top centre of the screen for 2 seconds. Never in your clips.", 60);
            if (!dry) { bool v = d.clip_popup; if (u.Toggle(Ui::Id(L"o-pop"), r, &v)) { d.clip_popup = v; Commit(c); } }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Show overlay", L"Works over windowed and borderless games (exclusive fullscreen games hide it).", 60);
            if (!dry) { bool v = d.overlay; if (u.Toggle(Ui::Id(L"o-on"), r, &v)) { d.overlay = v; a.overlay_visible = true; Commit(c); } }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Position", L"Corner of the recorded display.", 300);
            if (!dry && u.Dropdown(Ui::Id(L"o-pos"), r, {L"Top left", L"Top right", L"Bottom left", L"Bottom right"}, &d.overlay_pos)) Commit(c);
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Size", L"", 300);
            if (!dry) { float v = (float)d.overlay_scale; if (u.Slider(Ui::Id(L"o-size"), {r.x, r.y, 240, r.h}, &v, 50, 250, 5)) { d.overlay_scale = (int)v; Commit(c); }
                        u.Text({r.x + 246, r.y, 54, r.h}, std::to_wstring(d.overlay_scale) + L"%", kSmallBold, u.th.text, kRight); }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Opacity", L"", 300);
            if (!dry) { float v = (float)d.overlay_opacity; if (u.Slider(Ui::Id(L"o-op"), {r.x, r.y, 240, r.h}, &v, 20, 100, 5)) { d.overlay_opacity = (int)v; Commit(c); }
                        u.Text({r.x + 246, r.y, 54, r.h}, std::to_wstring(d.overlay_opacity) + L"%", kSmallBold, u.th.text, kRight); }
            Divider(u, x, ry, w);
            r = GridRow(u, x, ry, w, L"Show", L"", 6, 186, 558);
            if (!dry) {
                struct Ck { const wchar_t* n; bool* v; } cks[] = {{L"Recording status", &d.ov_rec}, {L"Recording time", &d.ov_time}, {L"Microphone", &d.ov_mic},
                                                               {L"FPS", &d.ov_fps}, {L"Game name", &d.ov_game}, {L"tone deaf CPU/RAM", &d.ov_perf}};
                for (int i = 0; i < 6; i++) if (u.Checkbox(Ui::Id(cks[i].n, 41), Cell(r, i, 186), cks[i].v, cks[i].n)) Commit(c);
            }
        });

    }

    if (Show(6)) {
        y = Top(L"Privacy", a.s.bot_token.empty() && a.s.post_clips ? L"tone deaf has no account or telemetry and uploads nothing by itself. The only exception is /p in Discord: tone deaf waits for yours through ntfy.sh, and then posts the clip you asked for. You can turn that off in Settings > Discord. Your Discord status goes through the Discord app on this PC."
                              : a.s.bot_token.empty() ? L"tone deaf never uploads anything and has no account or telemetry. Everything stays on this PC. (Your Discord status is set through the Discord app: Settings > Discord.)"
                              : L"tone deaf has no account or telemetry and uploads nothing by itself. The only exception is the clip bot (Settings > Discord): while it's on, it posts the clips you ask for to Discord. Your Discord status goes through the Discord app on this PC.");
        y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
            Rect r = Row(u, x, ry, w, L"Pause when I'm away", L"Stop recording after this long without keyboard/mouse input (not while a game runs).", 200);
            int mins[] = {0, 5, 10, 15, 30, 60};
            int mi = 0; for (int i = 0; i < 6; i++) if (d.inactive_min == mins[i]) mi = i;
            if (!dry && u.Dropdown(Ui::Id(L"p-idle"), r, {L"Never", L"5 minutes", L"10 minutes", L"15 minutes", L"30 minutes", L"1 hour"}, &mi)) { d.inactive_min = mins[mi]; Commit(c); }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Pause while these apps are in front", L"Exe names, comma separated (e.g. a password manager, banking app, private chat). Nothing is recorded while one of them is the active window.", 360);
            if (!dry) { std::wstring t = d.privacy_apps; if (u.TextInput(Ui::Id(L"p-apps"), r, &t, L"KeePass.exe, Signal.exe", true)) { d.privacy_apps = t; Commit(c); } }
            Divider(u, x, ry, w);
            Row(u, x, ry, w, L"Desktop notifications", L"Windows' notifications appear on the display, so screen capture records them. Game capture (Games page) records only the game itself; or turn on Windows' Do not disturb while gaming.", 10);
        });
    }

    if (Show(7)) {
        y = Top(L"Appearance", L"Colour, type, motion and layout. Every change applies at once.");
        y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
            Rect r = Row(u, x, ry, w, L"ASCII theme", L"The startup animation, the colours, the icons and how titles move. Custom: your own accent and background.", 220);
            if (!dry && u.Dropdown(Ui::Id(L"s-theme"), r, {L"Flowers", L"Koi", L"Eye", L"Custom"}, &d.ui_theme)) Commit(c);
            if (d.ui_theme == 3) {   // the ASCII themes set these themselves
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Accent color", L"One colour for buttons, the page bar and highlights. + picks any colour.", 380);
            if (!dry) {
                const wchar_t* cols[] = {L"4C7DFF", L"FF5A1F", L"C6F432", L"FF4D8D", L"7FD7FF", L"E8E2D4", L"8B6CFF", L"6BD49A"};
                for (int i = 0; i < 9; i++) {
                    Rect sw{r.x + i * 40, r.y + 4, 28, 28};
                    bool hv = u.Hover(sw); if (hv) u.hand = true;
                    bool on = i < 8 && d.accent == cols[i];
                    if (i < 8) u.Fill(hv ? sw.Inset(-2) : sw, Hex(wcstoul(cols[i], nullptr, 16)), 7);
                    else { u.Stroke(sw, hv ? u.th.text : u.th.line, 7); u.Icon(sw, icon::Add, u.th.sub, kIconSmall); if (hv) u.Tooltip(L"Any colour"); }
                    if (on) u.Stroke(sw.Inset(-4), u.th.text, 9, 1.5f);
                    if (hv && u.pressed) { if (i < 8) { d.accent = cols[i]; Commit(c); } else ColorPickerOpen(u, &d.accent); }
                }
            }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Tone", L"The base colour of the window.", 220);
            if (!dry && u.Dropdown(Ui::Id(L"s-tone"), r, {L"Ink", L"Graphite", L"Midnight"}, &d.ui_tone)) Commit(c);
            }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Headings", L"The typeface of page titles and big numbers.", 220);
            if (!dry && u.Dropdown(Ui::Id(L"s-font"), r, {L"Condensed", L"Grotesk", L"Mono"}, &d.ui_font)) Commit(c);
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Corners", L"", 220);
            if (!dry && u.Dropdown(Ui::Id(L"s-round"), r, {L"Sharp", L"Soft"}, &d.ui_round)) Commit(c);
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Motion", L"Page transitions, the breathing record light, the moving ASCII. Calm moves less, Off keeps everything still. Nothing moves while a game is in front.", 220);
            if (!dry) { int mo = 2 - d.ui_motion; if (u.Dropdown(Ui::Id(L"s-motion"), r, {L"Full", L"Calm", L"Off"}, &mo)) { d.ui_motion = 2 - mo; Commit(c); } }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"ASCII background", L"A faint field of drifting characters behind the pages.", 60);
            if (!dry) { bool v = d.ui_ascii; if (u.Toggle(Ui::Id(L"s-ascii"), r, &v)) { d.ui_ascii = v; Commit(c); } }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Startup animation", L"The ASCII theme's animation when the window opens (a click skips it).", 60);
            if (!dry) { bool v = d.ui_splash; if (u.Toggle(Ui::Id(L"s-splash"), r, &v)) { d.ui_splash = v; Commit(c); } }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Home banner", d.home_banner.empty() ? L"A picture of your choice at the top of Home, instead of the status cards." : d.home_banner.substr(d.home_banner.find_last_of(L'\\') + 1), 300);
            if (!dry) {
                if (u.Button(Ui::Id(L"s-banner"), {r.x, r.y, 170, r.h}, L"Choose picture...", icon::Image)) {
                    auto f = PickFiles(nullptr, false, L"Pictures", L"*.png;*.jpg;*.jpeg");
                    if (!f.empty()) {   // keep a copy next to TAO.exe so moving the original doesn't break it
                        std::wstring dst = ExeDir() + L"\\banner" + f[0].substr(f[0].find_last_of(L'.'));
                        if (_wcsicmp(f[0].c_str(), dst.c_str()) == 0 || CopyFileW(f[0].c_str(), dst.c_str(), FALSE)) { d.home_banner = dst; Commit(c); }
                        else u.Toast(L"Couldn't copy that picture", true);
                    }
                }
                if (!d.home_banner.empty() && u.Button(Ui::Id(L"s-banner-x"), {r.x + 180, r.y, 120, r.h}, L"Remove")) { d.home_banner.clear(); Commit(c); }
            }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Top bar", L"", 220);
            if (!dry && u.Dropdown(Ui::Id(L"s-top"), r, {L"Pill", L"Cat", L"Full bar"}, &d.top_style)) Commit(c);
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Cat on the clips", L"On Home's recent clips.", 220);
            if (!dry && u.Dropdown(Ui::Id(L"s-hcat"), r, {L"Off", L"Black cat", L"Drawn cat"}, &d.home_cat)) Commit(c);
            if (d.ui_theme == 3) {
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Background", L"", 220);
            int bg = d.bg_picture ? 2 : d.bg_gradient ? 1 : 0;
            if (!dry && u.Dropdown(Ui::Id(L"s-bg"), r, {L"Solid", L"Gradient", L"Picture"}, &bg)) { d.bg_gradient = bg == 1; d.bg_picture = bg == 2; Commit(c); }
            if (d.bg_picture) {
                Divider(u, x, ry, w);
                r = Row(u, x, ry, w, L"Background picture", d.bg_image.empty() ? L"A PNG or JPG behind the whole app, soft like frosted glass." : d.bg_image.substr(d.bg_image.find_last_of(L'\\') + 1), 300);
                if (!dry && u.Button(Ui::Id(L"s-bgimg"), {r.x, r.y, 170, r.h}, L"Choose picture...", icon::Image)) {
                    auto f = PickFiles(nullptr, false, L"Pictures", L"*.png;*.jpg;*.jpeg");
                    if (!f.empty()) {   // a copy next to TAO.exe, named after the file (a new name reloads it)
                        std::wstring dst = ExeDir() + L"\\background-" + f[0].substr(f[0].find_last_of(L'\\') + 1);
                        if (_wcsicmp(f[0].c_str(), dst.c_str()) == 0 || CopyFileW(f[0].c_str(), dst.c_str(), FALSE)) {
                            if (!d.bg_image.empty() && _wcsicmp(d.bg_image.c_str(), dst.c_str()) && d.bg_image.rfind(ExeDir() + L"\\background-", 0) == 0) DeleteFileW(d.bg_image.c_str());
                            d.bg_image = dst; Commit(c);
                        }
                    }
                }
            }
            }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Show page names on hover", L"The icon sidebar slides open with the page names while the mouse is over it.", 60);
            if (!dry) { bool v = d.sidebar_hover; if (u.Toggle(Ui::Id(L"s-sbhover"), r, &v)) { d.sidebar_hover = v; Commit(c); } }
            Divider(u, x, ry, w);
            r = GridRow(u, x, ry, w, L"Sidebar", L"Hide pages you don't use.", kPageCount - 2, 140, 560);
            if (!dry) {
                for (int i = 1, n = 0; i < kPageCount; i++) {
                    if (i == kSettings) continue;   // always reachable: every setting lives there
                    std::wstring k = std::wstring(L"nav:") + Nav()[i].key;
                    bool on = d.hidden_nav.find(k) == std::wstring::npos;
                    if (u.Checkbox(Ui::Id(k.c_str()), Cell(r, n++, 140), &on, Nav()[i].name)) {
                        if (on) { size_t p = d.hidden_nav.find(k); d.hidden_nav.erase(p, k.size() + 1); } else d.hidden_nav += k + L",";
                        Commit(c);
                    }
                }
            }
        });
    }

    if (Show(7)) {   // Home: add or remove its widgets
        y = Top(L"Home", L"What Home shows. Untick a widget to remove it, tick it to add it back.");
        y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
            struct Wd { const wchar_t* k; const wchar_t* n; } ws[] = {{L"hero", L"Status + headline"}, {L"sound", L"Sound picture"}, {L"status", L"At a glance"},
                {L"c0", L"Replay number"}, {L"c1", L"Recording number"}, {L"c2", L"Current game"}, {L"c3", L"Storage"}, {L"recent", L"Recent clips"}};
            Rect r = GridRow(u, x, ry, w, L"Widgets", L"", 8, 180, 720);
            if (!dry)
                for (int i = 0; i < 8; i++) {
                    std::wstring k = std::wstring(L"w:") + ws[i].k;
                    bool on = d.hidden_nav.find(k) == std::wstring::npos;
                    if (u.Checkbox(Ui::Id(k.c_str(), 7), Cell(r, i, 180), &on, ws[i].n)) {
                        if (on) for (size_t p; (p = d.hidden_nav.find(k)) != std::wstring::npos;) d.hidden_nav.erase(p, k.size());
                        else d.hidden_nav += L"," + k;
                        Commit(c);
                    }
                }
        });
    }

    if (Show(8)) {
        y = Top(L"Backup and restore", L"Settings live in tone-deaf.ini next to tone-deaf.exe: copy the folder and tone deaf is portable.");
        y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
            Rect r = Row(u, x, ry, w, L"Back up settings", L"Save a copy of all settings, hotkeys and game profiles.", 200);
            if (!dry && u.Button(Ui::Id(L"b-exp"), r, L"Export...", icon::Export)) {
                std::wstring p = PickSaveFile(nullptr, L"tone deaf settings.ini", L"Settings file", L"*.ini");
                if (!p.empty()) u.Toast(CopyFileW(a.ini.c_str(), p.c_str(), FALSE) ? L"Settings exported" : L"Could not write that file", false);
            }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Restore settings", L"Load a backup. Your current settings are replaced.", 200);
            if (!dry && u.Button(Ui::Id(L"b-imp"), r, L"Import...", icon::Download)) {
                auto f = PickFiles(nullptr, false, L"Settings file", L"*.ini");
                if (!f.empty()) {
                    Settings s = LoadSettings(f[0]);
                    c.d = s; a.Apply(s); u.Toast(L"Settings restored");
                }
            }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Reset to defaults", L"Every setting back to how tone deaf ships (clips are not touched).", 200);
            if (!dry && u.Button(Ui::Id(L"b-reset"), r, L"Reset...")) {
                u.ShowModal({L"Reset all settings?", L"Hotkeys, quality, audio and game profiles go back to the defaults. Your clips stay where they are.", L"Reset", L"Cancel", true,
                             [&a] { std::wstring tmp = a.ini + L".reset"; DeleteFileW(tmp.c_str()); Settings s = LoadSettings(tmp); DeleteFileW(tmp.c_str());
                                    s.out_dir = a.s.out_dir; s.shot_dir = a.s.shot_dir; a.Apply(s); }});
            }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Open settings file", a.ini, 200);
            if (!dry && u.Button(Ui::Id(L"b-open"), r, L"Open in Notepad")) ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + a.ini + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
        });
    }

    if (Show(9)) {
        // The clip bot and the button link are the owner's own: they show only on the PC that already has them set up
        // (a saved token or Valorant key, or clip_bot=1 in tone-deaf.ini). No way to open them from the window.
        bool bot = !d.bot_token.empty() || !d.val_key.empty() || d.bot || g_owner_preview;
        y = Top(L"Discord", bot ? L"Show tone deaf on your Discord profile, and post your clips in Discord with the clip bot."
                                : L"Show tone deaf on your Discord profile, and post your clips in Discord with /p.");
        y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
            Rect r = Row(u, x, ry, w, L"Show tone deaf on my Discord profile", DiscordRunning() ? L"Discord is open: your friends see \"tone deaf\" with what it's doing." : L"Discord isn't open right now. tone deaf shows up as soon as it is.", 60);
            if (!dry) { bool v = d.discord_rpc; if (u.Toggle(Ui::Id(L"dc-on"), r, &v)) { d.discord_rpc = v; Commit(c); } }
            if (bot) {   // only the owner changes where the button links
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"\"use tone deaf\" button", L"Where it links (a public https:// page). Empty: no button.", 360);
            if (!dry) { std::wstring t = d.discord_url; if (u.TextInput(Ui::Id(L"dc-url"), r, &t, L"https://", true)) { d.discord_url = t; Commit(c); } }
            if (!d.discord_url.empty() && d.discord_url.rfind(L"https://", 0) != 0) {
                Divider(u, x, ry, w);
                Row(u, x, ry, w, L"That link won't show", L"Discord only accepts links that start with https://", 10);
            }
            }
        });
        if (!bot) y = Section(u, x, y + 14, w, L"Post clips in Discord", L"With the tone deaf bot: /p clip name, /list words or /game name, in any chat that has it.");
        if (!bot) y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
            Rect r = Row(u, x, ry, w, L"Post my clips with /p", d.post_clips ? (a.remote ? a.bot_status : BotStatus()) : L"Off. Turn it on to post the clips on this PC with /p in Discord. Nothing is uploaded until you type it.", 60);
            if (!dry) { bool v = d.post_clips; if (u.Toggle(Ui::Id(L"post-clips"), r, &v)) { d.post_clips = v; Commit(c); } }
        });
        if (bot) y = Section(u, x, y + 14, w, L"Clip bot", L"Post your clips in Discord: ,p clip name in a server, or /p clip name in any chat. It's your own bot, run by tone deaf on this PC.");
        if (bot) y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
            std::wstring st = a.remote ? a.bot_status : BotStatus();
            Rect r = Row(u, x, ry, w, L"Clip bot", !d.bot ? L"Off. Paste the bot's token below, then turn this on." : st.empty() ? L"Starting..." : st, 60);
            if (!dry) { bool v = d.bot; if (u.Toggle(Ui::Id(L"bot-on"), r, &v)) { d.bot = v; Commit(c); } }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Bot token", d.bot_token.empty() ? L"Developer Portal > Bot > Reset Token, copy it, then press Paste. tone deaf keeps it encrypted; only your Windows account can read it."
                                                                     : L"Saved and encrypted: only your Windows account on this PC can read it.", 250);
            auto secret = [&](const wchar_t* paste_id, const wchar_t* forget_id, const wchar_t* label, std::wstring& field, bool (*fits)(const std::wstring&),
                              const wchar_t* none, const wchar_t* saved) {   // Paste (encrypted, clipboard emptied) and Remove
                if (u.Button(Ui::Id(paste_id), {r.x, r.y, 132, r.h}, label)) {
                    std::wstring t = ClipboardText();
                    std::wstring blob = fits(t) ? BotProtectToken(t) : L"";
                    if (blob.empty()) u.Toast(none, true);
                    else {
                        field = blob; Commit(c);
                        if (OpenClipboard(nullptr)) { EmptyClipboard(); CloseClipboard(); }   // don't leave it lying around
                        u.Toast(saved);
                    }
                    SecureZeroMemory(t.data(), t.size() * sizeof(wchar_t));
                }
                if (!field.empty() && u.Button(Ui::Id(forget_id), {r.x + 140, r.y, 110, r.h}, L"Remove")) { field.clear(); Commit(c); }
            };
            if (!dry) secret(L"bot-paste", L"bot-forget", L"Paste token", d.bot_token, LooksLikeToken, L"There's no bot token on the clipboard. Copy it in the Developer Portal first.",
                             L"Token saved (and cleared from the clipboard)");
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Valorant key", d.val_key.empty() ? L"For ,val: a free HenrikDev API key (their Discord, #get-a-key, VALORANT Basic Key). Copy it, then press Paste. Kept encrypted like the token."
                                                                     : L"Saved and encrypted. ,val uses it to look up Valorant stats.", 250);
            if (!dry) secret(L"val-paste", L"val-forget", L"Paste key", d.val_key, [](const std::wstring& t) {   // HDEV-xxxxxxxx-xxxx-...
                return t.rfind(L"HDEV-", 0) == 0 && t.size() < 80 && std::all_of(t.begin(), t.end(), [](wchar_t ch) { return iswalnum(ch) || ch == L'-'; }); },
                L"There's no HenrikDev key (HDEV-...) on the clipboard.", L"Valorant key saved (and cleared from the clipboard)");
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Add the bot", L"To a server, or to your apps for /p in any chat. Only you can use the commands (your Discord accounts on this PC, and the bot's owner): they post the clips on this PC.", 298);
            const std::wstring auth = L"https://discord.com/oauth2/authorize?client_id=" + AppId(), server = auth + L"&integration_type=0&scope=bot+applications.commands&permissions=";
            if (!dry) {
                if (u.Button(Ui::Id(L"bot-server"), {r.x, r.y, 150, r.h}, L"Add to a server")) OpenWithShell(server + std::to_wstring(kBotRights));
                if (u.Button(Ui::Id(L"bot-apps"), {r.x + 158, r.y, 140, r.h}, L"Add to my apps")) OpenWithShell(auth + L"&scope=applications.commands&integration_type=1");
            }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Someone else's server", L"If only you can see your clips there, that server blocks apps it hasn't added. Send its admin this invite: once the bot is added, everyone sees them.", 134);
            if (!dry && u.Button(Ui::Id(L"bot-invite"), r, L"Copy invite")) {   // without the manage rights: nothing an admin would mind
                CopyText(u.Hwnd(), server + L"117760"); u.Toast(L"Invite copied. Send it to an admin of that server");
            }
            Divider(u, x, ry, w);
            r = Row(u, x, ry, w, L"Developer Portal", L"Turn on Message Content and Public Bot (Bot page), and User Install (Installation page). Without Public Bot, only you can add the bot to servers.", 134);
            if (!dry && u.Button(Ui::Id(L"bot-portal"), r, L"Open portal")) OpenWithShell(L"https://discord.com/developers/applications/" + AppId() + L"/bot");
            Divider(u, x, ry, w);
            Row(u, x, ry, w, L"Useful commands", L",cmds  every command    ,p name  post a clip (no name: your newest)    ,list words  find clips, then ,p 2    ,game name  your newest clip from a game", 10);
            Divider(u, x, ry, w);
            Row(u, x, ry, w, L"Game commands", L",val name#tag  last 10 matches    ,val profile name#tag  rank, win rate, KDA    ,val match name#tag  last match scoreboard    ,val shop  featured bundles, and for you also tabs with your daily skins and accessories (/val signin: sign in once, so the Riot Client can stay closed)\n,dl name  last 10 Deadlock matches    ,dl profile name  rank, win rate, heroes    ,dl match name  both teams (Steam name, ID or profile link)\n,ow name#1234  Overwatch ranks, win rate, KDA    ,ow comp name#1234  competitive only    ,ow heroes name#1234  most played (BattleTag or Steam name)\n,roblox name  avatar and profile link", 10);
            Divider(u, x, ry, w);
            Row(u, x, ry, w, L"Other commands", L",music song  a song with a preview (none: random)\n,gif  a picture or video as a GIF: attach it, or reply to one\nThey all work with / in any chat too, with clip names suggested as you type. Clips over Discord's limit are shrunk first.", 10);
            Divider(u, x, ry, w);
            Row(u, x, ry, w, L"Server commands", L",purge  delete the last 500 messages in a channel    ,purge 50  the last 50\n,remove  delete every channel and role in your server (asks first)\n,ping @someone 5  ping a person or a role 5 times (50 at most)\nThey work with / too. /ping also works in DMs and group chats, 5 at a time; the other two only in servers. Only you can use them: the account signed in to Discord on this PC, or the bot's owner. The bot gets the rights for them when you add it. If it says it lacks them, press Add to a server again.", 10);
        });
    }

    if (Show(10)) {
        y = Top(L"About tone deaf", L"");
        y = CardBlock(u, x, y, w, [&](float& ry, bool dry) {
            Row(u, x, ry, w, L"tone deaf " + AppVersion(), L"Lightweight game recording and clipping. C++ / Direct3D / Media Foundation, no Electron, no browser, no account.", 10);
            Divider(u, x, ry, w);
            Rect r = Row(u, x, ry, w, L"Log file", L"tone-deaf.log next to tone-deaf.exe: useful if something goes wrong.", 200);
            if (!dry && u.Button(Ui::Id(L"ab-log"), r, L"Open log")) ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + ExeDir() + L"\\tone-deaf.log\"").c_str(), nullptr, SW_SHOWNORMAL);
            Divider(u, x, ry, w);
            const UpdateInfo& up = Update();
            bool get = up.state == UpdateInfo::Available;
            r = Row(u, x, ry, w, L"Updates", up.note.empty() ? L"Looks for a new version on GitHub, only when you press the button. Settings and clips are kept." : up.note, 200);
            if (!dry && u.Button(Ui::Id(L"ab-update"), r, get ? L"Install " + up.version : L"Check for updates", 0, get, up.state != UpdateInfo::Working)) { if (get) UpdateInstall(); else UpdateCheck(); }
        });
    }
    EndScroll(u, sid, y + 60);
    if (ColorPicker(u)) Commit(c);   // on top of the page; opened from the Overlay and Appearance tabs
}
}  // namespace page
