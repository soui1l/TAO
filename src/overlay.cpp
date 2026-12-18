// In-game overlay: a small always-on-top, click-through layered window in a corner of the recorded display.
// Excluded from capture (WDA_EXCLUDEFROMCAPTURE) so it never shows up in clips. It is redrawn at most once a second,
// and not at all while hidden. Works over windowed and borderless games; exclusive-fullscreen games hide it.
#include "app.h"
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <shellscalingapi.h>
#include <algorithm>
#include <vector>

namespace {
HWND g_ov = nullptr;
ComPtr<ID2D1Factory> g_f;
ComPtr<IDWriteFactory> g_dw;
ComPtr<IDWriteTextFormat> g_txt, g_ico;

struct Mon { RECT r; bool primary; };
bool MonitorRect(int number, RECT* out) {  // same numbering as the engine: 1 = main, then left to right
    std::vector<Mon> v;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM p) -> BOOL {
        MONITORINFO mi{sizeof mi}; GetMonitorInfoW(m, &mi);
        ((std::vector<Mon>*)p)->push_back({mi.rcMonitor, (mi.dwFlags & MONITORINFOF_PRIMARY) != 0});
        return TRUE;
    }, (LPARAM)&v);
    std::stable_sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.primary != b.primary ? a.primary : a.r.left < b.r.left; });
    if (v.empty()) return false;
    *out = v[number >= 1 && number <= (int)v.size() ? number - 1 : 0].r;
    return true;
}

// Keys and mouse buttons held right now ("W  Shift  LMB"), for the Keyboard & mouse piece.
std::wstring HeldKeys() {
    std::wstring s; int n = 0;
    for (UINT vk = 1; vk < 0xFF && n < 8; vk++) {
        if (vk >= VK_LSHIFT && vk <= VK_RMENU) continue;   // left/right variants: the plain Shift/Ctrl/Alt are reported too
        if (!(GetAsyncKeyState(vk) & 0x8000)) continue;
        std::wstring k = vk == VK_LBUTTON ? L"LMB" : vk == VK_RBUTTON ? L"RMB" : vk == VK_SHIFT ? L"Shift" : vk == VK_CONTROL ? L"Ctrl" : vk == VK_MENU ? L"Alt" : Hotkeys::Format(0, vk);
        if (k.empty()) continue;
        s += (n++ ? L"  " : L"") + k;
    }
    return s;
}
std::wstring g_held;

LRESULT CALLBACK OvProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(h, m, w, l);
}
}  // namespace

bool OverlayInputChanged() { std::wstring h = HeldKeys(); if (h == g_held) return false; g_held = h; return true; }

bool DisplayRect(int number, RECT* out) { return MonitorRect(number, out); }

void OverlayDestroy() {
    if (g_ov) DestroyWindow(g_ov);
    g_ov = nullptr;
    g_txt.Reset(); g_ico.Reset(); g_dw.Reset(); g_f.Reset();
}

