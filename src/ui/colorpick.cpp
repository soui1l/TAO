// Colour picker popover (Settings > Overlay > Keyboard & mouse colours), drawn by tao itself on the top layer:
// saturation/brightness square, hue and opacity sliders, eyedropper (a frozen screenshot of every display), copy,
// hex field, swatches. Clicking outside or Esc closes it. (Windows' ChooseColor dialog re-entered our frame loop.)
#include "pages.h"
#include <windowsx.h>
#include <algorithm>
#include <cmath>

namespace page {
namespace {
struct Picker {
    bool open = false, fresh = false;
    std::wstring* hex = nullptr;
    int* opacity = nullptr;      // 0-100, or none
    float h = 0, s = 0, v = 0, x = 0, y = 0;
    std::wstring text;
} g_pk;

const char kDropperSvg[] = R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24"><path d="M15.2 3.6a2.9 2.9 0 0 1 4.1 4.1l-2.1 2.1 1 1-1.4 1.4-1-1-7.6 7.6-3.6 1.1 1.1-3.6 7.6-7.6-1-1 1.4-1.4 1 1z" fill="none" stroke="#C9CDD8" stroke-width="1.7" stroke-linejoin="round"/></svg>)";
const uint32_t kSwatches[] = {0xFFFFFF, 0x000000, 0x3A3A40, 0xEF4444, 0xF97316, 0xEAB308, 0x22C55E, 0x06B6D4, 0x3B82F6, 0x8B5CF6, 0xEC4899};

uint32_t Parse(const std::wstring& s) { return wcstoul(s.c_str() + (!s.empty() && s[0] == L'#'), nullptr, 16) & 0xFFFFFF; }
std::wstring Format(uint32_t c) { wchar_t b[8]; swprintf(b, 8, L"%06X", c); return b; }
void ToHsv(uint32_t c, float* h, float* s, float* v) {   // keeps the hue for greys, so the square doesn't jump to red
    float r = (c >> 16 & 255) / 255.f, g = (c >> 8 & 255) / 255.f, b = (c & 255) / 255.f;
    float mx = std::max({r, g, b}), d = mx - std::min({r, g, b});
    *v = mx; *s = mx > 0 ? d / mx : 0;
    if (d <= 0) return;
    float hh = mx == r ? std::fmod((g - b) / d + 6, 6.f) : mx == g ? (b - r) / d + 2 : (r - g) / d + 4;
    *h = hh * 60;
}
uint32_t FromHsv(float h, float s, float v) {
    float c = v * s, x = c * (1 - std::fabs(std::fmod(h / 60, 2.f) - 1)), m = v - c, r = 0, g = 0, b = 0;
    switch ((int)(h / 60) % 6) { case 0: r = c; g = x; break; case 1: r = x; g = c; break; case 2: g = c; b = x; break;
                                 case 3: g = x; b = c; break; case 4: r = x; b = c; break; default: r = c; b = x; }
    auto q = [&](float f) { return (uint32_t)std::lround((f + m) * 255); };
    return q(r) << 16 | q(g) << 8 | q(b);
}

// ---- eyedropper: a topmost window showing a screenshot of all displays; click takes a pixel, Esc/right-click cancels
struct Dropper { HWND wnd = nullptr; HDC mem = nullptr; HBITMAP bmp = nullptr, old = nullptr; POINT pt{-100, -100}; COLORREF hover = 0; int result = -2; } g_dr;   // result: -2 idle, -3 picking, -1 cancelled, else 0xRRGGBB
RECT Loupe(POINT p) { return {p.x + 18, p.y + 18, p.x + 62, p.y + 62}; }
LRESULT CALLBACK DropProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        const RECT& u = ps.rcPaint;
        BitBlt(dc, u.left, u.top, u.right - u.left, u.bottom - u.top, g_dr.mem, u.left, u.top, SRCCOPY);
        RECT r = Loupe(g_dr.pt);
        HBRUSH wb = CreateSolidBrush(RGB(255, 255, 255)), cb = CreateSolidBrush(g_dr.hover);
        FillRect(dc, &r, wb); InflateRect(&r, -3, -3); FillRect(dc, &r, cb);
        DeleteObject(wb); DeleteObject(cb);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        RECT a = Loupe(g_dr.pt);
        g_dr.pt = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        g_dr.hover = GetPixel(g_dr.mem, g_dr.pt.x, g_dr.pt.y);
        RECT b = Loupe(g_dr.pt);
        InvalidateRect(h, &a, FALSE); InvalidateRect(h, &b, FALSE);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        COLORREF c = GetPixel(g_dr.mem, GET_X_LPARAM(l), GET_Y_LPARAM(l));
        g_dr.result = GetRValue(c) << 16 | GetGValue(c) << 8 | GetBValue(c);
        DestroyWindow(h);
        return 0;
    }
    case WM_RBUTTONDOWN: g_dr.result = -1; DestroyWindow(h); return 0;
    case WM_KEYDOWN: if (w == VK_ESCAPE) { g_dr.result = -1; DestroyWindow(h); } return 0;
    case WM_SETCURSOR: SetCursor(LoadCursorW(nullptr, IDC_CROSS)); return TRUE;
    case WM_DESTROY:
        SelectObject(g_dr.mem, g_dr.old); DeleteObject(g_dr.bmp); DeleteDC(g_dr.mem);
        g_dr.mem = nullptr; g_dr.wnd = nullptr;
        if (g_dr.result == -3) g_dr.result = -1;
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
void StartDropper() {
    if (g_dr.wnd) return;
    int x0 = GetSystemMetrics(SM_XVIRTUALSCREEN), y0 = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int w = GetSystemMetrics(SM_CXVIRTUALSCREEN), h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    HDC sdc = GetDC(nullptr);
    g_dr.mem = CreateCompatibleDC(sdc);
    g_dr.bmp = CreateCompatibleBitmap(sdc, w, h);
    g_dr.old = (HBITMAP)SelectObject(g_dr.mem, g_dr.bmp);
    BitBlt(g_dr.mem, 0, 0, w, h, sdc, x0, y0, SRCCOPY | CAPTUREBLT);
    ReleaseDC(nullptr, sdc);
    static bool registered = false;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!registered) { WNDCLASSW wc{}; wc.lpfnWndProc = DropProc; wc.hInstance = inst; wc.lpszClassName = L"TAO.dropper"; RegisterClassW(&wc); registered = true; }
    g_dr.result = -3; g_dr.pt = {-100, -100};
    g_dr.wnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"TAO.dropper", L"", WS_POPUP, x0, y0, w, h, nullptr, nullptr, inst, nullptr);
    ShowWindow(g_dr.wnd, SW_SHOW);
    SetForegroundWindow(g_dr.wnd);
    SetFocus(g_dr.wnd);
}

}  // namespace

