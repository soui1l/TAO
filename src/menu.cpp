// Black, rounded popup menus (a clip's right-click menu, the tray menu). Windows' own menus can't be made black, so
// this is a small layered window drawn with Direct2D. Modal like TrackPopupMenu(TPM_RETURNCMD): returns the chosen
// item's id, 0 if dismissed (Esc, a click elsewhere). Mouse and keyboard (arrows, Enter, Esc).
#include "app.h"
#include <d2d1.h>
#include <dwrite.h>
#include <windowsx.h>
#include <shellscalingapi.h>

namespace {
constexpr float kPad = 6, kItemH = 36, kSepH = 9, kRadius = 6;
static ULONGLONG g_opened = 0;   // the button-up of the click that opened the menu is not a choice
struct State {
    std::vector<MenuItem> items;
    int hover = -1, result = 0;
    bool open = false;
    float k = 1;       // DPI scale
    int w = 0, h = 0;
    POINT pos{};
};
State g;
ComPtr<ID2D1Factory> g_f;
ComPtr<IDWriteFactory> g_dw;

float Top(int i) { float y = kPad; for (int j = 0; j < i; j++) y += g.items[j].separator ? kSepH : kItemH; return y; }

int Hit(float y) {   // y in DIPs
    for (int i = 0; i < (int)g.items.size(); i++) {
        float t = Top(i), hh = g.items[i].separator ? kSepH : kItemH;
        if (y >= t && y < t + hh) return g.items[i].separator || g.items[i].disabled ? -1 : i;
    }
    return -1;
}

void Step(int dir) {   // keyboard: next selectable item
    int n = (int)g.items.size();
    for (int s = 1; s <= n; s++) {
        int i = ((g.hover < 0 ? (dir > 0 ? -1 : 0) : g.hover) + dir * s + n * 2) % n;
        if (!g.items[i].separator && !g.items[i].disabled) { g.hover = i; return; }
    }
}

void Paint(HWND wnd, const std::wstring* png = nullptr) {   // png: test mode, write the picture instead of showing it
    float k = g.k;
    ComPtr<IDWriteTextFormat> text, icons;
    g_dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 14 * k, L"en-us", &text);
    g_dw->CreateTextFormat(L"Segoe MDL2 Assets", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 15 * k, L"en-us", &icons);
    if (!text || !icons) return;
    text->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); text->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    icons->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); icons->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    HDC screen = GetDC(nullptr), mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{}; bi.bmiHeader = {sizeof(BITMAPINFOHEADER), g.w, -g.h, 1, 32, BI_RGB};
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mem, bmp);
    D2D1_RENDER_TARGET_PROPERTIES rp = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ComPtr<ID2D1DCRenderTarget> rt;
    if (SUCCEEDED(g_f->CreateDCRenderTarget(&rp, &rt))) {
        RECT rc{0, 0, g.w, g.h};
        rt->BindDC(mem, &rc);
        rt->BeginDraw();
        rt->Clear({0, 0, 0, 0});
        ComPtr<ID2D1SolidColorBrush> br; rt->CreateSolidColorBrush({0.039f, 0.043f, 0.051f, 1}, &br);   // tone deaf ink
        D2D1_ROUNDED_RECT box{{0.5f, 0.5f, g.w - 0.5f, g.h - 0.5f}, kRadius * k, kRadius * k};
        rt->FillRoundedRectangle(box, br.Get());
        br->SetColor({1, 1, 1, 0.13f});
        rt->DrawRoundedRectangle(box, br.Get(), 1);
        for (int i = 0; i < (int)g.items.size(); i++) {
            const MenuItem& it = g.items[i];
            float y = Top(i) * k;
            if (it.separator) {
                br->SetColor({1, 1, 1, 0.10f});
                rt->DrawLine({12 * k, y + kSepH * k / 2}, {g.w - 12 * k, y + kSepH * k / 2}, br.Get(), 1);
                continue;
            }
            D2D1_RECT_F row{kPad * k, y, g.w - kPad * k, y + kItemH * k};
            if (i == g.hover) {
                br->SetColor({0.298f, 0.490f, 1.f, 0.22f});   // hover: an accent tint
                rt->FillRoundedRectangle({row, 4 * k, 4 * k}, br.Get());
            }
            D2D1_COLOR_F c = it.disabled ? D2D1_COLOR_F{1, 1, 1, 0.35f} : it.danger ? D2D1_COLOR_F{1.f, 0.353f, 0.306f, 1} : D2D1_COLOR_F{0.925f, 0.918f, 0.894f, 1};
            br->SetColor(c);
            if (it.glyph) rt->DrawText(&it.glyph, 1, icons.Get(), {row.left + 4 * k, y, row.left + 30 * k, y + kItemH * k}, br.Get());
            rt->DrawText(it.text.c_str(), (UINT32)it.text.size(), text.Get(), {row.left + 38 * k, y, row.right - 10 * k, y + kItemH * k}, br.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            if (!it.right.empty()) {
                ComPtr<IDWriteTextLayout> l;
                g_dw->CreateTextLayout(it.right.c_str(), (UINT32)it.right.size(), text.Get(), row.right - row.left - 12 * k, kItemH * k, &l);
                if (l) { l->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING); br->SetColor({1, 1, 1, 0.45f}); rt->DrawTextLayout({row.left, y}, l.Get(), br.Get()); }
            }
        }
        rt->EndDraw();
    }
    if (png) { GdiFlush(); SaveImage(*png, (const uint8_t*)bits, g.w, g.h, g.w * 4, false); }
    POINT src{0, 0}; SIZE sz{g.w, g.h};
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    if (wnd) UpdateLayeredWindow(wnd, screen, &g.pos, &sz, mem, &src, 0, &bf, ULW_ALPHA);
    SelectObject(mem, old); DeleteObject(bmp); DeleteDC(mem); ReleaseDC(nullptr, screen);
}

