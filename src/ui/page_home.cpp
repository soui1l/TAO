// Home: a live hero (what tone deaf is doing, in one big word, next to an ASCII picture of the sound it hears), the
// numbers that matter in a hairline strip, and the latest clips.
#include "pages.h"
#include "cats.h"
#include "../library.h"
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>

namespace page {

static bool Widget(const Settings& s, const wchar_t* key) { return s.hidden_nav.find(std::wstring(L"w:") + key) == std::wstring::npos; }

// The last ~6 s of sound (desktop + mic, ~16 samples a second) as columns of characters around a centre line, newest
// on the right. When it's quiet a low wave keeps breathing so the panel never looks dead.
static void SoundField(Ui& u, App& a, Rect r) {
    const int N = 96;
    static float hist[N] = {};
    static int64_t last = 0;
    int64_t now = NowMs();
    if (now - last >= 60) { last = now; memmove(hist, hist + 1, sizeof(float) * (N - 1)); hist[N - 1] = a.engine_on ? std::max(a.sys.level.load(), a.mic.level.load()) : 0; }
    float adv = u.TextWidth(L"0000000000", kMono) / 10, lh = 14, t = (now % 3600000) / 1000.f;
    int cols = std::min(N, (int)(r.w / adv)), rows = std::max(3, (int)(r.h / lh)) | 1, mid = rows / 2;
    static const wchar_t ramp[] = L" .:-=+*#%";
    std::wstring row;
    for (int j = 0; j < rows; j++) {
        row.assign(cols, L' ');
        float dy = std::fabs((float)(j - mid)) / std::max(1, mid);   // 0 at the centre line, 1 at the edge
        for (int i = 0; i < cols; i++) {
            float v = std::min(1.f, std::sqrt(hist[N - cols + i]) * 1.3f);
            float idle = 0.2f + 0.14f * std::sin(i * 0.3f - t * 2.f) + 0.07f * std::sin(i * 0.09f + t * 0.8f);
            float e = std::max(v, u.th.motion ? idle : 0.12f) - dy;
            if (e > 0) row[i] = ramp[std::min(8, 1 + (int)(e * 12))];
            else if (j == mid) row[i] = L'.';
        }
        u.Text({r.x, r.y + j * lh - 2, cols * adv + 20, lh + 4}, row, kMono, Alpha(Mix(u.th.text, u.th.accent, 0.35f + 0.65f * dy), 0.95f - 0.55f * dy));
    }
    if (Alive(u)) u.RequestFrame(60);
}

void Home(Ctx& c) {
    Ui& u = c.u; App& a = c.a;
    Rect view = BeginScroll(u, Ui::Id(L"home-scroll"), c.r);
    float x = c.r.x + 36, w = c.r.w - 72, y = c.r.y + 22;
    bool rec = a.rec.Active(), live = a.engine_on && a.s.replay && !a.replay_paused;
    std::wstring sub = a.replay_paused ? L"Paused (privacy app in front or you're away)."
                     : rec ? L"Recording to a file" + std::wstring(a.s.replay ? L", instant replay running too." : L".")
                     : live ? L"Instant replay is on. Press " + a.s.Hotkey(L"save") + L" in game to save the last " + std::to_wstring(a.Effective().seconds) + L" seconds."
                     : L"tone deaf isn't recording. Turn on instant replay or start a recording.";

    // ---- hero: kicker, one big word, the sentence, actions | the sound ----
    bool sound = Widget(a.s, L"sound");
    if (Widget(a.s, L"hero")) {   // Appearance > Home can remove it
    const float hh = 214;
    Rect hero{x, y, w, hh};
    ID2D1Bitmap* banner = a.s.home_banner.empty() ? nullptr : ImageFile(u, a.s.home_banner);
    if (banner) {   // your picture behind the hero, darkened on the text side
        u.Image(hero, banner, 1, true, 14);
        u.Gradient(hero, Alpha(u.th.bg, 0.94f), Alpha(u.th.bg, 0.2f), 14);
    }
    float tx = x + (banner ? 26 : 0), ty = y + (banner ? 20 : 4), lw = sound ? w * 0.56f : w * 0.8f;
    std::wstring kick = a.replay_paused ? L"PAUSED" : rec ? (a.rec.Paused() ? L"RECORDING  /  ON HOLD" : L"RECORDING") : live ? L"INSTANT REPLAY  /  LIVE" : L"IDLE";
    Color kc = a.replay_paused || (rec && a.rec.Paused()) ? u.th.warn : rec ? u.th.danger : live ? u.th.ok : u.th.faint;
    u.Circle(tx + 4, ty + 9, 3.5f, kc);
    u.Text({tx + 16, ty, lw, 18}, kick, kLabel, u.th.sub);
    std::wstring head = a.replay_paused ? L"Paused." : rec ? (a.rec.Paused() ? L"On hold." : L"Rolling " + FormatDuration(a.rec.Seconds())) : live ? L"Listening." : L"Asleep.";
    float k = u.th.motion ? std::clamp((NowMs() - PageEnteredMs()) / 650.f, 0.f, 1.f) : 1.f;
    if (k < 1) u.RequestFrame(33);
    float ry = a.s.ui_theme == 0 ? 9 : 0;   // the vine needs room above and below the word
    TitleText(u, {tx - 3, ty + 20 + ry, lw, 78}, head, kDisplay, u.th.text, Ui::Id(L"home-head"), 0, k);
    u.Text({tx, ty + 100 + ry * 1.4f, lw - 24, 44}, sub, kBody, u.th.sub, kLeft, false, true);
    float by = y + hh - 46 - (banner ? 18 : 0), bx = tx;
    if (!rec) {
        if (u.Button(Ui::Id(L"home-rec"), {bx, by, 172, 38}, L"Start recording", icon::Record, true)) a.StartRecording();
        bx += 182;
    } else {
        if (u.Button(Ui::Id(L"home-stop"), {bx, by, 108, 38}, L"Stop", icon::Stop, true)) a.StopRecording();
        bx += 118;
        if (u.Button(Ui::Id(L"home-pause"), {bx, by, 118, 38}, a.rec.Paused() ? L"Resume" : L"Pause", a.rec.Paused() ? icon::Play : icon::Pause))
            a.rec.Paused() ? a.ResumeRecording() : a.PauseRecording();
        bx += 128;
    }
    if (u.Button(Ui::Id(L"home-open"), {bx, by, 136, 38}, L"Open clips", icon::Forward)) Go(kClips);
    if (sound) {
    Rect sf{x + w * 0.6f, y + 30, w * 0.4f - (banner ? 26 : 0), hh - 62};
    u.Text({sf.x, sf.y - 26, sf.w, 16}, L"SOUND", kLabel, u.th.faint);
    u.Text({sf.x, sf.y - 26, sf.w, 16}, a.engine_on ? L"DESKTOP + MIC" : L"RECORDER OFF", kLabel, u.th.faint, kRight);
    SoundField(u, a, sf);
    }
    y += hh + 22;
    }

    if (!a.engine_error.empty()) {
        Rect b{x, y, w, 52};
        u.Fill(b, Alpha(u.th.danger, 0.12f), 10); u.Stroke(b, Alpha(u.th.danger, 0.5f), 10);
        u.Icon({b.x + 8, b.y, 32, b.h}, icon::Warning, u.th.danger);
        u.Text({b.x + 44, b.y, b.w - 180, b.h}, a.engine_error, kBody, u.th.text);
        if (u.Button(Ui::Id(L"home-retry"), {b.R() - 120, b.y + 9, 108, 34}, L"Try again")) { a.StopEngine(); a.StartEngine(); }
        y += 70;
    }

    // ---- at a glance: four numbers in a hairline strip (Edit removes some; removed ones come back from a row) ----
    static bool edit = false;
    if (Widget(a.s, L"status")) {
        const wchar_t* keys[] = {L"c0", L"c1", L"c2", L"c3"};
        const wchar_t* names[] = {L"Instant replay", L"Recording", L"Current game", L"Storage"};
        int n = 0; for (auto kk : keys) n += Widget(a.s, kk);
        float sy = Section(u, x, y, w, L"At a glance");
        std::wstring et = edit ? L"DONE" : L"EDIT";
        float ew = u.TextWidth(et, kLabel) + 18;
        Rect er{x + w - ew, y, ew, 26};
        bool eh = u.Hover(er);
        if (eh) u.hand = true;
        u.Fill({er.x - 8, er.y + 4, er.w + 8, 18}, u.th.bg);   // cut the section's hairline under the link
        u.Text(er, et, kLabel, eh ? u.th.accent : u.th.sub, kRight);
        if (eh && u.pressed) edit = !edit;
        float cw = w / std::max(1, n), ch = 112;
        int slot = 0; bool hidden_now = false;
        auto Slot = [&](int kk) -> Rect {   // a removed cell is drawn nowhere (empty clip) and can't be clicked
            if (hidden_now) { u.PopClip(); hidden_now = false; }
            if (!Widget(a.s, keys[kk])) { u.PushClip({-10000, -10000, 1, 1}); hidden_now = true; return {-10000, -10000, cw, ch}; }
            Rect r{x + slot * cw, sy, cw, ch};
            if (slot++ > 0) { u.Line(r.x, r.y + 4, r.x, r.B() - 4, u.th.line); r.x += 22; r.w -= 22; }
            r.w -= 14;
            if (edit && u.IconButton(Ui::Id(keys[kk], 61), {r.R() - 30, r.y, 30, 30}, icon::Close, L"Remove")) { c.d.hidden_nav += std::wstring(L",w:") + keys[kk]; Commit(c); }
            return r;
        };
        auto Cell = [&](Rect r, int idx, const std::wstring& label, const std::wstring& value, Color vc, Font vf = kBig) {
            wchar_t no[8]; swprintf(no, 8, L"%02d  ", idx);
            std::wstring L = label; for (auto& chh : L) chh = (wchar_t)towupper(chh);
            u.Text({r.x, r.y + 4, r.w - 34, 16}, no + L, kLabel, u.th.sub);
            u.Text({r.x - 1, r.y + 24, r.w, 44}, value, vf, vc);
        };
        Rect r1 = Slot(0);
        float buf = a.perf.empty() ? 0 : a.perf.back().buffer_mb;
        Cell(r1, 1, L"Instant replay", a.engine_on && a.s.replay ? L"Last " + std::to_wstring(a.Effective().seconds) + L"s" : L"Off", a.engine_on && a.s.replay ? u.th.text : u.th.faint);
        u.Text({r1.x, r1.y + 72, r1.w, 18}, L"Save with " + a.s.Hotkey(L"save"), kSmall, u.th.sub);
        u.Text({r1.x, r1.y + 90, r1.w, 18}, std::to_wstring((int)(buf + 0.5f)) + L" MB held in RAM", kSmall, u.th.faint);
        Rect r2 = Slot(1);
        Cell(r2, 2, L"Recording", rec ? FormatDuration(a.rec.Seconds()) : L"Ready", rec ? u.th.danger : u.th.faint);
        u.Text({r2.x, r2.y + 72, r2.w, 36}, rec ? (a.rec.Paused() ? L"Paused" : L"Writing to a file") : L"Start one from the hero above or with its hotkey", kSmall, u.th.sub, kLeft, false, true);
        Rect r3 = Slot(2);
        Cell(r3, 3, L"Current game", a.current_game.empty() ? L"None" : a.current_game, a.current_game.empty() ? u.th.faint : u.th.text, a.current_game.size() > 12 ? kHeading : kBig);
        std::wstring mode = !a.engine_on ? L"Recorder off" : a.video.stats.game ? L"Game capture (straight from the game)" : L"Recording display " + std::to_wstring(a.s.monitor);
        u.Text({r3.x, r3.y + 72, r3.w, 36}, mode, kSmall, u.th.sub, kLeft, false, true);
        Rect r4 = Slot(3);
        uint64_t used = Library::Get().TotalBytes();
        ULARGE_INTEGER free_b{}, total_b{};
        GetDiskFreeSpaceExW(a.s.out_dir.c_str(), &free_b, &total_b, nullptr);
        Cell(r4, 4, L"Storage", FormatBytes(used), u.th.text);
        u.Text({r4.x, r4.y + 72, r4.w, 18}, FormatBytes(free_b.QuadPart) + L" free on the clips drive", kSmall, u.th.sub);
        u.Progress({r4.x, r4.y + 98, r4.w, 3}, total_b.QuadPart ? 1.f - (float)free_b.QuadPart / total_b.QuadPart : 0);
        if (hidden_now) u.PopClip();
        if (n) y = sy + ch + 22; else y = sy;
        if (edit && n < 4) {   // add removed cells back
            float bx2 = x;
            for (int kk = 0; kk < 4; kk++) if (!Widget(a.s, keys[kk])) {
                float bw = u.TextWidth(names[kk], kBody) + 60;
                if (u.Button(Ui::Id(keys[kk], 62), {bx2, y, bw, 36}, names[kk], icon::Add)) {
                    std::wstring& hn = c.d.hidden_nav;
                    for (size_t p; (p = hn.find(std::wstring(L"w:") + keys[kk])) != std::wstring::npos;) hn.erase(p, 4);
                    Commit(c);
                }
                bx2 += bw + 10;
            }
            y += 56;
        }
    }

    // ---- recent clips ----
    bool show_recent = Widget(a.s, L"recent");
    if (show_recent && a.s.home_cat == 1) y += 48;   // room for the black cat's head above the clips
    float top = y, bottom = y, recent_top = y;
    if (show_recent) {
        float sy = Section(u, x, y, w, L"Recent clips");
        recent_top = sy;
        const wchar_t* va = L"VIEW ALL  \x2192";
        float vw = u.TextWidth(va, kLabel) + 18;
        Rect vr{x + w - vw, y, vw, 26};
        bool vh = u.Hover(vr);
        if (vh) u.hand = true;
        u.Fill({vr.x - 8, vr.y + 4, vr.w + 8, 18}, u.th.bg);
        u.Text({vr.x + (vh ? 3.f : 0.f), vr.y, vr.w, vr.h}, va, kLabel, vh ? u.th.accent : u.th.sub, kRight);
        if (vh && u.pressed) Go(kClips);
        auto recent = Library::Get().Recent(6, true);
        if (recent.empty()) {
            Rect e = Card(u, {x, sy, w, 150});
            u.Text(e.Inset(20), L"No clips yet. While playing, press " + a.s.Hotkey(L"save") + L" to save what just happened.", kBody, u.th.sub, kCenter, true, true);
            bottom = e.B();
        } else {
            int cols = 3; float gap = 18, tw = (w - gap * (cols - 1)) / cols, th = tw * 9 / 16;
            for (size_t i = 0; i < recent.size(); i++) {
                auto& cl = recent[i];
                Rect t{x + (i % cols) * (tw + gap), sy + (i / cols) * (th + 56), tw, th};
                bool hv = u.Hover({t.x, t.y, t.w, t.h + 44});
                if (hv) u.hand = true;
                float kz = u.Anim(Ui::Id(cl.path.c_str(), 9), hv ? 1.f : 0.f);
                u.Fill(t, u.th.card2, 10);
                if (ID2D1Bitmap* b = Thumb(u, cl.path)) {   // hover: the picture leans in a little
                    u.PushClip(t);
                    float gx = t.w * 0.035f * kz, gy = t.h * 0.035f * kz;
                    u.Image({t.x - gx, t.y - gy, t.w + 2 * gx, t.h + 2 * gy}, b, 1, true, 10);
                    u.PopClip();
                } else u.Icon(t, cl.shot ? icon::Image : icon::Video, u.th.faint, kIconBig);
                if (kz > 0) {
                    u.Stroke(t, Alpha(u.th.accent, kz), 10, 1.5f);
                    u.Fill({t.x + t.w / 2 - 22, t.y + t.h / 2 - 22, 44, 44}, Alpha(Hex(0), 0.55f * kz), 22);
                    u.Icon({t.x + t.w / 2 - 22, t.y + t.h / 2 - 22, 44, 44}, cl.shot ? icon::Eye : icon::Play, Alpha(Hex(0xFFFFFF), kz));
                }
                if (!cl.shot && cl.duration > 0) Pill(u, {t.R() - 58, t.B() - 28, 50, 20}, FormatDuration(cl.duration), Hex(0xFFFFFF));
                if (cl.fav) u.Icon({t.x + 6, t.y + 6, 22, 22}, icon::StarFill, u.th.warn, kIconSmall);
                ClipName(u, {t.x, t.B() + 8, t.w, 20}, cl, kSmallBold, hv);
                u.Text({t.x, t.B() + 27, t.w, 18}, (cl.game.empty() ? L"" : cl.game + L"  \x00B7  ") + DateText(cl.mtime), kSmall, u.th.sub);
                if (hv && u.pressed) PreviewOpen(cl.path);
                if (hv && u.rpressed) ClipMenu(u, cl);
            }
            bottom = sy + ((recent.size() + cols - 1) / cols) * (th + 56);
        }
    }
    // the cat on the clips (Appearance setting): the black cat peeking up over the clips, or the drawn one from the side
    if (show_recent && a.s.home_cat == 1)
        if (ID2D1Bitmap* b = CatPhoto(u, 5)) { float ch = 96, cw = ch * 507 / 253; u.Image({x + w - 390, recent_top - ch, cw, ch}, b, 1, false); }
    if (show_recent && a.s.home_cat == 2) u.Svg({x + w - 96, top + 70, 112, 144}, kCatPeek);
    y = bottom + 30;
    EndScroll(u, Ui::Id(L"home-scroll"), y);
    ClipDialogs(u, c.r);   // rename / tags dialogs opened from a clip's right-click menu
    (void)view;
}
}  // namespace page