void CopyText(HWND owner, const std::wstring& s) {
    if (!OpenClipboard(owner)) return;
    EmptyClipboard();
    if (HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * sizeof(wchar_t))) {
        memcpy(GlobalLock(g), s.c_str(), (s.size() + 1) * sizeof(wchar_t)); GlobalUnlock(g);
        if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
    }
    CloseClipboard();
}

void ColorPickerOpen(Ui& u, std::wstring* hex, int* opacity) {
    g_pk.open = g_pk.fresh = true;
    g_pk.hex = hex; g_pk.opacity = opacity;
    ToHsv(Parse(*hex), &g_pk.h, &g_pk.s, &g_pk.v);
    g_pk.x = u.mx - 300; g_pk.y = u.my + 22;
    u.top_layer = 2; u.focus = 0;
}
void ColorPickerClose(Ui& u) {
    if (!g_pk.open) return;
    g_pk.open = false;
    if (g_dr.wnd) DestroyWindow(g_dr.wnd);
    u.top_layer = 0; u.focus = 0;
}

bool ColorPicker(Ui& u) {
    if (!g_pk.open) return false;
    bool changed = false;
    uint32_t set = 0xFFFFFFFF;                      // a whole new colour (eyedropper, hex, swatch)
    if (g_dr.result >= 0) { set = (uint32_t)g_dr.result; g_dr.result = -2; }
    else if (g_dr.result == -1) g_dr.result = -2;
    if (g_dr.result == -3) u.RequestFrame(50);     // picking on screen: look for the result

    const float W = 340, pad = 16, sqh = 150, iw = W - 2 * pad;
    float H = pad + sqh + 16 + 20 + (g_pk.opacity ? 26 : 0) + 18 + 40 + 14 + 24 + pad;
    if (g_pk.y + H > u.Height() - 8) g_pk.y = std::max(56.f, g_pk.y - H - 44);   // no room below the click: open above it
    Rect p{std::clamp(g_pk.x, 8.f, std::max(8.f, u.Width() - W - 8)), g_pk.y, W, H};
    int layer = u.layer;
    u.layer = 2;
    u.Fill(p, Hex(0x17171A), 18);
    u.Stroke(p, u.th.line, 18, 1);
    float x = p.x + pad, y = p.y + pad;
    auto drag = [&](uint64_t id, Rect r) {
        bool hv = u.Hover(r);
        if (hv) u.hand = true;
        if (hv && u.pressed) u.active = id;
        return u.active == id && u.down;
    };

    // saturation (left -> right) x brightness (top -> bottom) for the current hue
    Rect sq{x, y, iw, sqh};
    u.Fill(sq, Hex(FromHsv(g_pk.h, 1, 1)), 10);
    u.Gradient(sq, Hex(0xFFFFFF), Hex(0xFFFFFF, 0), 10, false);
    u.Gradient(sq, Hex(0, 0), Hex(0), 10, true);
    if (drag(Ui::Id(L"cp-sq"), sq)) {
        g_pk.s = std::clamp((u.mx - sq.x) / sq.w, 0.f, 1.f); g_pk.v = 1 - std::clamp((u.my - sq.y) / sq.h, 0.f, 1.f);
        changed = true;
    }
    y += sqh + 16;

    // eyedropper | hue | copy
    Rect drop{x, y - 6, 32, 32}, hb{x + 44, y + 4, iw - 88, 12};
    bool dh = u.Hover(drop);
    if (dh) { u.hand = true; u.Fill(drop, u.th.hover, 8); u.Tooltip(L"Pick a colour from the screen"); }
    u.Svg(drop.Inset(6), kDropperSvg);
    if (dh && u.pressed) StartDropper();
    const uint32_t hues[] = {0xFF0000, 0xFFFF00, 0x00FF00, 0x00FFFF, 0x0000FF, 0xFF00FF, 0xFF0000};
    float seg = (hb.w - 12) / 6;
    u.Circle(hb.x + 6, hb.y + 6, 6, Hex(0xFF0000)); u.Circle(hb.R() - 6, hb.y + 6, 6, Hex(0xFF0000));
    for (int i = 0; i < 6; i++) u.Gradient({hb.x + 6 + i * seg - 0.5f, hb.y, seg + 1, hb.h}, Hex(hues[i]), Hex(hues[i + 1]));
    if (drag(Ui::Id(L"cp-hue"), {hb.x - 6, hb.y - 8, hb.w + 12, hb.h + 16})) {
        g_pk.h = std::clamp((u.mx - hb.x) / hb.w, 0.f, 0.9999f) * 360; changed = true;
    }
    float hx = hb.x + g_pk.h / 360 * hb.w;
    u.Circle(hx, hb.y + 6, 9, Hex(FromHsv(g_pk.h, 1, 1))); u.Circle(hx, hb.y + 6, 9, Hex(0xFFFFFF), false, 2.5f);
    if (u.IconButton(Ui::Id(L"cp-copy"), {x + iw - 32, y - 6, 32, 32}, icon::Copy, L"Copy the hex code")) {
        CopyText(u.Hwnd(), L"#" + *g_pk.hex); u.Toast(L"Copied #" + *g_pk.hex);
    }
    y += 20;

    // opacity (only the background has one)
    if (g_pk.opacity) {
        y += 6;
        Rect ab{hb.x, y, hb.w, 12};
        for (float cx = ab.x + 6; cx < ab.R() - 6; cx += 6)
            for (int r = 0; r < 2; r++) u.Fill({cx, ab.y + r * 6.f, std::min(6.f, ab.R() - 6 - cx), 6}, Hex(((int)((cx - ab.x) / 6) + r) % 2 ? 0x3A3A40 : 0x24242A));
        uint32_t c = FromHsv(g_pk.h, g_pk.s, g_pk.v);
        u.Circle(ab.x + 6, ab.y + 6, 6, Hex(0x3A3A40)); u.Circle(ab.R() - 6, ab.y + 6, 6, Hex(c));
        u.Gradient({ab.x + 6, ab.y, ab.w - 12, ab.h}, Hex(c, 0), Hex(c));
        if (drag(Ui::Id(L"cp-a"), {ab.x - 6, ab.y - 8, ab.w + 12, ab.h + 16})) {
            int o = (int)std::lround(std::clamp((u.mx - ab.x) / ab.w, 0.f, 1.f) * 100);
            if (o != *g_pk.opacity) { *g_pk.opacity = o; changed = true; }
        }
        float ax = ab.x + *g_pk.opacity / 100.f * ab.w;
        u.Circle(ax, ab.y + 6, 9, Hex(c)); u.Circle(ax, ab.y + 6, 9, Hex(0xFFFFFF), false, 2.5f);
        y += 20;
    }
    y += 18;

    // HEX | code | opacity %
    Rect row{x, y, iw, 40};
    u.Fill(row, Hex(0x1F1F24), 10);
    u.Stroke(row, u.th.line, 10, 1);
    u.Text({x + 14, y, 44, 40}, L"HEX", kSmallBold, u.th.sub);
    u.Line(x + 60, y + 8, x + 60, y + 32, u.th.line);
    float tw = iw - 68 - (g_pk.opacity ? 82 : 6);
    uint64_t tid = Ui::Id(L"cp-hex");
    if (u.focus != tid) g_pk.text = *g_pk.hex;
    if (u.TextInput(tid, {x + 64, y + 4, tw, 32}, &g_pk.text, L"RRGGBB", true)) {
        std::wstring t = g_pk.text; if (!t.empty() && t[0] == L'#') t.erase(0, 1);
        if (t.size() == 6 && t.find_first_not_of(L"0123456789abcdefABCDEF") == std::wstring::npos) set = Parse(t);
    }
    if (g_pk.opacity) {
        u.Line(row.R() - 78, y + 8, row.R() - 78, y + 32, u.th.line);
        u.Text({row.R() - 74, y, 62, 40}, std::to_wstring(*g_pk.opacity) + L"%", kBody, u.th.text, kRight);
    }
    y += 40 + 14;

    // swatches
    for (int i = 0; i < 11; i++) {
        Rect sw{x + i * (iw + 4) / 11, y, 24, 24};
        bool hv = u.Hover(sw);
        if (hv) u.hand = true;
        u.Fill(sw, Hex(kSwatches[i]), 7);
        u.Stroke(sw, hv ? Hex(0xFFFFFF) : u.th.line, 7, hv ? 2.f : 1.f);
        if (hv && u.pressed) set = kSwatches[i];
    }

    if (set != 0xFFFFFFFF) { ToHsv(set, &g_pk.h, &g_pk.s, &g_pk.v); *g_pk.hex = Format(set); changed = true; }
    else if (changed) *g_pk.hex = Format(FromHsv(g_pk.h, g_pk.s, g_pk.v));
    // the square's handle, last so it sits on top
    float sx = sq.x + g_pk.s * sq.w, sy = sq.y + (1 - g_pk.v) * sq.h;
    u.Circle(sx, sy, 9, Hex(Parse(*g_pk.hex))); u.Circle(sx, sy, 9, Hex(0xFFFFFF), false, 2.5f);

    bool outside = u.pressed && !p.Has(u.mx, u.my) && !g_dr.wnd;
    if ((!g_pk.fresh && outside) || (u.KeyPressed(VK_ESCAPE) && u.focus != tid)) ColorPickerClose(u);
    g_pk.fresh = false;
    u.layer = layer;
    return changed;
}
}  // namespace page