void OverlayUpdate() {
    App& a = TheApp();
    const Settings& s = a.s;
    if (!s.overlay || !a.overlay_visible || !a.hwnd) { if (g_ov) ShowWindow(g_ov, SW_HIDE); return; }
    if (!g_ov) {
        WNDCLASSW wc{}; wc.lpfnWndProc = OvProc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"TAO.overlay";
        RegisterClassW(&wc);
        g_ov = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"TAO.overlay", L"",
                               WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, wc.hInstance, nullptr);
        SetWindowDisplayAffinity(g_ov, 0x11 /* WDA_EXCLUDEFROMCAPTURE */);
        D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, g_f.GetAddressOf());
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)g_dw.GetAddressOf());
    }
    RECT mon; if (!MonitorRect(s.monitor, &mon)) return;
    float scale = s.overlay_scale / 100.f * GetDpiForWindow(g_ov) / 96.f;
    if (!g_txt || g_txt->GetFontSize() != 13 * scale) {
        g_txt.Reset(); g_ico.Reset();
        g_dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 13 * scale, L"en-us", &g_txt);
        g_dw->CreateTextFormat(L"Segoe MDL2 Assets", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12 * scale, L"en-us", &g_ico);
        if (g_txt) g_txt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        if (g_ico) { g_ico->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); g_ico->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER); }
    }
    if (!g_txt || !g_ico) return;

    // pieces: (dot color or 0, icon glyph or 0, text)
    struct Piece { UINT32 dot; wchar_t glyph; std::wstring text; };
    std::vector<Piece> parts;
    if (s.ov_rec) {
        if (a.replay_paused) parts.push_back({0xF5B53D, 0, L"PAUSED"});
        else if (a.rec.Active()) parts.push_back({a.rec.Paused() ? 0xF5B53Du : 0xF0566Au, 0, a.rec.Paused() ? L"REC PAUSED" : L"REC"});
        else if (a.engine_on && s.replay) parts.push_back({0x3FD08A, 0, L"REPLAY"});
        else parts.push_back({0x8C92A3, 0, L"OFF"});
    }
    if (s.ov_time && a.rec.Active()) {
        int t = (int)a.rec.Seconds(); wchar_t b[32]; swprintf(b, 32, L"%d:%02d", t / 60, t % 60);
        parts.push_back({0, 0, b});
    }
    if (s.ov_mic && s.mic) parts.push_back({0, (wchar_t)(a.mic_muted || (s.ptt && !a.ptt_down) ? 0xEC54 : 0xE720), a.mic_muted ? L"Muted" : s.ptt && !a.ptt_down ? L"PTT" : L"Mic"});
    if (s.ov_fps && a.engine_on && a.video.stats.source_fps > 0) { wchar_t b[32]; swprintf(b, 32, L"%.0f FPS", a.video.stats.source_fps.load()); parts.push_back({0, 0, b}); }
    if (s.ov_game && !a.current_game.empty()) parts.push_back({0, 0, a.current_game.substr(0, 28)});
    if (s.ov_perf && !a.perf.empty()) { wchar_t b[48]; swprintf(b, 48, L"TAO %.1f%% CPU %.0f MB", a.perf.back().cpu, a.perf.back().ram_mb); parts.push_back({0, 0, b}); }
    if (s.ov_input) { g_held = HeldKeys(); if (!g_held.empty()) parts.push_back({0, (wchar_t)0xE765, g_held}); }
    if (parts.empty()) { ShowWindow(g_ov, SW_HIDE); return; }

    // measure
    float pad = 10 * scale, gap = 12 * scale, hgt = 30 * scale, x = pad;
    std::vector<float> widths;
    for (auto& p : parts) {
        float w = 0;
        if (p.dot) w += 14 * scale;
        if (p.glyph) w += 18 * scale;
        ComPtr<IDWriteTextLayout> l;
        g_dw->CreateTextLayout(p.text.c_str(), (UINT32)p.text.size(), g_txt.Get(), 2000, hgt, &l);
        DWRITE_TEXT_METRICS m{}; if (l) l->GetMetrics(&m);
        w += m.widthIncludingTrailingWhitespace;
        widths.push_back(w); x += w + gap;
    }
    int W = (int)(x - gap + pad), H = (int)hgt;
    int margin = (int)(16 * scale);
    int px = (s.overlay_pos & 1) ? mon.right - W - margin : mon.left + margin;
    int py = (s.overlay_pos & 2) ? mon.bottom - H - margin : mon.top + margin;

    // draw into a premultiplied 32-bit DIB through a Direct2D DC target
    HDC screen = GetDC(nullptr), mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{}; bi.bmiHeader = {sizeof(BITMAPINFOHEADER), W, -H, 1, 32, BI_RGB};
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mem, bmp);
    D2D1_RENDER_TARGET_PROPERTIES rp = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ComPtr<ID2D1DCRenderTarget> rt;
    if (SUCCEEDED(g_f->CreateDCRenderTarget(&rp, &rt))) {
        RECT rc{0, 0, W, H};
        rt->BindDC(mem, &rc);
        rt->BeginDraw();
        rt->Clear({0, 0, 0, 0});
        ComPtr<ID2D1SolidColorBrush> br; rt->CreateSolidColorBrush({0.055f, 0.06f, 0.08f, 0.82f}, &br);
        rt->FillRoundedRectangle({{0.5f, 0.5f, W - 0.5f, H - 0.5f}, H / 2.f, H / 2.f}, br.Get());
        float cx = pad;
        for (size_t i = 0; i < parts.size(); i++) {
            auto& p = parts[i];
            if (p.dot) {
                br->SetColor(D2D1::ColorF(p.dot));
                rt->FillEllipse({{cx + 4 * scale, H / 2.f}, 4 * scale, 4 * scale}, br.Get());
                cx += 14 * scale;
            }
            br->SetColor(D2D1::ColorF(0xE9EBF1));
            if (p.glyph) { rt->DrawText(&p.glyph, 1, g_ico.Get(), {cx, 0, cx + 16 * scale, (float)H}, br.Get()); cx += 18 * scale; }
            rt->DrawText(p.text.c_str(), (UINT32)p.text.size(), g_txt.Get(), {cx, 0, cx + 2000, (float)H}, br.Get());
            cx = pad;
            for (size_t k = 0; k <= i; k++) cx += widths[k] + gap;
        }
        rt->EndDraw();
    }
    POINT dst{px, py}, src{0, 0}; SIZE sz{W, H};
    BLENDFUNCTION bf{AC_SRC_OVER, 0, (BYTE)(255 * s.overlay_opacity / 100), AC_SRC_ALPHA};
    UpdateLayeredWindow(g_ov, screen, &dst, &sz, mem, &src, 0, &bf, ULW_ALPHA);
    SelectObject(mem, old); DeleteObject(bmp); DeleteDC(mem); ReleaseDC(nullptr, screen);
    ShowWindow(g_ov, SW_SHOWNOACTIVATE);
    SetWindowPos(g_ov, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

std::vector<std::wstring> ListDisplays() {
    std::vector<Mon> v;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM p) -> BOOL {
        MONITORINFO mi{sizeof mi}; GetMonitorInfoW(m, &mi);
        ((std::vector<Mon>*)p)->push_back({mi.rcMonitor, (mi.dwFlags & MONITORINFOF_PRIMARY) != 0});
        return TRUE;
    }, (LPARAM)&v);
    std::stable_sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.primary != b.primary ? a.primary : a.r.left < b.r.left; });
    std::vector<std::wstring> out;
    for (size_t i = 0; i < v.size(); i++) {
        wchar_t b[96];
        swprintf(b, 96, L"Display %zu  -  %ld x %ld%ls", i + 1, v[i].r.right - v[i].r.left, v[i].r.bottom - v[i].r.top, v[i].primary ? L" (main)" : L"");
        out.push_back(b);
    }
    return out;
}

