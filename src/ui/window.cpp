// The TAO window: sidebar navigation + pages. Created on demand; closing it releases every UI resource while the
// recorder keeps running in the tray.
#include "pages.h"
#include "cats.h"
#include "../library.h"
#include "../editor.h"
#include <dwmapi.h>
#include <shellscalingapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <windowsx.h>
#include <compressapi.h>   // the splash frames are LZMS-packed
#include <psapi.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>

using namespace ui;

namespace {
HWND g_wnd = nullptr;
Ui g_ui;
page::Page g_page = page::kHome;
Settings g_draft;
bool g_pending = false;            // the draft has changes that need a recorder restart
std::wstring g_capture, g_captured;
bool g_captured_ready = false, g_told_tray = false, g_ole = false;
std::map<uint64_t, std::pair<float, float>> g_scroll;   // id -> (offset, content height)
std::map<std::wstring, ComPtr<ID2D1Bitmap1>> g_thumbs;
std::map<std::wstring, int64_t> g_thumb_miss;
const float kSideFull = 220, kSideRail = 72;
ComPtr<ID2D1Bitmap1> g_logo, g_cats[2], g_bgpic;
std::wstring g_bgpic_path;
bool g_quick = false;   // the recorder panel under the status pill is open
std::vector<Rect> g_top_controls;   // clickable things in the top strip (the rest of it drags the window)
int64_t g_opened_ms = 0;            // when the window opened (startup screen)
int64_t g_page_t0 = 0;              // when the current page came on screen (page transition, title decode)
int g_shown_theme = -1;             // the ASCII theme on screen (a change replays the splash, swaps icons)
bool g_active = true;               // this window's app is in front: animation runs only then
int64_t g_settle_ms = 0;            // just left: running transitions may finish until then, so nothing freezes halfway
bool g_held = false;                // a slider or colour is being dragged: its value is saved once, when it's let go
int64_t g_blink_ms = 0;             // the sidebar eye's last blink
std::function<void(Ui&)> g_test_page;   // test mode: drawn in place of the page
const float kTopH = 48;

const page::NavItem kNav[page::kPageCount] = {
    {page::kHome, L"Home", icon::Home, L"home"},           {page::kClips, L"Clips", icon::Video, L"clips"},
    {page::kEditor, L"Editor", icon::Edit, L"editor"},     {page::kGames, L"Games", icon::Game, L"games"},
    {page::kSettings, L"Settings", icon::Settings, L"settings"},  {page::kPerf, L"Performance", icon::Perf, L"performance"},
};

uint32_t ParseHex(const std::wstring& s, uint32_t def) {
    if (s.size() != 6) return def;
    wchar_t* e; unsigned long v = wcstoul(s.c_str(), &e, 16);
    return *e ? def : (uint32_t)v;
}

void Render();

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    Ui& u = g_ui;
    auto dip = [&](LPARAM lp, float* x, float* y) { float s = 96.f / std::max(1.f, u.Dpi()); *x = GET_X_LPARAM(lp) * s; *y = GET_Y_LPARAM(lp) * s; };
    // hotkey capture: the next combo pressed becomes the binding
    if (!g_capture.empty()) {
        UINT vk = 0;
        if (m == WM_KEYDOWN || m == WM_SYSKEYDOWN) vk = (UINT)w;
        else if (m == WM_XBUTTONDOWN) vk = GET_XBUTTON_WPARAM(w) == XBUTTON1 ? VK_XBUTTON1 : VK_XBUTTON2;
        else if (m == WM_MBUTTONDOWN) vk = VK_MBUTTON;
        if (vk && vk != VK_CONTROL && vk != VK_SHIFT && vk != VK_MENU && vk != VK_LWIN && vk != VK_RWIN && vk != VK_LCONTROL && vk != VK_RCONTROL) {
            UINT mods = 0;
            if (GetKeyState(VK_CONTROL) & 0x8000) mods |= MOD_CONTROL;
            if (GetKeyState(VK_MENU) & 0x8000) mods |= MOD_ALT;
            if (GetKeyState(VK_SHIFT) & 0x8000) mods |= MOD_SHIFT;
            if ((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) mods |= MOD_WIN;
            if (vk == VK_ESCAPE) { g_capture.clear(); TheApp().HotkeysResume(); }
            else {
                g_captured = (vk == VK_BACK || vk == VK_DELETE) ? L"" : Hotkeys::Format(mods, vk);
                g_captured_ready = true;
            }
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
    }
    switch (m) {
    case WM_MOUSEMOVE: {
        dip(l, &u.mx, &u.my);
        TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, h, 0}; TrackMouseEvent(&t);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSELEAVE: if (!u.down) { u.mx = u.my = -1; InvalidateRect(h, nullptr, FALSE); } return 0;
    case WM_LBUTTONDOWN: dip(l, &u.mx, &u.my); u.down = u.pressed = true; SetCapture(h); InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_LBUTTONDBLCLK: dip(l, &u.mx, &u.my); u.down = u.pressed = u.dbl = true; SetCapture(h); InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_LBUTTONUP: dip(l, &u.mx, &u.my); u.down = false; u.released = true; ReleaseCapture(); InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_RBUTTONUP: dip(l, &u.mx, &u.my); u.rpressed = true; InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_MOUSEWHEEL: u.wheel += GET_WHEEL_DELTA_WPARAM(w) / 120.f; InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        u.keys.push_back((UINT)w);
        u.ctrl = GetKeyState(VK_CONTROL) & 0x8000; u.shift = GetKeyState(VK_SHIFT) & 0x8000;
        InvalidateRect(h, nullptr, FALSE);
        if (m == WM_SYSKEYDOWN && w != VK_F4) return 0;
        break;
    case WM_KEYUP: u.ctrl = GetKeyState(VK_CONTROL) & 0x8000; u.shift = GetKeyState(VK_SHIFT) & 0x8000; return 0;
    case WM_CHAR: if (w >= 32) { u.chars.push_back((wchar_t)w); InvalidateRect(h, nullptr, FALSE); } return 0;
    case WM_SETCURSOR: if (LOWORD(l) == HTCLIENT) { SetCursor(LoadCursorW(nullptr, u.hand ? IDC_HAND : IDC_ARROW)); return TRUE; } break;
    case WM_SIZE: u.Resize(); InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_ACTIVATEAPP:
        g_active = w != 0;
        if (!w) { if (!u.down) u.mx = u.my = -1; g_settle_ms = NowMs() + 500; SetTimer(h, 2, 1500, nullptr); }   // back in the game: what's moving may finish, then it's still
        InvalidateRect(h, nullptr, FALSE);
        break;
    case WM_DPICHANGED: {
        RECT* r = (RECT*)l;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        u.Resize();
        return 0;
    }
    case WM_NCCALCSIZE:   // no Windows title bar: the client area is the whole window (TAO draws its own buttons)
        if (w) {
            if (IsZoomed(h)) {   // maximized windows hang over the screen edge by the frame width
                UINT dpi = GetDpiForWindow(h);
                int f = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                RECT& r = ((NCCALCSIZE_PARAMS*)l)->rgrc[0]; r.left += f; r.top += f; r.right -= f; r.bottom -= f;
            }
            return 0;
        }
        break;
    case WM_NCHITTEST: {
        POINT pt{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        ScreenToClient(h, &pt);
        RECT rc; GetClientRect(h, &rc);
        float s = GetDpiForWindow(h) / 96.f;
        if (!IsZoomed(h)) {
            int b = (int)(6 * s);
            bool L = pt.x < b, R = pt.x >= rc.right - b, T = pt.y < b, B = pt.y >= rc.bottom - b;
            if (T && L) return HTTOPLEFT; if (T && R) return HTTOPRIGHT; if (B && L) return HTBOTTOMLEFT; if (B && R) return HTBOTTOMRIGHT;
            if (L) return HTLEFT; if (R) return HTRIGHT; if (T) return HTTOP; if (B) return HTBOTTOM;
        }
        float x = pt.x / s, y = pt.y / s;
        if (y < kTopH && x > kSideRail && !g_quick && !page::PreviewIsOpen()) {
            for (auto& r : g_top_controls) if (r.Has(x, y)) return HTCLIENT;
            return HTCAPTION;   // empty top strip: drag the window (double-click maximizes)
        }
        return HTCLIENT;
    }
    case WM_GETMINMAXINFO: {
        float s = GetDpiForWindow(h) / 96.f;
        ((MINMAXINFO*)l)->ptMinTrackSize = {(LONG)(980 * s), (LONG)(640 * s)};
        return 0;
    }
    case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(h, &ps); EndPaint(h, &ps); Render(); return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_TIMER:
        KillTimer(h, w);
        if (w == 1) InvalidateRect(h, nullptr, FALSE);
        if (w == 2 && !g_active) SetProcessWorkingSetSizeEx(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1, 0);   // in the background and still: give the UI's memory back
        return 0;
    case WM_DROPFILES: {  // drop videos/screenshots onto the window: import them into the library (by reference)
        HDROP d = (HDROP)w;
        std::vector<std::wstring> files;
        UINT n = DragQueryFileW(d, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < n; i++) { wchar_t p[MAX_PATH * 2]; if (DragQueryFileW(d, i, p, MAX_PATH * 2)) files.push_back(p); }
        DragFinish(d);
        int added = Library::Get().Import(files);
        u.Toast(added ? std::to_wstring(added) + L" file(s) added to the library" : L"Nothing new to add (MP4, MOV, PNG or JPG files)", added == 0);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_CLOSE:
        if (TheApp().s.close_to_tray) {
            DestroyWindow(h);   // first, so the note below goes to the tray instead of the closing window
            if (!g_told_tray) { g_told_tray = true; TheApp().Notify(L"tone deaf is still recording", L"It keeps running in the tray. Right-click the tray icon to exit."); }
        } else if (TheApp().remote) { LinkSend(false, kCmdExit, L""); DestroyWindow(h); }   // exits TAO (the recorder too)
        else DestroyWindow(TheApp().hwnd);
        return 0;
    case WM_DESTROY:
        page::EditorRelease();
        page::ClipsRelease();
        page::GamesRelease();
        page::PerfRelease();
        page::DropBitmaps();
        u.Shutdown();
        g_wnd = nullptr;
        g_scroll.clear();
        SetProcessWorkingSetSizeEx(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1, 0);  // hand the window's memory back to Windows
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}


// Appearance > Background > Picture: full detail (the user found the blurred version too soft); faint and dimmed.
ID2D1Bitmap* BackgroundPicture(Ui& u, const std::wstring& path) {
    if (path.empty()) return nullptr;
    if (path != g_bgpic_path) { g_bgpic_path = path; g_bgpic = u.LoadBitmap(path, 1920); }
    return g_bgpic.Get();
}
ID2D1Bitmap* Logo(Ui& u) { int t = TheApp().s.ui_theme; if (!g_logo) g_logo = u.LoadBitmapRes(t < 3 ? 21 + t : 3); return g_logo.Get(); }
// Window + taskbar icon of the ASCII theme (the exe keeps its own).
void ApplyWindowIcon(int theme) {
    if (!g_wnd) return;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    LPCWSTR id = MAKEINTRESOURCEW(ThemeIconRes(theme));
    SendMessageW(g_wnd, WM_SETICON, ICON_BIG, (LPARAM)LoadImageW(inst, id, IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_SHARED));
    SendMessageW(g_wnd, WM_SETICON, ICON_SMALL, (LPARAM)LoadImageW(inst, id, IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
}

// Icon rail with a hairline edge; an accent bar slides to the open page. With "open on hover" it widens over the page
// and shows the numbered page names. The eye at the top blinks now and then.
void DrawSidebar(Ui& u, App& a, float w) {
    Rect side{0, 0, w, u.Height()};
    u.Fill(side, u.th.side);
    u.Line(w - 0.5f, 0, w - 0.5f, u.Height(), u.th.line);
    float label = std::clamp((w - kSideRail) / (kSideFull - kSideRail) * 1.6f - 0.6f, 0.f, 1.f);
    u.PushClip(side);
    Rect lg{(kSideRail - 40) / 2, 14, 40, 40};
    if (ID2D1Bitmap* logo = Logo(u)) {
        u.Image(lg, logo, 1, true, 8);
        if (page::Alive(u)) {
            int64_t now = NowMs();
            if (!g_blink_ms || now - g_blink_ms > 7000) g_blink_ms = now;
            float b = (now - g_blink_ms) / 90.f;   // 0..1 the lid closes, 1..2 it opens again
            if (b < 2) {
                float k = b < 1 ? b : 2 - b, top = lg.y + 10, eh = 20 * k;
                u.Fill({lg.x + 2, top, lg.w - 4, eh}, Hex(0x080E1F));
                u.Line(lg.x + 3, top + eh, lg.R() - 3, top + eh, Hex(0x96B2F0), 1.2f);
                u.RequestFrame(16);
            } else u.RequestFrame((int)(7000 - (now - g_blink_ms)) + 5);
        }
    }
    float ix = (kSideRail - 44) / 2, top_y = 72, bottom_y = u.Height() - 64 - 50 * 2, bar = -1;
    // live icons: Games = the game running now (else the newest clip's game), Clips = the newest clip's thumbnail
    static int lib_ver = -1;
    static ClipInfo newest;
    static bool has_newest = false;
    if (Library::Get().version != lib_ver) { lib_ver = Library::Get().version; auto r = Library::Get().Recent(1, false); has_newest = !r.empty(); if (has_newest) newest = r[0]; }
    std::wstring game_path;
    for (auto& g : a.s.profiles)
        if (!g.path.empty() && (a.current_game_exe.empty() ? has_newest && !newest.game.empty() && g.name == newest.game : _wcsicmp(g.exe.c_str(), a.current_game_exe.c_str()) == 0)) game_path = g.path;
    for (int i = 0; i < page::kPageCount; i++) {
        const auto& n = kNav[i];
        if (a.s.hidden_nav.find(std::wstring(L"nav:") + n.key) != std::wstring::npos && n.p != g_page && n.p != page::kSettings) continue;
        bool bottom = n.p == page::kSettings || n.p == page::kPerf;   // at the bottom of the sidebar
        float& y = bottom ? bottom_y : top_y;
        Rect hit{6, y, w - 12, 44};
        bool on = g_page == n.p, hv = u.Hover(hit);
        if (hv) { u.hand = true; if (label <= 0) u.Tooltip(n.name); }
        float t = u.Anim(Ui::Id(n.key, 77), on ? 1.f : hv ? 0.6f : 0.f);
        if (on) bar = y;
        if (!on && t > 0) u.Fill({ix, y, label > 0 ? w - 2 * ix : 44, 44}, Alpha(u.th.hover, t), 10);
        float nudge = on ? 0 : 2 * t;
        Color ic = on ? (a.s.ui_theme < 3 ? u.th.accent : u.th.text) : Mix(u.th.faint, u.th.text, t * 0.8f);
        ID2D1Bitmap* img = a.s.ui_theme < 3 ? nullptr : n.p == page::kGames ? page::ExeIcon(u, game_path) : n.p == page::kClips && has_newest && !newest.shot ? page::Thumb(u, newest.path) : nullptr;
        if (img) u.Image({ix + 8 + nudge, y + 8, 28, 28}, img, on || hv ? 1.f : 0.6f, true, n.p == page::kClips ? 6 : 5);
        else u.Icon({ix + nudge, y, 44, 44}, n.glyph, ic);
        if (label > 0) {
            wchar_t idx[8]; swprintf(idx, 8, L"%02d", i + 1);
            u.Text({ix + 52, y, 26, 44}, idx, kLabel, Alpha(on ? u.th.accent : u.th.faint, label));
            u.Text({ix + 80, y, kSideFull - ix - 88, 44}, n.name, on ? kBodyBold : kBody, Alpha(ic, label));
        }
        if (hv && u.pressed) page::Go(n.p);
        y += 50;
    }
    if (bar >= 0) { float by = u.Anim(Ui::Id(L"sb-bar"), bar, 18); u.Fill({0, by + 12, 2.5f, 20}, u.th.accent, 1); }
    // recorder light at the bottom (words in its tooltip); a ring breathes out of it: slowly while replay listens,
    // quicker while recording
    bool rec = a.rec.Active() && !a.rec.Paused(), live = a.engine_on && a.s.replay && !a.replay_paused;
    Color dot = a.replay_paused ? u.th.warn : a.rec.Active() ? (a.rec.Paused() ? u.th.warn : u.th.danger) : live ? u.th.ok : u.th.faint;
    std::wstring st = a.replay_paused ? L"Paused" : a.rec.Active() ? (a.rec.Paused() ? L"Recording paused" : L"Recording " + FormatDuration(a.rec.Seconds()))
                    : a.engine_on && a.s.replay ? L"Instant replay on: " + a.s.Hotkey(L"save") + L" saves " + std::to_wstring(a.Effective().seconds) + L" s"
                    : L"Not recording";
    Rect sr{6, u.Height() - 62, kSideRail - 12, 44};
    if (u.Hover(sr)) u.Tooltip(st);
    float cx = kSideRail / 2, cy = sr.y + 22;
    if ((rec || live) && page::Alive(u)) {
        float period = rec ? 1100.f : 2800.f, p = std::fmod((float)NowMs(), period) / period;
        u.Circle(cx, cy, 5 + Ease(p) * 12, Alpha(dot, 0.5f * (1 - p)), false, 1.2f);
        u.RequestFrame(u.th.motion == 2 ? 50 : 100);
    }
    u.Circle(cx, cy, 4.5f, dot);
    if (label > 0) u.Text({ix + 52, sr.y, kSideFull - ix - 60, 44}, st, kSmall, Alpha(u.th.sub, label));
    u.PopClip();
}

// Changes made from the quick panel apply at once (unless they'd cut a running recording short: then the Apply bar).
void QuickCommit(App& a) {
    if (g_pending || (page::NeedsRestart(a.s, g_draft) && a.rec.Active())) g_pending = true;
    else a.Apply(g_draft);
}

void DrawQuickPanel(Ui& u, App& a, Rect pill) {
    const float w = 420, h = 16 + 44 + 96 + 48 * 3 + 44 * 2 + 12;
    Rect r{pill.x, pill.B() + 8, w, h};
    u.Fill({r.x, r.y + 8, r.w, r.h}, Hex(0, 0.5f), 16);
    u.Fill(r, u.th.card, 16); u.Stroke(r, u.th.line, 16);
    float px = r.x + 18, pw = w - 36, ry = r.y + 16, right = r.R() - 18;
    // instant replay on/off
    u.Text({px, ry, pw - 120, 30}, L"INSTANT REPLAY", kLabel, u.th.sub);
    u.Text({right - 110, ry, 46, 30}, g_draft.replay ? L"ON" : L"OFF", kLabel, u.th.sub, kRight);
    bool rep = g_draft.replay;
    if (u.Toggle(Ui::Id(L"q-replay"), {right - 52, ry, 52, 30}, &rep)) { g_draft.replay = rep; QuickCommit(a); }
    ry += 44;
    // game detection
    Rect box{px, ry, pw, 84};
    bool bh = u.Hover(box);
    if (bh) u.hand = true;
    u.Fill(box, bh ? u.th.hover : u.th.card2, 12);
    bool found = !a.current_game.empty();
    u.Icon({box.x, box.y + 8, box.w, 28}, icon::Game, found ? u.th.ok : u.th.sub);
    u.Text({box.x + 10, box.y + 34, box.w - 20, 24}, found ? L"Recording " + a.current_game : L"Waiting for a game", kBody, u.th.text, kCenter);
    u.Text({box.x + 10, box.y + 58, box.w - 20, 20}, found ? L"Settings for this game" : L"Click here if tone deaf hasn't found your game", kSmall, u.th.sub, kCenter);
    if (bh && u.pressed) { g_quick = false; page::Go(page::kGames); }
    ry += 96;
    auto label = [&](wchar_t g, const std::wstring& s) { u.Icon({px - 4, ry, 28, 44}, g, u.th.text, kIconSmall); u.Text({px + 30, ry, 150, 44}, s, kBody, u.th.text); };
    // capture source
    label(icon::Monitor, L"Capture");
    int mode = g_draft.source == L"window" ? 0 : 1;
    if (u.Dropdown(Ui::Id(L"q-src"), {right - 240, ry + 5, 190, 34}, {L"Game", L"Desktop"}, &mode)) {
        g_draft.source = mode == 0 ? L"window" : L"monitor";
        QuickCommit(a);
        if (!g_pending) u.Toast(mode == 0 ? L"Recording the game's window (the screen until a game is running)" : L"Recording the whole screen");
    }
    ry += 48;
    // quality
    label(icon::Video, L"Quality");
    std::wstring q = (g_draft.height ? std::to_wstring(g_draft.height) + L"p " : L"Native ") + std::to_wstring(g_draft.fps) + L" FPS";
    u.Text({right - 240, ry, 194, 44}, q, kBody, u.th.text, kRight);
    if (u.IconButton(Ui::Id(L"q-qual"), {right - 38, ry + 4, 38, 36}, icon::Settings, L"Quality settings")) { g_quick = false; page::SettingsTab(0); page::Go(page::kSettings); }
    ry += 48;
    // microphone
    label(icon::Mic, L"Microphone");
    static std::vector<std::pair<std::wstring, std::wstring>> mics;
    static int64_t listed = 0;
    if (NowMs() - listed > 10000) { mics = ListAudioDevices(true); listed = NowMs(); }
    std::vector<std::wstring> names = {L"Windows default"};
    int sel = 0;
    for (size_t i = 0; i < mics.size(); i++) { names.push_back(mics[i].second); if (mics[i].first == g_draft.mic_device) sel = (int)i + 1; }
    if (u.Dropdown(Ui::Id(L"q-mic"), {right - 240, ry + 5, 190, 34}, names, &sel)) { g_draft.mic_device = sel ? mics[sel - 1].first : L""; QuickCommit(a); }
    u.Meter({right - 40, ry + 18, 40, 8}, a.engine_on && a.s.mic ? a.mic.level.load() : 0, a.engine_on && a.s.mic ? a.mic.peak.load() : 0);
    if (a.engine_on) u.RequestFrame(80);
    ry += 48;
    // shortcuts into Settings
    auto link = [&](wchar_t g, const std::wstring& s, int tab) {
        Rect lr{px - 8, ry, pw + 16, 44};
        bool lh = u.Hover(lr);
        if (lh) { u.hand = true; u.Fill(lr, u.th.hover, 10); }
        label(g, s);
        u.Icon({right - 30, ry, 30, 44}, icon::Forward, u.th.sub, kIconSmall);
        if (lh && u.pressed) { g_quick = false; page::SettingsTab(tab); page::Go(page::kSettings); }
        ry += 44;
    };
    link(icon::Audio, L"Audio sources", 1);
    link(icon::Settings, L"Recorder settings", 0);
    if ((u.pressed && !r.Has(u.mx, u.my) && !pill.Has(u.mx, u.my) && !u.ModalOpen()) || u.KeyPressed(VK_ESCAPE)) g_quick = false;
}

// Minimize / maximize / close at the top right (there's no Windows title bar).
void DrawCaptionButtons(Ui& u) {
    const float bw = 46, bh = 34;
    const wchar_t glyphs[3] = {0xE921, (wchar_t)(IsZoomed(g_wnd) ? 0xE923 : 0xE922), 0xE8BB};
    for (int i = 0; i < 3; i++) {
        Rect r{u.Width() - bw * (3 - i), 0, bw, bh};
        g_top_controls.push_back(r);
        bool hv = u.Hover(r);
        if (hv) u.Fill(r, i == 2 ? Hex(0xC42B1C) : Alpha(Hex(0xFFFFFF), 0.08f));
        u.Icon(r, glyphs[i], hv ? Hex(0xFFFFFF) : u.th.sub, kIconSmall);
        if (hv && u.pressed) {
            if (i == 0) ShowWindow(g_wnd, SW_MINIMIZE);
            else if (i == 1) ShowWindow(g_wnd, IsZoomed(g_wnd) ? SW_RESTORE : SW_MAXIMIZE);
            else PostMessageW(g_wnd, WM_CLOSE, 0, 0);
        }
    }
}

// Startup screen: the user's ASCII lily bouquet (assets/splash.bin, packed from their HTML export by
// assets/make-splash.py) plays from nothing to full bloom in coloured characters while "tone deaf" decodes under it,
// holds a moment, then falls apart and the app shows through. ~3.8 s; a click skips ahead; Appearance > Startup
// animation turns it off. The frames are unpacked when the window opens and freed as soon as the splash ends.
const int64_t kSplashMs = 3800, kFrameMs = 35;
bool SplashActive() { return g_opened_ms && NowMs() - g_opened_ms < kSplashMs; }
float Hash01(uint32_t h) { h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16; return (h & 0xFFFFFF) / 16777216.f; }
struct SplashAnim { int cols = 0, rows = 0, frames = 0; std::vector<D2D1_COLOR_F> pal; wchar_t glyph[16]{}; std::vector<uint8_t> raw; const uint8_t* data = nullptr;
    ComPtr<ID2D1Bitmap1> sheet; ComPtr<ID2D1SpriteBatch> batch; } g_anim;
bool LoadSplash() {
    if (g_anim.data) return true;
    int theme = TheApp().s.ui_theme;
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(7 + (theme < 3 ? theme : 0)), (LPCWSTR)RT_RCDATA);   // flowers, koi, eye
    const BYTE* src = r ? (const BYTE*)LockResource(LoadResource(nullptr, r)) : nullptr;
    DECOMPRESSOR_HANDLE h = nullptr;
    if (!src || !CreateDecompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &h)) return false;
    DWORD n = SizeofResource(nullptr, r);
    SIZE_T need = 0;
    Decompress(h, (PVOID)src, n, nullptr, 0, &need);   // asks for the unpacked size
    g_anim.raw.resize(need);
    bool ok = need > 28 && Decompress(h, (PVOID)src, n, g_anim.raw.data(), need, &need);
    CloseDecompressor(h);
    const uint8_t* p = g_anim.raw.data();
    if (!ok || memcmp(p, "TDA1", 4)) { std::vector<uint8_t>().swap(g_anim.raw); return false; }
    uint16_t v[4]; memcpy(v, p + 4, sizeof v);
    g_anim.cols = v[0]; g_anim.rows = v[1]; g_anim.frames = v[2];
    size_t off = 12;
    g_anim.pal.clear();
    for (int i = 0; i < v[3]; i++, off += 3) g_anim.pal.push_back({p[off] / 255.f, p[off + 1] / 255.f, p[off + 2] / 255.f, 1});
    for (int i = 0; i < 16; i++) g_anim.glyph[i] = p[off + i];
    off += 16;
    if (!g_anim.frames || g_anim.pal.empty() || off + (size_t)g_anim.frames * g_anim.cols * g_anim.rows * 2 > g_anim.raw.size()) { std::vector<uint8_t>().swap(g_anim.raw); return false; }
    g_anim.data = p + off;
    return true;
}
void FreeSplash() { g_anim.data = nullptr; std::vector<uint8_t>().swap(g_anim.raw); g_anim.sheet.Reset(); g_anim.batch.Reset(); }
void DrawSplash(Ui& u) {
    if (!SplashActive()) { if (g_anim.data) FreeSplash(); return; }
    if (u.pressed) { int64_t skip = NowMs() - (kSplashMs - 450); if (g_opened_ms > skip) g_opened_ms = skip; }
    int64_t ms = NowMs() - g_opened_ms;
    float t = ms / 1000.f, out = std::clamp((ms - (kSplashMs - 450)) / 450.f, 0.f, 1.f);
    u.RequestFrame(16);
    float W = u.Width(), H = u.Height(), bottom = H * 0.62f;
    u.Fill({0, 0, W, H}, Alpha(u.th.bg, 1 - out * out));
    if (LoadSplash()) {
        SplashAnim& A = g_anim;
        // cells keep the export's 6:10 shape; the font is sized so that one character advance is one cell
        static ComPtr<IDWriteTextFormat> fmt;
        static float fmt_size = 0, adv1 = 0;
        wchar_t fam[64] = L"Consolas";
        u.Fmt(kMono)->GetFontFamilyName(fam, 64);
        if (!adv1) {
            ComPtr<IDWriteTextFormat> f10; ComPtr<IDWriteTextLayout> l; DWRITE_TEXT_METRICS m{};
            if (SUCCEEDED(u.Dw()->CreateTextFormat(fam, nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 10, L"en-us", &f10)) &&
                SUCCEEDED(u.Dw()->CreateTextLayout(L"0000000000", 10, f10.Get(), 1000, 100, &l))) l->GetMetrics(&m);
            adv1 = m.widthIncludingTrailingWhitespace > 0 ? m.widthIncludingTrailingWhitespace / 100 : 0.55f;
        }
        float lh = std::min(H * 0.66f / A.rows, W * 0.9f / A.cols / 0.6f), adv = lh * 0.6f, fs = adv / adv1;
        if (!fmt || std::fabs(fs - fmt_size) > 0.05f) {
            fmt.Reset();
            if (FAILED(u.Dw()->CreateTextFormat(fam, nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, fs, L"en-us", &fmt))) return;
            fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            fmt_size = fs; A.sheet.Reset();
        }
        float x0 = (W - A.cols * adv) / 2, y0 = H * 0.05f;
        int f = std::min(A.frames - 1, (int)(ms / kFrameMs));
        size_t cells = (size_t)A.cols * A.rows;
        const uint8_t* gl = A.data + (size_t)f * cells * 2, *cl = gl + cells;
        // Thousands of characters a frame: stamped from one small picture of the 16 glyphs. (As text they left 60 MB behind.)
        // Each glyph is in it at four quarter-pixel positions, so the stamps sit on whole pixels and stay as sharp as text.
        ComPtr<ID2D1DeviceContext3> dc;
        if (FAILED(u.Dc()->QueryInterface(IID_PPV_ARGS(&dc)))) return;   // Windows 10 1607 or later
        float k = u.Dpi() / 96;
        UINT gw = (UINT)(adv * k) + 4, gh = (UINT)(lh * k * 1.6f) + 1;
        D2D1_SIZE_U have = A.sheet ? A.sheet->GetPixelSize() : D2D1_SIZE_U{0, 0};
        if (!A.batch || have.width != 16 * gw || have.height != 4 * gh) {   // also after a resize or a move to a display with other scaling
            D2D1_BITMAP_PROPERTIES1 bp{{DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED}, u.Dpi(), u.Dpi(), D2D1_BITMAP_OPTIONS_TARGET};
            ComPtr<ID2D1Image> old; ComPtr<ID2D1SolidColorBrush> white; D2D1_MATRIX_3X2_F ot;
            if (FAILED(dc->CreateBitmap({16 * gw, 4 * gh}, nullptr, 0, &bp, &A.sheet)) || FAILED(dc->CreateSpriteBatch(&A.batch)) ||
                FAILED(dc->CreateSolidColorBrush({1, 1, 1, 1}, &white))) return;
            dc->GetTarget(&old); dc->GetTransform(&ot);
            dc->SetTarget(A.sheet.Get()); dc->SetTransform(D2D1::Matrix3x2F::Identity()); dc->Clear({0, 0, 0, 0});
            for (UINT i = 0; i < 64; i++) {
                float x = ((i & 15) * gw + 1 + (i >> 4) / 4.f) / k, y = (i >> 4) * gh / k;
                dc->DrawText(&A.glyph[i & 15], 1, fmt.Get(), {x, y, x + 100, y + 100}, white.Get());
            }
            dc->SetTarget(old.Get()); dc->SetTransform(ot);
        }
        std::vector<D2D1_RECT_F> at; std::vector<D2D1_RECT_U> from; std::vector<D2D1_COLOR_F> col;
        for (size_t n = 0; n < cells; n++) {
            if (!gl[n] || cl[n] >= A.pal.size() || (out > 0 && Hash01((uint32_t)n * 2654435761u) < out * 1.2f)) continue;   // falls apart at random
            float x = (x0 + n % A.cols * adv) * k, y = std::round((y0 + n / A.cols * lh) * k), px = std::floor(x);
            UINT sx = (gl[n] & 15) * gw, sy = (UINT)((x - px) * 4) * gh;
            at.push_back({(px - 1) / k, y / k, (px - 1 + gw) / k, (y + gh) / k});
            from.push_back({sx, sy, sx + gw, sy + gh});
            D2D1_COLOR_F c = A.pal[cl[n]]; c.a = 1 - out; col.push_back(c);
        }
        A.batch->Clear();
        if (!at.empty() && SUCCEEDED(A.batch->AddSprites((UINT32)at.size(), at.data(), from.data(), col.data()))) {
            dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);   // what sprites need
            dc->DrawSpriteBatch(A.batch.Get(), A.sheet.Get(), D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        }
        bottom = y0 + A.rows * lh;
    }
    if (t > 0.4f) {
        float wk = std::clamp((t - 0.4f) / 0.9f, 0.f, 1.f), wy = bottom + 6;
        float ww = u.TextWidth(L"tone deaf", kDisplay);
        page::TitleText(u, {W / 2 - ww / 2, wy, ww + 80, 76}, L"tone deaf", kDisplay, Alpha(u.th.text, 1 - out), Ui::Id(L"splash-word"), wk);
        u.Text({0, wy + 76, W, 18}, L"INSTANT REPLAY", kLabel, Alpha(u.th.sub, wk * (1 - out)), kCenter);
        u.Fill({W / 2 - 60, wy + 100, 120 * std::min(1.f, ms / (float)(kSplashMs - 450)), 1}, Alpha(u.th.accent, 0.8f * (1 - out)));   // loading hairline
    }
}

// Top left: what tone deaf is recording (click: the quick panel), the clip length and save key as key caps, and the
// last second of sound as thin bars.
void DrawStatusBar(Ui& u, App& a, float left) {
    bool game_mode = g_draft.source == L"window";
    std::wstring status = !a.engine_on || !a.s.replay ? L"Replay off" : !a.current_game.empty() ? a.current_game
                        : game_mode ? L"Waiting for a game" : L"Recording the screen";
    float y = 8, h = 32;
    int style = a.s.top_style;   // 0 pill, 1 a cat hangs down from the top of the window at the pill's left end, 2 one bar across the whole top
    bool cat = style == 1;
    if (style == 2) u.Fill({left + 8, -20, u.Width() - left - 8 - 146, kTopH - 2 + 20}, u.th.card, 14);   // only its bottom corners show
    const float cat_h = 44, cat_w = cat_h * 198 / 128;   // the photo's own proportions
    Rect pill{left + (cat ? 8 + cat_w - 16 : 16.f), y, std::min(280.f, u.TextWidth(status, kBody) + (cat ? 40.f : 54.f)), h};
    bool hv = u.Hover(pill);
    if (hv) { u.hand = true; u.Tooltip(L"Recorder"); }
    if (style != 2 || hv || g_quick) {
        u.Fill(pill, g_quick || hv ? u.th.hover : cat ? Hex(0x1E1E24) : Alpha(u.th.card, 0.92f), cat ? h / 2 : 10);
        if (!cat) u.Stroke(pill, g_quick ? Alpha(u.th.accent, 0.7f) : u.th.line, 10);
    }
    if (cat) {
        if (ID2D1Bitmap* b = page::CatPhoto(u, 6)) u.Image({left + 8, 0, cat_w, cat_h}, b, 1, false);   // hangs from the window's top edge, over the pill's end
        u.Text({pill.x + 22, y, pill.w - 28, h}, status, kBody, u.th.text);
    } else {
        u.Icon({pill.x + 8, y, 28, h}, game_mode || !a.current_game.empty() ? icon::Game : icon::Monitor, !a.current_game.empty() ? u.th.ok : u.th.sub, kIconSmall);
        u.Text({pill.x + 38, y, pill.w - 46, h}, status, kBody, u.th.text);
    }
    if (hv && u.pressed) g_quick = !g_quick;
    g_top_controls.push_back(pill);
    float cx = pill.R() + 16;
    std::wstring clip = L"CLIP " + std::to_wstring(a.Effective().seconds) + L"S";
    u.Text({cx, y, 120, h}, clip, kLabel, u.th.sub);
    cx += u.TextWidth(clip, kLabel) + 10;
    std::vector<std::wstring> keys;   // "Alt+F11" -> [ALT] [F11]  ("Num+" keeps its plus)
    std::wstring hk = a.s.Hotkey(L"save");
    for (size_t p = 0; p < hk.size();) {
        size_t q = hk.find(L'+', p);
        if (q == std::wstring::npos) q = hk.size();
        if (q == p && !keys.empty()) { keys.back() += L"+"; p = q + 1; continue; }
        keys.push_back(hk.substr(p, q - p)); p = q + 1;
    }
    for (auto& k : keys) {
        for (auto& ch : k) ch = (wchar_t)towupper(ch);
        float kw = std::max(30.f, u.TextWidth(k, kLabel) + 16);
        Rect kr{cx, y + 4, kw, h - 8};
        u.Fill(kr, u.th.card2, 6); u.Stroke(kr, u.th.line, 6);
        u.Text(kr, k, kLabel, u.th.text, kCenter);
        cx += kw + 5;
    }
    if (a.engine_on) {   // desktop + mic level over the last second
        static float hist[18] = {};
        static int64_t last = 0;
        if (NowMs() - last >= 55) { last = NowMs(); memmove(hist, hist + 1, sizeof hist - sizeof *hist); hist[17] = std::max(a.sys.level.load(), a.mic.level.load()); }
        cx += 12;
        for (int i = 0; i < 18; i++) {
            float bh = 2 + std::min(1.f, std::sqrt(hist[i])) * 18;
            u.Fill({cx + i * 4.f, y + h / 2 - bh / 2, 2, bh}, Alpha(u.th.accent, 0.3f + 0.7f * i / 17.f), 1);
        }
        if (page::Alive(u)) u.RequestFrame(60);
    }
    if (g_quick) DrawQuickPanel(u, a, pill);
}

void DrawPendingBar(Ui& u, App& a, Rect area) {
    if (!g_pending) return;
    Rect bar{area.x + 24, area.B() - 70, area.w - 48, 54};
    u.Fill({bar.x, bar.y + 4, bar.w, bar.h}, Hex(0, 0.3f), 12);
    u.Fill(bar, u.th.card2, 12); u.Stroke(bar, Alpha(u.th.accent, 0.6f), 12);
    u.Icon({bar.x + 10, bar.y, 30, bar.h}, icon::Info, u.th.accent);
    u.Text({bar.x + 44, bar.y, bar.w - 360, bar.h}, a.rec.Active() ? L"Applying restarts the recorder and saves the current recording." : L"These changes restart the recorder (the replay buffer starts fresh).", kBody, u.th.text);
    if (u.Button(Ui::Id(L"pend-apply"), {bar.R() - 150, bar.y + 9, 136, 36}, L"Apply", icon::Check, true)) {
        a.Apply(g_draft); g_pending = false; u.Toast(a.engine_error.empty() ? L"Settings applied" : a.engine_error, !a.engine_error.empty());
    }
    if (u.Button(Ui::Id(L"pend-discard"), {bar.R() - 270, bar.y + 9, 110, 36}, L"Discard")) { g_draft = a.s; g_pending = false; }
}

void Render() {
    // A Windows dialog opened from a button (file picker, ...) or the clip menu runs its own message loop inside our
    // frame; drawing again from in there re-ran the same click: stacked dialogs, menus that closed at once. One at a time.
    static bool busy = false;
    if (busy) return;
    struct Busy { Busy() { busy = true; } ~Busy() { busy = false; } } guard;
    Ui& u = g_ui;
    if (!g_wnd) return;
    App& a = TheApp();
    bool custom = a.s.ui_theme >= 3;   // the ASCII themes bring their own colours; Custom: tone + accent + background
    Theme th = custom ? ThemeFor(a.s.ui_tone) : AsciiTheme(a.s.ui_theme);
    if (custom) { th.accent = Hex(ParseHex(a.s.accent, 0x4C7DFF)); th.accent2 = Mix(th.accent, Hex(0xFFFFFF), 0.35f); }
    th.round = a.s.ui_round ? 1.f : 0.45f;
    th.motion = a.s.ui_motion;
    u.th = th;
    if (!u.BeginFrame()) return;
    u.SetHeadFont(a.s.ui_font);
    if (g_shown_theme != a.s.ui_theme) {   // a new ASCII theme: its icons, and the splash plays again with its animation
        if (g_shown_theme >= 0) { g_opened_ms = NowMs(); FreeSplash(); }
        g_shown_theme = a.s.ui_theme; g_logo.Reset(); ApplyWindowIcon(g_shown_theme);
    }
    if (!g_pending && !g_held) g_draft = a.s;  // follow changes made elsewhere (tray, hotkeys, game detection)
    bool alive = page::Alive(u);
    ID2D1Bitmap* bgpic = custom && a.s.bg_picture ? BackgroundPicture(u, a.s.bg_image) : nullptr;
    if (bgpic) {   // faint and dimmed
        u.Image({0, 0, u.Width(), u.Height()}, bgpic, 0.42f, true);
        u.Fill({0, 0, u.Width(), u.Height()}, Hex(0x000000, 0.25f));
    } else if (custom && a.s.bg_gradient) u.Gradient({0, 0, u.Width(), u.Height()}, u.th.bg, Mix(u.th.bg, u.th.accent, 0.22f), 0, true);
    if (a.s.ui_ascii && !bgpic) {   // the drifting ASCII field; it only moves while this window is in front
        u.AsciiField({0, 0, u.Width(), u.Height()}, 0.4f, alive);
        u.Gradient({kSideRail, 0, u.Width() - kSideRail, u.Height()}, Alpha(u.th.bg, 0.95f), Alpha(u.th.bg, 0.1f));   // fades out toward the text side: texture at the edge, never behind words
        if (alive) u.RequestFrame(u.th.motion == 2 ? 125 : 250);
    }
    // Icon rail; with "open on hover" it slides open over the page while the mouse is on it.
    bool hover = a.s.sidebar_hover;
    float side = kSideRail;
    bool over_side = false;
    if (hover) {
        static bool open = false;
        open = u.mx >= 0 && u.mx < (open ? kSideFull : kSideRail);
        side = u.Anim(Ui::Id(L"sb-open"), open ? kSideFull : kSideRail, 16);
        over_side = open;
    }
    // The quick panel and the clip preview sit above the page: the page ignores the mouse while one is open.
    g_top_controls.clear();
    bool splash = SplashActive();
    bool pre_block = u.block_input;
    if (splash) u.block_input = true;   // the startup screen is on top
    bool above = g_quick || page::PreviewIsOpen();
    if (above) u.top_layer = 9;
    if (!hover) DrawSidebar(u, a, side);
    Rect area{kSideRail, 48, u.Width() - kSideRail, u.Height() - 48};   // the top 48 px hold the status pill
    page::Ctx c{u, a, area, g_draft};
    if (g_held && !u.active) { g_held = false; page::Commit(c); }   // let go
    bool blocked = u.block_input;
    u.block_input = blocked || over_side;   // the open sidebar covers the page: the page mustn't react under it
    static int shown = -1;   // page transition: the new page rises 14 px and fades in
    if (shown != (int)g_page) { if (shown == page::kEditor) page::EditorRelease(); shown = (int)g_page; g_page_t0 = NowMs(); }
    float pk = u.th.motion ? Ease((NowMs() - g_page_t0) / 300.f) : 1.f;
    if (pk < 1) { u.RequestFrame(); u.PushOffset(0, (1 - pk) * 14); }
    if (g_test_page) g_test_page(u);
    else switch (g_page) {
    case page::kHome: page::Home(c); break;
    case page::kClips: page::Clips(c); break;
    case page::kEditor: page::Editor(c); break;
    case page::kGames: page::Games(c); break;
    case page::kSettings: page::SettingsPage(c); break;
    case page::kPerf: page::Perf(c); break;
    default: break;
    }
    if (pk < 1) { u.PopOffset(); u.Fill(area, Alpha(u.th.bg, (1 - pk) * 0.9f)); }
    u.layer = 0;
    DrawPendingBar(u, a, area);
    u.layer = page::PreviewIsOpen() ? 0 : 9;
    DrawStatusBar(u, a, kSideRail);
    u.layer = 9;
    DrawCaptionButtons(u);
    if (page::PreviewIsOpen()) page::PreviewDraw(u);
    u.layer = 0;
    if (above && !g_quick && !page::PreviewIsOpen()) u.top_layer = 0;
    u.block_input = blocked;
    if (hover) DrawSidebar(u, a, side);
    if (splash) { u.layer = 9; DrawSplash(u); u.layer = 0; }
    u.block_input = pre_block;
    u.EndFrame();
    u.ClearInput();
    if (!g_wnd) return;
    int ms = u.NextFrameMs();
    // Another app is in front: no animation. (The mouse over this window, or an export's progress bar, still redraws.)
    if (!g_active && !SplashActive() && u.mx < 0 && NowMs() > g_settle_ms) ms = EditorBusy() ? std::max(ms, 500) : -1;
    if (ms >= 0) SetTimer(g_wnd, 1, std::max(1, ms), nullptr);
    if (!g_active) SetTimer(g_wnd, 2, 1500, nullptr);   // trim once nothing has been drawn for a moment
}

struct DropSource : IDropSource {
    LONG refs = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** p) override {
        if (id == IID_IUnknown || id == IID_IDropSource) { *p = this; AddRef(); return S_OK; }
        *p = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs); }
    ULONG STDMETHODCALLTYPE Release() override { LONG r = InterlockedDecrement(&refs); if (!r) delete this; return r; }
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL esc, DWORD keys) override {
        if (esc) return DRAGDROP_S_CANCEL;
        if (!(keys & MK_LBUTTON)) return DRAGDROP_S_DROP;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
};
}  // namespace

// ---------------------------------------------------------------- public window API

void OpenMainWindow(int pg) {
    if (AppReady() && TheApp().tray) { LinkOpenUi(TheApp(), pg, L""); return; }   // recorder: the window is its own process
    if (pg >= 0 && pg < page::kPageCount) g_page = (page::Page)pg;
    if (g_wnd) {
        if (IsIconic(g_wnd)) ShowWindow(g_wnd, SW_RESTORE);
        SetForegroundWindow(g_wnd);
        InvalidateRect(g_wnd, nullptr, FALSE);
        return;
    }
    if (!g_ole) g_ole = SUCCEEDED(OleInitialize(nullptr));
    HINSTANCE inst = GetModuleHandleW(nullptr);
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{sizeof wc}; wc.style = CS_DBLCLKS; wc.lpfnWndProc = WndProc; wc.hInstance = inst; wc.lpszClassName = L"TAO.window";
        wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
        wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        reg = true;
    }
    POINT pt; GetCursorPos(&pt);
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof mi}; GetMonitorInfoW(mon, &mi);
    UINT dpi = 96, dy; GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dpi, &dy);
    float s = dpi / 96.f;
    int W = std::min((int)(1320 * s), (int)(mi.rcWork.right - mi.rcWork.left) - 40), H = std::min((int)(840 * s), (int)(mi.rcWork.bottom - mi.rcWork.top) - 40);
    int X = mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - W) / 2, Y = mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - H) / 2;
    g_wnd = CreateWindowExW(WS_EX_ACCEPTFILES, L"TAO.window", L"tone deaf", WS_OVERLAPPEDWINDOW, X, Y, W, H, nullptr, nullptr, inst, nullptr);
    BOOL dark = TRUE; DwmSetWindowAttribute(g_wnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    int corners = 2; DwmSetWindowAttribute(g_wnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE: round */, &corners, sizeof corners);
    COLORREF border = RGB(0x26, 0x2A, 0x33); DwmSetWindowAttribute(g_wnd, 34 /* DWMWA_BORDER_COLOR */, &border, sizeof border);
    SetWindowPos(g_wnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);   // apply the frameless layout
    g_opened_ms = TheApp().s.ui_splash ? NowMs() : 0;
    if (!g_ui.Init(g_wnd)) { Log("UI init failed"); DestroyWindow(g_wnd); g_wnd = nullptr; return; }
    g_draft = TheApp().s;
    ShowWindow(g_wnd, SW_SHOW);
    SetForegroundWindow(g_wnd);
    DWORD front = 0; GetWindowThreadProcessId(GetForegroundWindow(), &front);
    g_active = front == GetCurrentProcessId();   // opened behind a game: Windows sends no message about that
    Library::Get().Rescan();
}

