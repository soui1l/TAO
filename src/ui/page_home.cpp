// Home: what TAO is doing right now, quick actions, recent clips, storage and live performance.
#include "pages.h"
#include "cats.h"
#include "../library.h"
#include <shellapi.h>
#include <algorithm>

namespace page {

static bool Widget(const Settings& s, const wchar_t* key) { return s.hidden_nav.find(std::wstring(L"w:") + key) == std::wstring::npos; }

void Home(Ctx& c) {
    Ui& u = c.u; App& a = c.a;
    Rect view = BeginScroll(u, Ui::Id(L"home-scroll"), c.r);
    float x = c.r.x + 32, w = c.r.w - 64, y = c.r.y + 28;
    std::wstring sub = a.replay_paused ? L"Paused (privacy app in front or you're away)."
                     : a.rec.Active() ? L"Recording to a file" + std::wstring(a.s.replay ? L", instant replay running too." : L".")
                     : a.engine_on && a.s.replay ? L"Instant replay is on. Press " + a.s.Hotkey(L"save") + L" in game to save the last " + std::to_wstring(a.Effective().seconds) + L" seconds."
                     : L"tao isn't recording. Turn on instant replay or start a recording.";
    Header(u, {x, y, w, 64}, L"Home", sub);
    static bool edit = false;   // Edit cards: an x on each status card, removed ones come back from a row of buttons
    if (!a.s.home_banner.size() && Widget(a.s, L"status") && u.Button(Ui::Id(L"home-edit"), {x + w - 130, y + 14, 130, 34}, edit ? L"Done" : L"Edit cards", edit ? icon::Check : icon::Edit)) edit = !edit;
    y += 76;
    if (!a.engine_error.empty()) {
        Rect b{x, y, w, 52};
        u.Fill(b, Alpha(u.th.danger, 0.14f), 10); u.Stroke(b, Alpha(u.th.danger, 0.5f), 10);
        u.Icon({b.x + 8, b.y, 32, b.h}, icon::Warning, u.th.danger);
        u.Text({b.x + 44, b.y, b.w - 180, b.h}, a.engine_error, kBody, u.th.text);
        if (u.Button(Ui::Id(L"home-retry"), {b.R() - 120, b.y + 9, 108, 34}, L"Try again")) { a.StopEngine(); a.StartEngine(); }
        y += 66;
    }

    // ---- your banner picture, or the status cards ----
    ID2D1Bitmap* banner = a.s.home_banner.empty() ? nullptr : ImageFile(u, a.s.home_banner);
    if (banner) {
        float bh = std::clamp(w * 0.22f, 140.f, 280.f);
        u.Image({x, y, w, bh}, banner, 1, true, 18);
        y += bh + 20;
    } else if (Widget(a.s, L"status")) {
        const wchar_t* keys[] = {L"c0", L"c1", L"c2", L"c3"};
        const wchar_t* names[] = {L"Instant replay", L"Recording", L"Current game", L"Storage"};
        int n = 0; for (auto k : keys) n += Widget(a.s, k);
        float cw = (w - 16 * std::max(0, n - 1)) / std::max(1, n), ch = 150;   // the cards you keep share the row
        int slot = 0; bool hidden_now = false;
        auto Slot = [&](int k) -> Rect {   // a removed card is drawn nowhere (empty clip) and can't be clicked
            if (hidden_now) { u.PopClip(); hidden_now = false; }
            if (!Widget(a.s, keys[k])) { u.PushClip({-10000, -10000, 1, 1}); hidden_now = true; return {-10000, -10000, cw, ch}; }
            Rect r = Card(u, {x + (slot++) * (cw + 16), y, cw, ch});
            if (edit && u.IconButton(Ui::Id(keys[k], 61), {r.R() - 42, r.y + 10, 32, 32}, icon::Close, L"Remove this card")) { c.d.hidden_nav += std::wstring(L",w:") + keys[k]; Commit(c); }
            return r;
        };
        // instant replay
        Rect r1 = Slot(0);
        u.Icon({r1.x + 16, r1.y + 16, 24, 24}, icon::Clock, u.th.accent);
        u.Text({r1.x + 48, r1.y + 16, cw - 64, 24}, cw > 250 ? L"Instant replay" : L"Replay", kBodyBold, u.th.text);
        u.Text({r1.x + 16, r1.y + 54, cw - 32, 34}, a.engine_on && a.s.replay ? L"Last " + std::to_wstring(a.Effective().seconds) + L" s" : L"Off", kBig, a.engine_on && a.s.replay ? u.th.text : u.th.faint);
        u.Text({r1.x + 16, r1.y + 94, cw - 32, 20}, L"Save with " + a.s.Hotkey(L"save"), kSmall, u.th.sub);
        float buf = a.perf.empty() ? 0 : a.perf.back().buffer_mb;
        u.Text({r1.x + 16, r1.y + 116, cw - 32, 20}, L"Buffer in RAM: " + std::to_wstring((int)(buf + 0.5f)) + L" MB", kSmall, u.th.sub);
        // recording
        Rect r2 = Slot(1);
        u.Icon({r2.x + 16, r2.y + 16, 24, 24}, icon::Record, a.rec.Active() ? u.th.danger : u.th.accent);
        u.Text({r2.x + 48, r2.y + 16, cw - 64, 24}, L"Recording", kBodyBold, u.th.text);
        u.Text({r2.x + 16, r2.y + 54, cw - 32, 34}, a.rec.Active() ? FormatDuration(a.rec.Seconds()) : L"Ready", kBig, a.rec.Active() ? u.th.text : u.th.faint);
        if (!a.rec.Active()) {
            if (u.Button(Ui::Id(L"home-rec"), {r2.x + 16, r2.B() - 50, cw - 32, 36}, L"Start recording", icon::Record, true)) a.StartRecording();
        } else {
            float bw = (cw - 40) / 2;
            if (u.Button(Ui::Id(L"home-stop"), {r2.x + 16, r2.B() - 50, bw, 36}, L"Stop", icon::Stop, true)) a.StopRecording();
            if (u.Button(Ui::Id(L"home-pause"), {r2.x + 24 + bw, r2.B() - 50, bw, 36}, a.rec.Paused() ? L"Resume" : L"Pause", a.rec.Paused() ? icon::Play : icon::Pause))
                a.rec.Paused() ? a.ResumeRecording() : a.PauseRecording();
        }
        // current game
        Rect r3 = Slot(2);
        u.Icon({r3.x + 16, r3.y + 16, 24, 24}, icon::Game, u.th.accent);
        u.Text({r3.x + 48, r3.y + 16, cw - 64, 24}, L"Current game", kBodyBold, u.th.text);
        u.Text({r3.x + 16, r3.y + 54, cw - 32, 34}, a.current_game.empty() ? L"None" : a.current_game, a.current_game.size() > 14 ? kHeading : kBig,
               a.current_game.empty() ? u.th.faint : u.th.text);
        std::wstring mode = !a.engine_on ? L"Recorder off" : a.video.stats.game ? L"Game capture (straight from the game)" : L"Recording display " + std::to_wstring(a.s.monitor);
        u.Text({r3.x + 16, r3.y + 94, cw - 32, 40}, mode, kSmall, u.th.sub, kLeft, false, true);
        // storage
        Rect r4 = Slot(3);
        u.Icon({r4.x + 16, r4.y + 16, 24, 24}, icon::Storage, u.th.accent);
        u.Text({r4.x + 48, r4.y + 16, cw - 64, 24}, L"Storage", kBodyBold, u.th.text);
        uint64_t used = Library::Get().TotalBytes();
        ULARGE_INTEGER free_b{}, total_b{};
        GetDiskFreeSpaceExW(a.s.out_dir.c_str(), &free_b, &total_b, nullptr);
        u.Text({r4.x + 16, r4.y + 54, cw - 32, 34}, FormatBytes(used), kBig, u.th.text);
        u.Text({r4.x + 16, r4.y + 92, cw - 32, 20}, FormatBytes(free_b.QuadPart) + L" free on the clips drive", kSmall, u.th.sub);
        u.Progress({r4.x + 16, r4.y + 122, cw - 32, 6}, total_b.QuadPart ? 1.f - (float)free_b.QuadPart / total_b.QuadPart : 0);
        if (hidden_now) u.PopClip();
        if (n) y += ch + 20;
        if (edit && n < 4) {   // add removed cards back
            float bx = x;
            for (int k = 0; k < 4; k++) if (!Widget(a.s, keys[k])) {
                float bw = u.TextWidth(names[k], kBody) + 60;
                if (u.Button(Ui::Id(keys[k], 62), {bx, y, bw, 36}, names[k], icon::Add)) {
                    std::wstring& h = c.d.hidden_nav;
                    for (size_t p; (p = h.find(std::wstring(L"w:") + keys[k])) != std::wstring::npos;) h.erase(p, 4);
                    Commit(c);
                }
                bx += bw + 10;
            }
            y += 56;
        }
    }

    // ---- recent clips ----
    bool show_recent = Widget(a.s, L"recent");
    float lw = w;
    if (show_recent && a.s.home_cat == 1) y += 48;   // room for the black cat's head above the clips
    float top = y, left_bottom = y, right_bottom = y, recent_top = y;
    if (show_recent) {
        float sy = Section(u, x, y, lw, L"Recent clips");
        recent_top = sy;
        if (u.Button(Ui::Id(L"home-all"), {x + lw - 110, y - 2, 110, 30}, L"View all")) Go(kClips);
        auto recent = Library::Get().Recent(6, true);
        if (recent.empty()) {
            Rect e = Card(u, {x, sy, lw, 150});
            u.Text(e.Inset(20), L"No clips yet. While playing, press " + a.s.Hotkey(L"save") + L" to save what just happened.", kBody, u.th.sub, kCenter, true, true);
            left_bottom = e.B();
        } else {
            int cols = 3; float gap = 14, tw = (lw - gap * (cols - 1)) / cols, th = tw * 9 / 16;
            for (size_t i = 0; i < recent.size(); i++) {
                auto& cl = recent[i];
                Rect t{x + (i % cols) * (tw + gap), sy + (i / cols) * (th + 52), tw, th};
                bool hv = u.Hover({t.x, t.y, t.w, t.h + 44});
                if (hv) u.hand = true;
                u.Fill(t, u.th.card2, 10);
                if (ID2D1Bitmap* b = Thumb(u, cl.path)) u.Image(t, b, 1, true, 10);
                else u.Icon(t, cl.shot ? icon::Image : icon::Video, u.th.faint, kIconBig);
                float k = u.Anim(Ui::Id(cl.path.c_str(), 9), hv ? 1.f : 0.f);
                if (k > 0) { u.Stroke(t, Alpha(u.th.accent, k), 10, 2); u.Fill({t.x + t.w / 2 - 22, t.y + t.h / 2 - 22, 44, 44}, Alpha(Hex(0), 0.5f * k), 22);
                             u.Icon({t.x + t.w / 2 - 22, t.y + t.h / 2 - 22, 44, 44}, cl.shot ? icon::Eye : icon::Play, Alpha(Hex(0xFFFFFF), k)); }
                if (!cl.shot && cl.duration > 0) Pill(u, {t.R() - 58, t.B() - 28, 50, 20}, FormatDuration(cl.duration), Hex(0xFFFFFF));
                if (cl.fav) u.Icon({t.x + 6, t.y + 6, 22, 22}, icon::StarFill, u.th.warn, kIconSmall);
                u.Text({t.x + 2, t.B() + 6, t.w - 4, 20}, cl.Name(), kSmallBold, u.th.text);
                u.Text({t.x + 2, t.B() + 24, t.w - 4, 18}, (cl.game.empty() ? L"" : cl.game + L" · ") + DateText(cl.mtime), kSmall, u.th.sub);
                if (hv && u.pressed) PreviewOpen(cl.path);
                if (hv && u.rpressed) ClipMenu(u, cl);
            }
            left_bottom = sy + ((recent.size() + cols - 1) / cols) * (th + 52);
        }
    }
    // the cat on the clips (Appearance setting): the black cat peeking up over the clips, or the drawn one from the side
    if (show_recent && a.s.home_cat == 1)
        if (ID2D1Bitmap* b = CatPhoto(u, 5)) { float ch = 96, cw = ch * 507 / 253; u.Image({x + lw - 390, recent_top - ch, cw, ch}, b, 1, false); }
    if (show_recent && a.s.home_cat == 2) u.Svg({x + lw - 96, top + 70, 112, 144}, kCatPeek);
    y = std::max(left_bottom, right_bottom) + 30;
    EndScroll(u, Ui::Id(L"home-scroll"), y);
    ClipDialogs(u, c.r);   // rename / tags dialogs opened from a clip's right-click menu
    (void)view;
}
}  // namespace page