// ---------------------------------------------------------------- clip popup
// "Clip saved" + the game, with the TAO logo, top centre of the recorded display for ~2 s, then fades out. Same kind of
// window as the overlay: click-through, never activated, excluded from capture so it isn't in the next clip.
namespace {
HWND g_pop = nullptr;
BYTE g_pop_alpha = 0;

void PopAlpha(BYTE a) {
    BLENDFUNCTION bf{AC_SRC_OVER, 0, a, AC_SRC_ALPHA};
    UpdateLayeredWindow(g_pop, nullptr, nullptr, nullptr, nullptr, nullptr, 0, &bf, ULW_ALPHA);
}

LRESULT CALLBACK PopProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    if (m == WM_TIMER) {
        if (w == 1) { KillTimer(h, 1); SetTimer(h, 2, 30, nullptr); }                 // shown long enough: fade
        else if (g_pop_alpha <= 24) { KillTimer(h, 2); ShowWindow(h, SW_HIDE); g_pop_alpha = 0; }
        else PopAlpha(g_pop_alpha -= 24);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// The logo PNG embedded in TAO.exe (RCDATA 3) as a bitmap for this render target.
ComPtr<ID2D1Bitmap> LogoBitmap(ID2D1RenderTarget* rt) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(3), (LPCWSTR)RT_RCDATA);
    if (!r) return nullptr;
    ComPtr<IWICImagingFactory> wic; ComPtr<IWICStream> st; ComPtr<IWICBitmapDecoder> dec; ComPtr<IWICBitmapFrameDecode> fr; ComPtr<IWICFormatConverter> cv;
    ComPtr<ID2D1Bitmap> b;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) && SUCCEEDED(wic->CreateStream(&st)) &&
        SUCCEEDED(st->InitializeFromMemory((BYTE*)LockResource(LoadResource(nullptr, r)), SizeofResource(nullptr, r))) &&
        SUCCEEDED(wic->CreateDecoderFromStream(st.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &dec)) && SUCCEEDED(dec->GetFrame(0, &fr)) &&
        SUCCEEDED(wic->CreateFormatConverter(&cv)) &&
        SUCCEEDED(cv->Initialize(fr.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        rt->CreateBitmapFromWicBitmap(cv.Get(), nullptr, &b);
    return b;
}
}  // namespace