bool MainWindowOpen() { return g_wnd != nullptr; }
bool MainWindowInFront() { return g_wnd && g_active; }
void MainWindowRefresh() { if (g_wnd) InvalidateRect(g_wnd, nullptr, FALSE); }
void MainWindowThumbChanged(const std::wstring& clip) { g_thumbs.erase(clip); g_thumb_miss.erase(clip); }
void CloseMainWindow() {
    if (AppReady() && TheApp().tray) { if (TheApp().ui_proc) LinkSend(true, kCmdQuit, L""); return; }
    if (g_wnd) DestroyWindow(g_wnd);
}
bool EditorBusy() { return page::ExportRunning(); }
void WindowToast(const std::wstring& s) { if (g_wnd) g_ui.Toast(s); }
void OpenEditorWith(const std::wstring& clip) {
    if (AppReady() && TheApp().tray) { LinkOpenUi(TheApp(), page::kEditor, clip); return; }
    OpenMainWindow(page::kEditor); page::EditorOpen(clip);
}

// ---------------------------------------------------------------- shared helpers

namespace page {
const NavItem* Nav() { return kNav; }
void Go(Page p) { if (g_page == kPerf && p != kPerf) PerfRelease(); g_page = p; g_ui.focus = 0; g_ui.top_layer = 0; MainWindowRefresh(); }
Page Current() { return g_page; }

bool Alive(Ui& u) { return g_active && u.th.motion > 0; }
int64_t PageEnteredMs() { return g_page_t0; }

// ---- ASCII theme text: page titles, the Home headline and the splash name carry the theme ----
namespace {
// A koi from the side: teardrop body, forked tail, colour patches; heading `ang` radians, `len` px long.
void Koi(Ui& u, float x, float y, float ang, float len, float alpha) {
    ID2D1DeviceContext* dc = u.Dc();
    ComPtr<ID2D1Factory> fac; dc->GetFactory(&fac);
    ComPtr<ID2D1PathGeometry> g; ComPtr<ID2D1GeometrySink> sk;
    if (FAILED(fac->CreatePathGeometry(&g)) || FAILED(g->Open(&sk))) return;
    sk->BeginFigure({1, 0}, D2D1_FIGURE_BEGIN_FILLED);
    sk->AddBezier({{0.85f, -0.32f}, {0.1f, -0.36f}, {-0.55f, -0.08f}});
    sk->AddLine({-1, -0.34f}); sk->AddLine({-0.82f, 0}); sk->AddLine({-1, 0.34f}); sk->AddLine({-0.55f, 0.08f});
    sk->AddBezier({{0.1f, 0.36f}, {0.85f, 0.32f}, {1, 0}});
    sk->EndFigure(D2D1_FIGURE_END_CLOSED); sk->Close();
    ComPtr<ID2D1SolidColorBrush> body, patch;
    Color b = u.th.accent2, pa = u.th.accent;
    dc->CreateSolidColorBrush({b.r, b.g, b.b, alpha}, &body); dc->CreateSolidColorBrush({pa.r, pa.g, pa.b, alpha}, &patch);
    if (!body || !patch) return;
    D2D1_MATRIX_3X2_F old; dc->GetTransform(&old);
    dc->SetTransform(D2D1::Matrix3x2F::Scale(len / 2, len / 2) * D2D1::Matrix3x2F::Rotation(ang * 57.2958f) * D2D1::Matrix3x2F::Translation(x, y) * old);
    dc->FillGeometry(g.Get(), body.Get());
    dc->FillEllipse({{0.25f, -0.05f}, 0.28f, 0.16f}, patch.Get());
    dc->FillEllipse({{-0.3f, 0.05f}, 0.14f, 0.1f}, patch.Get());
    dc->SetTransform(old);
}
}  // namespace

// Koi: hovering the words makes a koi leap out and splash back in, the letters rippling around it. Eye: the title
// blinks now and then and glitches (also when hovered). Flowers, Custom and Motion off: plain text.
// k 0..1: the text decodes out of random characters (1: as it is).
void TitleText(Ui& u, Rect r, const std::wstring& title, Font f, Color c, uint64_t key, float k) {
    int theme = TheApp().s.ui_theme;
    std::wstring text = Ui::Scramble(title, k, (uint32_t)(key >> 7) % 97);
    if (theme == 0 || theme > 2 || u.th.motion == 0 || text.empty()) { u.Text(r, text, f, c); return; }
    struct St { int64_t jump0 = -100000, blink = 0, glitch = 0; float jx = 0, dir = 1; bool hv = false; };
    static std::unordered_map<uint64_t, St> states;
    if (states.size() > 64) states.clear();
    St& st = states[key];
    int64_t now = NowMs();
    std::vector<float> cx = u.CharX(text, f);
    float tw = cx.back(), gh = u.TextHeight(L"Ag", f, 1000), yc = r.y + r.h / 2, a = c.a;
    bool hv = u.Hover({r.x, yc - gh / 2, tw, gh}), enter = hv && !st.hv;
    st.hv = hv;
    if (theme == 1) {
        if (hv && now - st.jump0 > 1600) { st.jump0 = now; st.dir = -st.dir; st.jx = r.x + tw * (st.dir > 0 ? 0.25f : 0.75f); }
        float q = (now - st.jump0) / 650.f, Lw = std::min(70.f, tw * 0.5f), H = gh * 0.9f, land = st.jx + st.dir * Lw, s = q - 1;
        if (s > 0 && s < 1) {   // the splash: letters bob around the landing point, rings spread, drops fly
            for (size_t i = 0; i < text.size(); i++) {
                float d = (r.x + (cx[i] + cx[i + 1]) / 2 - land) / 26;
                float dy = -gh * 0.12f * std::exp(-d * d) * std::sin(s * 9 - std::fabs(d) * 1.4f) * (1 - s);
                u.Text({r.x + cx[i], r.y + dy, cx[i + 1] - cx[i] + 8, r.h}, text.substr(i, 1), f, c);
            }
            ComPtr<ID2D1SolidColorBrush> br; Color w = u.th.accent2;
            u.Dc()->CreateSolidColorBrush({w.r, w.g, w.b, (1 - s) * 0.8f * a}, &br);
            if (br) {
                for (int k = 0; k < 2; k++) { float rx = (5 + 30 * s) * (k ? 0.6f : 1.f); u.Dc()->DrawEllipse({{land, yc + gh * 0.28f}, rx, rx * 0.3f}, br.Get(), 1.f); }
                for (int k = 0; k < 6; k++) u.Dc()->FillEllipse({{land + (k - 2.5f) * 9 * s, yc - ((26 + (k % 3) * 8) * s - 40 * s * s)}, 1.3f, 1.3f}, br.Get());
            }
        } else u.Text(r, text, f, c);
        if (q >= 0 && q < 1)   // in the air, nose along its arc
            Koi(u, st.jx + st.dir * Lw * q, yc - H * 4 * q * (1 - q), std::atan2(-H * 4 * (1 - 2 * q), st.dir * Lw), std::clamp(gh * 0.55f, 10.f, 26.f), a);
        if (q < 2) u.RequestFrame(16);
        return;
    }
    if (!st.blink) st.blink = now + 1500 + (int64_t)(key % 2500);
    if (!st.glitch) st.glitch = now + 3000 + (int64_t)((key >> 5) % 4000);
    if (enter) st.glitch = now;
    float b = (now - st.blink) / 240.f, gl = (now - st.glitch) / 280.f;
    if (b > 1) { st.blink = now + 3800 + (now * 7 + (int64_t)(key % 9973)) % 4200; b = -1; }
    if (gl > 1) { st.glitch = now + 2600 + (now * 13 + (int64_t)(key % 9973)) % 5200; gl = -1; }
    if (!g_active) b = gl = -1;   // still while another app is in front
    float open = b >= 0 ? 1 - std::sin(b * 3.14159f) : 1;
    Rect band{r.x - 6, yc - gh / 2 * open, tw + 12, gh * open};
    if (open < 0.999f) u.PushClip(band);
    if (gl >= 0) {   // colour-split copies, then a few bands sliced off and shifted
        uint32_t h = (uint32_t)(now / 40) * 2654435761u;
        u.Text({r.x - 2, r.y, r.w, r.h}, text, f, Alpha(u.th.accent, 0.75f * a));
        u.Text({r.x + 2, r.y, r.w, r.h}, text, f, Alpha(u.th.accent2, 0.45f * a));
        u.Text(r, text, f, c);
        for (int k = 0; k < 3; k++) {
            float sy = yc - gh / 2 + (float)((h >> (k * 5)) % 100) / 100.f * gh, sh = 2.f + (h >> (k * 3 + 1)) % 6;
            float dx = (float)((int)((h >> (k * 4)) % 15) - 7);
            u.PushClip({r.x - 10, sy, tw + 20, sh});
            u.Fill({r.x - 10, sy, tw + 20, sh}, u.th.bg);
            u.Text({r.x + dx, r.y, r.w, r.h}, text, f, c);
            u.PopClip();
        }
    } else u.Text(r, text, f, c);
    if (open < 0.999f) {   // the lids
        u.PopClip();
        u.Line(band.x, band.y, band.R(), band.y, Alpha(u.th.accent, 0.8f * a));
        u.Line(band.x, band.B(), band.R(), band.B(), Alpha(u.th.accent, 0.8f * a));
    }
    u.RequestFrame(b >= 0 || gl >= 0 ? 16 : (int)std::max<int64_t>(16, std::min(st.blink, st.glitch) - now));
}

// Page title: decodes out of random characters as the page comes in, with its number in the accent colour beside it
// and a short accent rule growing under it.
void Header(Ui& u, Rect r, const std::wstring& title, const std::wstring& sub) {
    float k = u.th.motion ? std::clamp((NowMs() - g_page_t0) / 450.f, 0.f, 1.f) : 1.f;
    if (k < 1) u.RequestFrame(33);
    TitleText(u, {r.x, r.y - 6, r.w, 46}, title, kTitle, u.th.text, Ui::Id(title.c_str(), 31), k);
    wchar_t idx[8]; swprintf(idx, 8, L"/%02d", (int)g_page + 1);
    u.Text({r.x + u.TextWidth(title, kTitle) + 8, r.y - 1, 48, 16}, idx, kLabel, u.th.accent);
    u.Fill({r.x, r.y + 40, 24 * Ease(k), 2}, u.th.accent);
    if (!sub.empty()) u.Text({r.x, r.y + 44, r.w, 22}, sub, kBody, u.th.sub);
}

// Cards: flat, hairline edge; hovered ones get an accent edge and registration ticks just outside their corners.
Rect Card(Ui& u, Rect r, bool hover) {
    float glass = TheApp().s.bg_picture && !TheApp().s.bg_image.empty() ? 0.72f : 1.f;   // cards let the picture through
    u.Fill(r, Alpha(hover ? Mix(u.th.card, u.th.hover, 0.35f) : u.th.card, glass), 14);
    u.Stroke(r, hover ? Alpha(u.th.accent, 0.55f) : Alpha(u.th.line, 0.85f), 14);
    if (hover) {
        const float L = 7, o = 4;
        Color c = u.th.accent;
        u.Line(r.x - o, r.y - o, r.x - o + L, r.y - o, c); u.Line(r.x - o, r.y - o, r.x - o, r.y - o + L, c);
        u.Line(r.R() + o, r.y - o, r.R() + o - L, r.y - o, c); u.Line(r.R() + o, r.y - o, r.R() + o, r.y - o + L, c);
        u.Line(r.x - o, r.B() + o, r.x - o + L, r.B() + o, c); u.Line(r.x - o, r.B() + o, r.x - o, r.B() + o - L, c);
        u.Line(r.R() + o, r.B() + o, r.R() + o - L, r.B() + o, c); u.Line(r.R() + o, r.B() + o, r.R() + o, r.B() + o - L, c);
    }
    return r;
}

// Section titles are small mono captions with a hairline running to the right edge.
float Section(Ui& u, float x, float y, float w, const std::wstring& title, const std::wstring& sub) {
    std::wstring t = title;
    for (auto& ch : t) ch = (wchar_t)towupper(ch);
    float tw = u.TextWidth(t, kLabel);
    u.Text({x, y + 3, tw + 4, 20}, t, kLabel, u.th.sub);
    u.Line(x + tw + 14, y + 13.5f, x + w, y + 13.5f, u.th.line);
    if (sub.empty()) return y + 34;
    u.Text({x, y + 26, w, 20}, sub, kSmall, u.th.sub);
    return y + 54;
}

Rect Row(Ui& u, float x, float& y, float w, const std::wstring& label, const std::wstring& help, float ctrl_w, float h) {
    float ch = h > 56 ? h - 20 : 36;                          // control height (checkbox grids are taller)
    bool stack = ctrl_w > 60 && w - ctrl_w - 40 < (help.empty() ? 110 : 200);   // no room beside the label: control goes under it
    float text_w = stack ? w - 40 : w - ctrl_w - 56;
    float hh = help.empty() ? 0 : u.TextHeight(help, kSmall, text_w);
    if (stack) {
        u.Text({x + 20, y + 12, text_w, 22}, label, kBody, u.th.text);
        if (!help.empty()) u.Text({x + 20, y + 34, text_w, hh + 2}, help, kSmall, u.th.sub, kLeft, false, true);
        Rect ctrl{x + 20, y + 42 + hh, std::min(ctrl_w, w - 40), ch};
        y = ctrl.B() + 14;
        return ctrl;
    }
    float rh = std::max(h > 0 ? h : 56.f, 22 + hh + 20);
    u.Text({x + 20, y + (help.empty() ? 0 : 12), text_w, help.empty() ? rh : 22}, label, kBody, u.th.text);
    if (!help.empty()) u.Text({x + 20, y + 34, text_w, hh + 2}, help, kSmall, u.th.sub, kLeft, false, true);
    Rect ctrl{x + w - ctrl_w - 20, y + (rh - ch) / 2, ctrl_w, ch};
    y += rh;
    return ctrl;
}

void Divider(Ui& u, float x, float y, float w) { u.Line(x + 20, y, x + w - 20, y, Alpha(u.th.line, 0.7f)); }

Rect BeginScroll(Ui& u, uint64_t id, Rect area) {
    auto& st = g_scroll[id];
    float max_off = std::max(0.f, st.second - area.B() + 24);  // st.second = bottom of the content, in page coordinates
    if (u.Hover(area) && u.wheel != 0) { st.first -= u.wheel * 72; }
    st.first = std::clamp(st.first, 0.f, max_off);
    float off = u.Anim(Ui::Id(id, 1), st.first, 20);
    u.PushClip(area);
    u.PushOffset(0, -off);
    return {area.x, area.y, area.w, area.h};
}

void EndScroll(Ui& u, uint64_t id, float content_bottom) {
    u.PopOffset();
    u.PopClip();
    g_scroll[id].second = content_bottom;
}

void ScrollTo(uint64_t id, float y) { g_scroll[id].first = y; }

void Pill(Ui& u, Rect r, const std::wstring& text, Color c) {
    u.Fill(r, Alpha(Mix(Hex(0x000000), c, 0.14f), 0.78f), 4);
    u.Text(r, text, kLabel, c, kCenter);
}

void Spark(Ui& u, Rect r, const std::vector<float>& v, Color c, float max_v) {
    if (v.size() < 2) return;
    float mx = max_v > 0 ? max_v : *std::max_element(v.begin(), v.end());
    if (mx <= 0) mx = 1;
    std::vector<D2D1_POINT_2F> pts;
    for (size_t i = 0; i < v.size(); i++)
        pts.push_back({r.x + r.w * i / (v.size() - 1), r.B() - std::min(1.f, v[i] / mx) * (r.h - 2) - 1});
    u.Polyline(pts, c, 1.6f, true, r.B());
}

ID2D1Bitmap* ImageFile(Ui& u, const std::wstring& path) {
    std::wstring key = L"file|" + path;
    auto it = g_thumbs.find(key);
    if (it != g_thumbs.end()) return it->second.Get();
    auto b = u.LoadBitmap(path, 2560);
    g_thumbs[key] = b;
    return b.Get();
}

ID2D1Bitmap* Thumb(Ui& u, const std::wstring& clip) {
    auto it = g_thumbs.find(clip);
    if (it != g_thumbs.end()) return it->second.Get();
    auto miss = g_thumb_miss.find(clip);
    if (miss != g_thumb_miss.end() && NowMs() - miss->second < 1500) return nullptr;
    std::wstring t = Library::Get().ThumbPath(clip);
    if (t.empty()) { g_thumb_miss[clip] = NowMs(); u.RequestFrame(1600); return nullptr; }
    if (g_thumbs.size() > 400) g_thumbs.clear();
    auto b = u.LoadBitmap(t, 0);
    g_thumbs[clip] = b;
    g_thumb_miss.erase(clip);
    return b.Get();
}


ID2D1Bitmap* CatPhoto(Ui& u, int res) { auto& b = g_cats[res == 6]; if (!b) b = u.LoadBitmapRes(res); return b.Get(); }
void DropBitmaps() { g_thumbs.clear(); g_thumb_miss.clear(); g_logo.Reset(); g_cats[0].Reset(); g_cats[1].Reset(); g_bgpic.Reset(); g_bgpic_path.clear(); g_quick = false; FreeSplash(); g_shown_theme = -1; }

bool NeedsRestart(const Settings& o, const Settings& s) {
    return o.fps != s.fps || o.width != s.width || o.height != s.height || o.video_kbps != s.video_kbps || o.keyframe_sec != s.keyframe_sec ||
           o.codec != s.codec || o.encoder != s.encoder || o.rate != s.rate || o.source != s.source || o.monitor != s.monitor || o.window != s.window ||
           o.system_audio != s.system_audio || o.mic != s.mic || o.mic_device != s.mic_device || o.out_device != s.out_device ||
           o.audio_kbps != s.audio_kbps || o.sample_rate != s.sample_rate || o.replay != s.replay || o.seconds != s.seconds ||
           o.long_seconds != s.long_seconds || o.game_track != s.game_track || o.discord_track != s.discord_track ||
           o.noise_suppress != s.noise_suppress || o.echo_cancel != s.echo_cancel;
}

void Commit(Ctx& c) {
    // Mid-drag: keep the draft, save on release. (Sliders that waited for the release themselves lost the dragged value:
    // the draft was reset before they looked. The others rewrote the settings file at every step.)
    if (c.u.active) { g_held = true; c.u.RequestFrame(); return; }
    if (NeedsRestart(c.a.s, c.d)) { g_pending = true; return; }
    c.a.Apply(c.d);
}

void BeginKeyCapture(const std::wstring& action) {
    g_capture = action; g_captured_ready = false;
    TheApp().HotkeysPause();   // otherwise pressing an existing hotkey would trigger it instead of being captured
}
bool KeyCaptureActive(const std::wstring& action) { return g_capture == action; }
bool TakeCapturedKey(const std::wstring& action, std::wstring* combo) {
    if (g_capture != action || !g_captured_ready) return false;
    *combo = g_captured; g_capture.clear(); g_captured_ready = false;
    return true;
}

void ShowInFolder(const std::wstring& path) {
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (SUCCEEDED(SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr))) { SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0); CoTaskMemFree(pidl); }
}
void OpenWithShell(const std::wstring& path) { Library::Get().SetOpened(path); ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL); }