LRESULT CALLBACK MenuProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_MOUSEMOVE: {
        int i = Hit(GET_Y_LPARAM(l) / g.k);
        if (i != g.hover) { g.hover = i; Paint(h); }
        TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, h, 0}; TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE: if (g.hover >= 0) { g.hover = -1; Paint(h); } return 0;
    case WM_LBUTTONUP: { if (GetTickCount64() - g_opened < 350) return 0; int i = Hit(GET_Y_LPARAM(l) / g.k); if (i >= 0) { g.result = g.items[i].id; g.open = false; } return 0; }
    case WM_RBUTTONUP: { if (GetTickCount64() - g_opened < 350) return 0; int i = Hit(GET_Y_LPARAM(l) / g.k); if (i >= 0) { g.result = g.items[i].id; g.open = false; } return 0; }
    case WM_ACTIVATE: if (LOWORD(w) == WA_INACTIVE) g.open = false; return 0;   // clicked somewhere else
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) g.open = false;
        else if (w == VK_DOWN || w == VK_UP) { Step(w == VK_DOWN ? 1 : -1); Paint(h); }
        else if ((w == VK_RETURN || w == VK_SPACE) && g.hover >= 0) { g.result = g.items[g.hover].id; g.open = false; }
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
}  // namespace

// Sizes the menu for its items and places it at `at`, on screen.
static bool Layout(const std::vector<MenuItem>& items, POINT at) {
    if (!g_f) D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, g_f.GetAddressOf());
    if (!g_dw) DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)g_dw.GetAddressOf());
    if (!g_f || !g_dw || items.empty()) return false;
    g = State{};
    g.items = items;
    HMONITOR mon = MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST);
    UINT dpi = 96, dy; GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dpi, &dy);
    g.k = dpi / 96.f;
    // width: the longest text + its shortcut
    ComPtr<IDWriteTextFormat> f;
    g_dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 14, L"en-us", &f);
    auto width = [&](const std::wstring& s) {
        ComPtr<IDWriteTextLayout> l; DWRITE_TEXT_METRICS tm{};
        if (f && !s.empty() && SUCCEEDED(g_dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f.Get(), 2000, 50, &l))) l->GetMetrics(&tm);
        return tm.widthIncludingTrailingWhitespace;
    };
    float tw = 0, rw = 0;
    for (auto& it : items) { tw = std::max(tw, width(it.text)); rw = std::max(rw, width(it.right)); }
    float wd = std::max(190.f, kPad * 2 + 38 + tw + (rw > 0 ? 28 + rw : 0) + 18);
    g.w = (int)(wd * g.k); g.h = (int)((Top((int)items.size()) + kPad) * g.k);
    MONITORINFO mi{sizeof mi}; GetMonitorInfoW(mon, &mi);
    g.pos = at;   // keep it on the screen: open left/up when there's no room
    if (g.pos.x + g.w > mi.rcWork.right) g.pos.x = std::max(mi.rcWork.left, (LONG)(at.x - g.w));
    if (g.pos.y + g.h > mi.rcWork.bottom) g.pos.y = std::max(mi.rcWork.top, (LONG)(at.y - g.h));
    return true;
}

void PopupMenuImage(const std::vector<MenuItem>& items, const std::wstring& png) { if (Layout(items, {0, 0})) Paint(nullptr, &png); }

int PopupMenu(const std::vector<MenuItem>& items, POINT at) {
    if (!Layout(items, at)) return 0;
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc{}; wc.lpfnWndProc = MenuProc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"TAO.menu"; wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassW(&wc);
        reg = true;
    }
    HWND wnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"TAO.menu", L"", WS_POPUP, g.pos.x, g.pos.y, g.w, g.h,
                               nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!wnd) return 0;
    Paint(wnd);
    g.open = true; g_opened = GetTickCount64();
    ShowWindow(wnd, SW_SHOW);
    SetForegroundWindow(wnd);
    MSG msg{};
    bool quit = false;
    while (g.open) {
        if (GetMessageW(&msg, nullptr, 0, 0) <= 0) { quit = true; break; }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    DestroyWindow(wnd);
    if (quit) PostQuitMessage((int)msg.wParam);   // hand a quit that arrived meanwhile back to the main loop
    return g.result;
}