void ClipPopup(const std::wstring& title, const std::wstring& sub) {
    App& a = TheApp();
    if (!g_pop) {
        WNDCLASSW wc{}; wc.lpfnWndProc = PopProc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"TAO.popup";
        RegisterClassW(&wc);
        g_pop = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"TAO.popup", L"",
                                WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, wc.hInstance, nullptr);
        SetWindowDisplayAffinity(g_pop, 0x11 /* WDA_EXCLUDEFROMCAPTURE */);
    }
    if (!g_f) D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, g_f.GetAddressOf());
    if (!g_dw) DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)g_dw.GetAddressOf());
    RECT mon; if (!g_f || !g_dw || !MonitorRect(a.s.monitor, &mon)) return;
    UINT dpi = 96, dy; GetDpiForMonitor(MonitorFromRect(&mon, MONITOR_DEFAULTTONEAREST), MDT_EFFECTIVE_DPI, &dpi, &dy);
    float k = dpi / 96.f;
    int W = (int)(330 * k), H = (int)(76 * k);
    ComPtr<IDWriteTextFormat> big, small;
    g_dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 16 * k, L"en-us", &big);
    g_dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 13 * k, L"en-us", &small);
    if (!big || !small) return;
    for (auto* f : {big.Get(), small.Get()}) f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    HDC screen = GetDC(nullptr), mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{}; bi.bmiHeader = {sizeof(BITMAPINFOHEADER), W, -H, 1, 32, BI_RGB};
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mem, bmp);
    D2D1_RENDER_TARGET_PROPERTIES rp = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ComPtr<ID2D1DCRenderTarget> rt;
    if (SUCCEEDED(g_f->CreateDCRenderTarget(&rp, &rt))) {
        RECT rc{0, 0, W, H};
        rt->BindDC(mem, &rc);
        rt->BeginDraw();
        rt->Clear({0, 0, 0, 0});
        ComPtr<ID2D1SolidColorBrush> br; rt->CreateSolidColorBrush({0.055f, 0.055f, 0.065f, 0.95f}, &br);
        float r = 16 * k, pad = 12 * k, logo = H - 2 * pad;
        rt->FillRoundedRectangle({{0.5f, 0.5f, W - 0.5f, H - 0.5f}, r, r}, br.Get());
        br->SetColor({1, 1, 1, 0.10f});
        rt->DrawRoundedRectangle({{0.5f, 0.5f, W - 0.5f, H - 0.5f}, r, r}, br.Get(), 1);
        if (auto lb = LogoBitmap(rt.Get())) rt->DrawBitmap(lb.Get(), {pad, pad, pad + logo, pad + logo}, 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        float tx = pad * 2 + logo;
        br->SetColor(D2D1::ColorF(0xFFFFFF));
        rt->DrawText(title.c_str(), (UINT32)title.size(), big.Get(), {tx, pad + 2 * k, (float)W - pad, H / 2.f + 2 * k}, br.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        br->SetColor(D2D1::ColorF(0xA8ADBA));
        rt->DrawText(sub.c_str(), (UINT32)sub.size(), small.Get(), {tx, H / 2.f + 4 * k, (float)W - pad, (float)H - pad}, br.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        rt->EndDraw();
    }
    POINT dst{mon.left + (mon.right - mon.left - W) / 2, mon.top + (int)(24 * k)}, src{0, 0}; SIZE sz{W, H};
    g_pop_alpha = 255;
    BLENDFUNCTION bf{AC_SRC_OVER, 0, g_pop_alpha, AC_SRC_ALPHA};
    UpdateLayeredWindow(g_pop, screen, &dst, &sz, mem, &src, 0, &bf, ULW_ALPHA);
    SelectObject(mem, old); DeleteObject(bmp); DeleteDC(mem); ReleaseDC(nullptr, screen);
    ShowWindow(g_pop, SW_SHOWNOACTIVATE);
    SetWindowPos(g_pop, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    KillTimer(g_pop, 2);
    SetTimer(g_pop, 1, 2200, nullptr);
}