std::wstring PickFolder(HWND owner, const std::wstring& title, const std::wstring& start) {
    ComPtr<IFileOpenDialog> d; std::wstring out;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return out;
    DWORD o; d->GetOptions(&o); d->SetOptions(o | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    d->SetTitle(title.c_str());
    ComPtr<IShellItem> si;
    if (!start.empty() && SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&si)))) d->SetFolder(si.Get());
    if (SUCCEEDED(d->Show(owner ? owner : g_wnd))) {
        ComPtr<IShellItem> r; PWSTR p = nullptr;
        if (SUCCEEDED(d->GetResult(&r)) && SUCCEEDED(r->GetDisplayName(SIGDN_FILESYSPATH, &p))) { out = p; CoTaskMemFree(p); }
    }
    return out;
}

std::vector<std::wstring> PickFiles(HWND owner, bool multi, const wchar_t* name, const wchar_t* spec) {
    ComPtr<IFileOpenDialog> d; std::vector<std::wstring> out;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return out;
    DWORD o; d->GetOptions(&o); d->SetOptions(o | FOS_FORCEFILESYSTEM | (multi ? FOS_ALLOWMULTISELECT : 0));
    COMDLG_FILTERSPEC f[2] = {{name, spec}, {L"All files", L"*.*"}};
    d->SetFileTypes(2, f);
    if (SUCCEEDED(d->Show(owner ? owner : g_wnd))) {
        ComPtr<IShellItemArray> arr; DWORD n = 0;
        if (SUCCEEDED(d->GetResults(&arr)) && SUCCEEDED(arr->GetCount(&n)))
            for (DWORD i = 0; i < n; i++) {
                ComPtr<IShellItem> it; PWSTR p = nullptr;
                if (SUCCEEDED(arr->GetItemAt(i, &it)) && SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) { out.push_back(p); CoTaskMemFree(p); }
            }
    }
    return out;
}

std::wstring PickSaveFile(HWND owner, const std::wstring& suggested, const wchar_t* name, const wchar_t* spec) {
    ComPtr<IFileSaveDialog> d; std::wstring out;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return out;
    COMDLG_FILTERSPEC f[1] = {{name, spec}};
    d->SetFileTypes(1, f);
    size_t slash = suggested.find_last_of(L'\\');
    if (slash != std::wstring::npos) {
        ComPtr<IShellItem> folder;
        if (SUCCEEDED(SHCreateItemFromParsingName(suggested.substr(0, slash).c_str(), nullptr, IID_PPV_ARGS(&folder)))) d->SetFolder(folder.Get());
        d->SetFileName(suggested.substr(slash + 1).c_str());
    } else d->SetFileName(suggested.c_str());
    std::wstring ext = spec; if (ext.rfind(L"*.", 0) == 0) d->SetDefaultExtension(ext.substr(2).c_str());
    if (SUCCEEDED(d->Show(owner ? owner : g_wnd))) {
        ComPtr<IShellItem> r; PWSTR p = nullptr;
        if (SUCCEEDED(d->GetResult(&r)) && SUCCEEDED(r->GetDisplayName(SIGDN_FILESYSPATH, &p))) { out = p; CoTaskMemFree(p); }
    }
    return out;
}

// Drag clips out of TAO into Discord, a chat, a browser upload box, or a folder (same data Explorer provides).
void DragFilesOut(const std::vector<std::wstring>& paths) {
    if (paths.empty()) return;
    std::vector<PIDLIST_ABSOLUTE> ids;
    for (auto& p : paths) { PIDLIST_ABSOLUTE id = nullptr; if (SUCCEEDED(SHParseDisplayName(p.c_str(), nullptr, &id, 0, nullptr))) ids.push_back(id); }
    ComPtr<IShellItemArray> arr; ComPtr<IDataObject> data;
    if (!ids.empty() && SUCCEEDED(SHCreateShellItemArrayFromIDLists((UINT)ids.size(), (LPCITEMIDLIST*)ids.data(), &arr)) &&
        SUCCEEDED(arr->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data)))) {
        auto* src = new DropSource();
        DWORD effect = 0;
        g_ui.down = false;
        DoDragDrop(data.Get(), src, DROPEFFECT_COPY | DROPEFFECT_LINK, &effect);
        src->Release();
    }
    for (auto id : ids) CoTaskMemFree(id);
}

std::wstring DateText(int64_t ft) {
    FILETIME f{(DWORD)ft, (DWORD)(ft >> 32)}, lf; SYSTEMTIME t, now;
    FileTimeToLocalFileTime(&f, &lf); FileTimeToSystemTime(&lf, &t); GetLocalTime(&now);
    static const wchar_t* mon[] = {L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun", L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec"};
    wchar_t b[64];
    FILETIME nf; SystemTimeToFileTime(&now, &nf);
    int64_t days = ((((int64_t)nf.dwHighDateTime << 32) | nf.dwLowDateTime) - (((int64_t)lf.dwHighDateTime << 32) | lf.dwLowDateTime)) / 864000000000LL;
    if (t.wYear == now.wYear && t.wMonth == now.wMonth && t.wDay == now.wDay) swprintf(b, 64, L"Today %02d:%02d", t.wHour, t.wMinute);
    else if (days <= 1 && t.wDay != now.wDay) swprintf(b, 64, L"Yesterday %02d:%02d", t.wHour, t.wMinute);
    else if (t.wYear == now.wYear) swprintf(b, 64, L"%ls %d, %02d:%02d", mon[(t.wMonth + 11) % 12], t.wDay, t.wHour, t.wMinute);
    else swprintf(b, 64, L"%ls %d, %d", mon[(t.wMonth + 11) % 12], t.wDay, t.wYear);
    return b;
}
}  // namespace page

// --uishots <dir> <clip> mem: uses the window the way a person does and logs the most memory each step took, and how many video
// frames were shown. On the test display behind everything, never in front (a game may be running). Records nothing.
static void MemoryTour(const std::wstring& clip) {
    RECT mr{}; DisplayRect(TheApp().s.monitor, &mr);
    g_wnd = CreateWindowExW(WS_EX_NOACTIVATE, L"TAO.window", L"tone deaf", WS_OVERLAPPEDWINDOW, mr.left + 40, mr.top + 40, 1320, 840, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    float k = GetDpiForWindow(g_wnd) / 96.f;   // as large as the real window
    SetWindowPos(g_wnd, HWND_BOTTOM, 0, 0, (int)(1320 * k), (int)(840 * k), SWP_NOMOVE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (!g_ui.Init(g_wnd)) { Log("uishots: UI init failed"); return; }
    g_opened_ms = NowMs();   // with the startup animation
    g_draft = TheApp().s;
    Library::Get().Rescan();
    size_t worst = 0;
    auto step = [&](const wchar_t* name, double secs) {
        size_t top = 0; int f0 = Player::frames;
        for (int64_t end = NowMs() + (int64_t)(secs * 1000); NowMs() < end; Sleep(15)) {
            MSG msg; while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
            if (g_wnd) { g_active = true; Render(); }
            PROCESS_MEMORY_COUNTERS_EX pm{}; GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pm, sizeof pm);
            top = std::max(top, (size_t)pm.PrivateUsage);
        }
        LogMem(name);
        Log("tour %-16ls most %4.0f MB, %d video frames", name, top / 1048576.0, Player::frames - f0);
        worst = std::max(worst, top);
    };
    g_page = page::kHome; step(L"startup", kSplashMs / 1000.0); step(L"home", 1);
    for (page::Page p : {page::kClips, page::kGames, page::kSettings, page::kPerf}) { page::Go(p); step(L"looking around", 0.7); }
    g_page = page::kEditor; page::EditorOpen(clip); step(L"editor opened", 3);
    g_ui.keys = {VK_SPACE}; step(L"editor playing", 3);
    page::Go(page::kHome); step(L"home again", 2);
    page::PreviewOpen(clip); step(L"preview playing", 3);
    page::PreviewClose(); step(L"preview closed", 2);
    page::Go(page::kEditor); step(L"back in editor", 2);
    DestroyWindow(g_wnd); step(L"window closed", 0.5);
    bool played = Player::frames > 100;   // a clip that didn't play proves nothing
    Log("tour %s: the most was %.0f MB (limit 300)%s", played && worst < 300 * 1048576ull ? "PASS" : "FAIL", worst / 1048576.0, played ? "" : ", but the clip didn't play");
}

// Test mode (TAO.exe --uishots <dir>): renders every page in a window that is never shown and saves PNGs, so the UI
// can be checked without putting windows on anyone's screen.
// only: just the pictures whose name starts with this. theme >= 0: every page in that ASCII theme, without the tests.
void RenderPageShots(const std::wstring& dir, const std::wstring& clip, const std::wstring& only, int theme) {
    auto mem = LogMem;
    mem(L"recorder only");
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof wc}; wc.style = CS_DBLCLKS; wc.lpfnWndProc = WndProc; wc.hInstance = inst; wc.lpszClassName = L"TAO.window";
    RegisterClassExW(&wc);
    if (only == L"mem" && !clip.empty()) { MemoryTour(clip); return; }
    RECT mr{};   // on the recorded display, like a real window on the screen being recorded (same GPU)
    DisplayRect(TheApp().s.monitor, &mr);
    g_wnd = CreateWindowExW(0, L"TAO.window", L"tone deaf", WS_OVERLAPPEDWINDOW, mr.left, mr.top, 1320, 860, nullptr, nullptr, inst, nullptr);
    if (!g_ui.Init(g_wnd)) { Log("uishots: UI init failed"); return; }
    if (theme >= 0) TheApp().s.ui_theme = theme;   // in memory only
    g_draft = TheApp().s;
    Library::Get().Rescan();
    auto shoot = [&](const std::wstring& name, int frames) {
        if (name.rfind(only, 0) != 0) return;
        for (int i = 0; i < frames; i++) {   // a few frames: thumbnails/waveforms/decoded video arrive, animations settle
            MSG msg; while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
            if (i == frames - 1) g_ui.capture_next = true;
            Render();
            Sleep(120);
        }
        if (!g_ui.captured.empty()) {
            SaveImage(dir + L"\\" + name + L".png", g_ui.captured.data(), g_ui.captured_w, g_ui.captured_h, g_ui.captured_w * 4, false);
            g_ui.captured.clear();
        }
        mem(name);
    };
    {   // first run: the window opens before the first performance sample exists (crashed in 0.1.0)
        auto saved = std::move(TheApp().perf); TheApp().perf.clear();
        g_page = page::kHome; shoot(L"home_no_samples", 3);
        TheApp().perf = std::move(saved);
    }
    for (int p = 0; p < page::kPageCount; p++) {
        g_page = (page::Page)p;
        if (p == page::kEditor && !clip.empty()) page::EditorOpen(clip);
        shoot(L"page" + std::to_wstring(p) + L"_" + page::Nav()[p].key, p == page::kEditor ? 90 : 12);
        if (p == page::kEditor && !clip.empty())
            for (int t = 1; t < 5; t++) { page::EditorSetTab(t); shoot(L"editor_tab" + std::to_wstring(t), 6); }
        if (p == page::kSettings)
            for (int t = 1; t < page::kSettingsTabs; t++) { page::SettingsTab(t); shoot(L"settings_tab" + std::to_wstring(t), 8); }
        if (p == page::kSettings) page::SettingsTab(0);
    }
    if (theme < 0 && only.empty()) {   // a save-on-Enter box keeps what's typed and saves it on Enter (0.1.19 lost every key, so friends' IDs never saved)
        page::SettingsOwnerPreview(true);   // the "get" button row is the owner's only
        Settings keep = TheApp().s; g_draft = keep;
        g_page = page::kSettings; page::SettingsTab(9);
        g_ui.FocusEnd(Ui::Id(L"dc-url")); g_ui.chars = L"123"; shoot(L"textbox_typed", 1);   // the "get" button link
        bool waited = g_draft.discord_url == keep.discord_url;   // nothing saved before Enter
        g_ui.keys = {VK_RETURN}; shoot(L"textbox_saved", 1);
        Log("uishots: text box %s", waited && g_draft.discord_url == keep.discord_url + L"123" ? "kept the typing and saved it on Enter" : "FAILED to keep the typing");
        TheApp().Apply(keep); g_draft = keep; page::SettingsTab(0); page::SettingsOwnerPreview(false);
    }
    if (theme < 0 && only.empty()) {   // dragging a slider: the value follows, and is saved once it's let go (in 0.3.2 this one snapped back)
        Settings keep = TheApp().s; TheApp().s.clip_sound_vol = 70; g_draft = TheApp().s;
        g_page = page::kSettings; page::SettingsTab(1);
        g_ui.mx = g_ui.my = 0; g_ui.down = true; g_ui.active = Ui::Id(L"a-csvol"); shoot(L"slider_held", 2);
        bool held = g_draft.clip_sound_vol == 0 && TheApp().s.clip_sound_vol == 70;
        g_ui.down = false; g_ui.mx = g_ui.my = -1; shoot(L"slider_released", 2);
        Log("uishots: slider %s", held && TheApp().s.clip_sound_vol == 0 && !g_held ? "follows the drag and saves on release" : "FAILED to follow the drag or save");
        TheApp().Apply(keep); g_draft = keep; page::SettingsTab(0);
    }
    if (theme < 0 && (only.empty() || only == L"storage")) {   // clicks through "New folder..." and an auto-delete rule, on this copy's own clips folder
        Library& L = Library::Get();
        Settings keep = TheApp().s;
        g_ui.test_dpi = 96; g_ui.Resize();   // the same places on every display
        auto tap = [&](float tx, float ty, const wchar_t* name) {
            g_ui.mx = tx; g_ui.my = ty; g_ui.pressed = g_ui.down = true; shoot(L"storage_tap", 1);
            g_ui.down = false; shoot(name, 4);
        };
        auto exists = [](const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; };
        std::wstring dir = keep.out_dir + L"\\", folder = dir + L"0 uishots", old = dir + L"uishots old.mp4";
        g_page = page::kClips; shoot(L"storage_clips", 4);
        tap(175, 191, L"storage_folder_list"); tap(175, 266, L"storage_folder_new");   // "New folder..." (the copy has no folders yet)
        g_ui.chars = L"0 uishots"; shoot(L"storage_folder_typed", 1); tap(490, 445, L"storage_folder_named");   // its safe box
        g_ui.keys = {VK_RETURN}; shoot(L"storage_folder_made", 4);
        bool made = exists(folder) && L.FolderSafe(L"0 uishots");
        tap(175, 191, L"storage_folder_list2"); tap(175, 266, L"storage_folder_open");
        DeleteFileW((folder + L"\\.tone-deaf-safe").c_str()); RemoveDirectoryW(folder.c_str());
        Log("uishots: folders %s", made ? "PASS" : "FAIL: New folder didn't make a safe folder");
        // a clip from 60 days ago, and "older than 1 month": asks; Esc keeps it, Enter deletes it
        HANDLE h = CreateFileW(old.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
        FILETIME ft; GetSystemTimeAsFileTime(&ft);
        int64_t t = (((int64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime) - 60 * 864000000000LL;
        ft = {(DWORD)t, (DWORD)(t >> 32)}; SetFileTime(h, nullptr, nullptr, &ft); CloseHandle(h);
        L.Import({old});
        Settings& st = TheApp().s;
        st.cleanup = true; st.cleanup_days = st.cleanup_unopened = 0; st.cleanup_gb = 175; g_draft = st;
        size_t before = L.All().size();
        g_page = page::kSettings; page::SettingsTab(4); shoot(L"storage_rules", 6);
        tap(1150, 675, L"storage_ages"); tap(1150, 505, L"storage_confirm");
        bool asked = g_ui.ModalOpen() && exists(old);
        g_ui.keys = {VK_ESCAPE}; shoot(L"storage_cancelled", 3);
        bool kept = exists(old) && !TheApp().s.cleanup_days;
        tap(1150, 675, L"storage_ages2"); tap(1150, 505, L"storage_confirm2");
        g_ui.keys = {VK_RETURN}; shoot(L"storage_deleted", 4);
        bool gone = !exists(old) && TheApp().s.cleanup_days == 30 && L.All().size() == before - 1;
        Log("uishots: auto-delete %s (asked %d, Esc kept it %d, Enter deleted only it %d)", asked && kept && gone ? "PASS" : "FAIL", asked, kept, gone);
        DeleteFileW(old.c_str());
        g_ui.mx = g_ui.my = -1;
        TheApp().Apply(keep); g_draft = keep; page::SettingsTab(0);
        g_ui.test_dpi = 0; g_ui.Resize();
    }
    {   // the clip bot section, as only the owner's PC shows it
        g_page = page::kSettings; page::SettingsTab(9); page::SettingsOwnerPreview(true);
        SetWindowPos(g_wnd, nullptr, 0, 0, 1320, 1900, SWP_NOMOVE | SWP_NOZORDER);   // the whole section
        shoot(L"settings_discord_owner", 6);
        SetWindowPos(g_wnd, nullptr, 0, 0, 1320, 860, SWP_NOMOVE | SWP_NOZORDER);
        page::SettingsOwnerPreview(false); page::SettingsTab(0);
    }
    {   // Overlay tab with the keyboard + mouse in clips card switched on (it sits below the first screen: render tall)
        InputStyle saved = TheApp().s.input; TheApp().s.input.keys = TheApp().s.input.mouse = true;   // the page follows the live settings
        SetWindowPos(g_wnd, nullptr, 0, 0, 1320, 1900, SWP_NOMOVE | SWP_NOZORDER);
        g_page = page::kSettings; page::SettingsTab(5); shoot(L"settings_overlay_input", 8);
        g_ui.mx = 1150; g_ui.my = 560;   // the colour picker
        page::ColorPickerOpen(g_ui, &TheApp().s.input.press); shoot(L"color_picker", 4); page::ColorPickerClose(g_ui);
        SetWindowPos(g_wnd, nullptr, 0, 0, 1320, 860, SWP_NOMOVE | SWP_NOZORDER);
        TheApp().s.input = saved; page::SettingsTab(0);
    }
    for (float dpi : {96.f, 144.f, 192.f}) {   // titles, short to long, at three display scales
        g_ui.test_dpi = dpi; g_ui.Resize();
        g_test_page = [](Ui& u) {
            float y = 70;
            for (auto t : {L"Go", L"Audio", L"Overlay", L"Appearance", L"Clips & storage", L"Every setting for this one game"}) {
                page::TitleText(u, {130, y, 560, 46}, t, kTitle, u.th.text, Ui::Id(t, 5)); y += 84;
                if (u.Dpi() > 150 && y > 300) break;
            }
            if (u.Dpi() < 150) { page::TitleText(u, {620, 90, 560, 78}, L"Listening.", kDisplay, u.th.text, Ui::Id(L"t1")); page::TitleText(u, {620, 240, 600, 78}, L"Rolling 12:04", kDisplay, u.th.text, Ui::Id(L"t2")); }
        };
        shoot(L"titles_" + std::to_wstring((int)dpi), 2);
        g_ui.test_dpi = 0; g_ui.Resize(); g_test_page = nullptr;
    }
    g_page = page::kSettings; page::SettingsTab(5); g_page_t0 = 0;
    g_ui.mx = 45; for (int f = 0; f < 4; f++) { g_ui.my = 94.f + 50 * f; shoot(L"icon_hover_" + std::to_wstring(f), 4); }   // each sidebar icon pointed at
    g_ui.mx = g_ui.my = -1;
    page::SettingsTab(0);
    g_page = page::kHome; g_opened_ms = NowMs() - 2900; shoot(L"splash", 2); g_opened_ms = 0;   // the startup screen, bouquet in bloom and the name decoded
    for (int t = 1; t <= 2 && theme < 0; t++) {   // the koi and eye themes: their splash and Home
        int was = TheApp().s.ui_theme; TheApp().s.ui_theme = t; g_shown_theme = t; g_logo.Reset(); FreeSplash();
        g_opened_ms = NowMs() - 2900; shoot(L"splash_theme" + std::to_wstring(t), 2); g_opened_ms = 0;
        shoot(L"home_theme" + std::to_wstring(t), 6);
        TheApp().s.ui_theme = was; g_shown_theme = was; g_logo.Reset(); FreeSplash();
    }
    g_quick = true; shoot(L"quick_panel", 8); g_quick = false;   // the recorder panel under the status pill
    {   // cat variants (previews for the user to pick from)
        Settings& st = TheApp().s; int ts = st.top_style, hc = st.home_cat;
        st.top_style = 1; st.home_cat = 1; shoot(L"preview_cat_top_and_card", 6);
        st.top_style = 2; st.home_cat = 2; shoot(L"preview_bar_and_peek", 6);
        st.top_style = ts; st.home_cat = hc;
    }
    PopupMenuImage({{11, L"Rename", icon::Rename}, {13, L"Delete", icon::Delete, L"Del", false, true}, {1, L"Edit", icon::Edit},
                    {5, L"Move to folder...", icon::MoveTo}, {3, L"Show in folder", icon::Folder}, {4, L"Copy", icon::Copy, L"Ctrl+C"}}, dir + L"\\menu_clip.png");
    PopupMenuImage({{100, L"Best of", icon::Shield}, {101, L"Funny", icon::Folder}, {0, L"", 0, L"", true}, {1, L"New folder...", icon::Add}, {2, L"Out of its folder", icon::Back}}, dir + L"\\menu_move.png");
    PopupMenuImage({{1, L"Open tone deaf", 0xE80F}, {0, L"", 0, L"", true}, {2, L"Save last 30 s", 0xE74E, L"Alt+F11"}, {3, L"Start recording", 0xE7C8, L"Ctrl+Alt+F9"},
                    {4, L"Take screenshot", 0xE722, L"Alt+F8"}, {5, L"Open clips folder", 0xE8B7}, {0, L"", 0, L"", true}, {6, L"Exit tone deaf", 0xE7E8}}, dir + L"\\menu_tray.png");
    if (!clip.empty()) { page::PreviewOpen(clip); shoot(L"clip_preview", 20); page::PreviewClose(); }
    // hover sidebar, opened (mouse over the rail) on the Home page
    App& a = TheApp(); bool was = a.s.sidebar_hover;
    a.s.sidebar_hover = true; g_page = page::kHome; g_ui.mx = 30; g_ui.my = 300;
    shoot(L"sidebar_hover_open", 14);
    g_ui.mx = g_ui.my = -1; shoot(L"sidebar_hover_closed", 14);
    a.s.sidebar_hover = was;
    page::EditorRelease();
    mem(L"editor released");
    DestroyWindow(g_wnd);
    mem(L"window closed");
    for (int k = 1; k <= 2 && !clip.empty() && theme < 0 && only.empty(); k++) {   // reopen: memory that grows each time is a leak, not a one-time cost
        g_wnd = CreateWindowExW(0, L"TAO.window", L"tone deaf", WS_OVERLAPPEDWINDOW, mr.left, mr.top, 1320, 860, nullptr, nullptr, inst, nullptr);
        if (!g_ui.Init(g_wnd)) break;
        g_page = page::kEditor; page::EditorOpen(clip);
        shoot(L"reopen editor " + std::to_wstring(k), 25);
        DestroyWindow(g_wnd);
        mem(L"closed again " + std::to_wstring(k));
    }
}
