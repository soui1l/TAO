// Implementation of the immediate-mode toolkit (see ui.h).
#include "ui.h"
#include "../common.h"   // CreateDeviceFor
#include <shlwapi.h>      // SHCreateMemStream
#include <algorithm>
#include <cmath>
#include <cwchar>

namespace ui {

int64_t NowMs() { return (int64_t)GetTickCount64(); }

Color Mix(Color a, Color b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t}; }
float Ease(float t) { t = std::clamp(t, 0.f, 1.f); float u = 1 - t; return 1 - u * u * u; }

Theme ThemeFor(int tone) {
    Theme t;
    if (tone == 1) {   // graphite: neutral greys
        t.bg = Hex(0x141414); t.side = Hex(0x121212); t.card = Hex(0x1B1B1B); t.card2 = Hex(0x222222); t.hover = Hex(0x2B2B2B);
        t.line = Hex(0x323232); t.text = Hex(0xEDEDED); t.sub = Hex(0xA0A0A0); t.faint = Hex(0x737373);
    } else if (tone == 2) {   // midnight: blue-black
        t.bg = Hex(0x070B16); t.side = Hex(0x060913); t.card = Hex(0x0D1322); t.card2 = Hex(0x121A2C); t.hover = Hex(0x1A2338);
        t.line = Hex(0x1F2A42); t.text = Hex(0xE6ECFF); t.sub = Hex(0x8F9AB6); t.faint = Hex(0x606B88);
    }
    return t;
}

// The ASCII themes take their colours from their animations.
Theme AsciiTheme(int which) {
    Theme t;
    if (which == 0) {   // flowers: warm black, cream paper, lily pink-red, leaf green
        t.bg = t.side = Hex(0x0B0908); t.card = Hex(0x15110F); t.card2 = Hex(0x1C1714); t.hover = Hex(0x262019); t.line = Hex(0x2F2822);
        t.text = Hex(0xF3E9DA); t.sub = Hex(0xA99A88); t.faint = Hex(0x75695C); t.accent = Hex(0xE33567); t.accent2 = Hex(0x8ECD5A);
    } else if (which == 1) {   // koi: deep water, silver-white, koi blue
        t.bg = t.side = Hex(0x05070D); t.card = Hex(0x0B1020); t.card2 = Hex(0x10172C); t.hover = Hex(0x18213D); t.line = Hex(0x1F2947);
        t.text = Hex(0xDCE3EE); t.sub = Hex(0x8E98AB); t.faint = Hex(0x5A657D); t.accent = Hex(0x3563FF); t.accent2 = Hex(0xBBC6D5);
    } else {   // eye: black-brown, bone, blood red
        t.bg = t.side = Hex(0x0A0706); t.card = Hex(0x140E0C); t.card2 = Hex(0x1B1311); t.hover = Hex(0x251A17); t.line = Hex(0x33241F);
        t.text = Hex(0xEFE6D2); t.sub = Hex(0xA8987F); t.faint = Hex(0x73655A); t.accent = Hex(0xC2402F); t.accent2 = Hex(0xC5B895);
    }
    return t;
}

// Text on an accent fill: dark on light accents (lime, bone), white otherwise.
static Color OnColor(Color c) { return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b > 0.6f ? Hex(0x0A0B0D) : Hex(0xFFFFFF); }

std::wstring FormatBytes(uint64_t b) {
    wchar_t s[32];
    if (b >= (1ull << 30)) swprintf(s, 32, L"%.1f GB", b / 1073741824.0);
    else if (b >= (1ull << 20)) swprintf(s, 32, L"%.1f MB", b / 1048576.0);
    else swprintf(s, 32, L"%.0f KB", b / 1024.0);
    return s;
}
std::wstring FormatDuration(double sec) {
    if (sec < 0) sec = 0;
    int t = (int)(sec + 0.5), h = t / 3600, m = t / 60 % 60, s = t % 60;
    wchar_t b[32];
    if (h) swprintf(b, 32, L"%d:%02d:%02d", h, m, s); else swprintf(b, 32, L"%d:%02d", m, s);
    return b;
}

uint64_t Ui::Id(const wchar_t* s, uint64_t seed) {
    uint64_t h = 1469598103934665603ull ^ seed;
    for (; *s; s++) { h ^= (uint64_t)*s; h *= 1099511628211ull; }
    return h ? h : 1;
}
uint64_t Ui::Id(const void* p, uint64_t seed) { return Id((uint64_t)(uintptr_t)p, seed); }
uint64_t Ui::Id(uint64_t a, uint64_t b) { uint64_t h = (a ^ 0x9E3779B97F4A7C15ull) * 1099511628211ull ^ b; h *= 0xff51afd7ed558ccdull; return h ? h : 1; }

namespace {
D2D1_RECT_F R(Rect r) { return {r.x, r.y, r.x + r.w, r.y + r.h}; }
D2D1_COLOR_F C(Color c) { return {c.r, c.g, c.b, c.a}; }
bool HasFont(IDWriteFactory* dw, const wchar_t* name) {
    ComPtr<IDWriteFontCollection> fc; UINT32 i; BOOL ok = FALSE;
    if (SUCCEEDED(dw->GetSystemFontCollection(&fc, FALSE))) fc->FindFamilyName(name, &i, &ok);
    return ok;
}
const wchar_t* MonoFamily(IDWriteFactory* dw) { return HasFont(dw, L"Cascadia Mono") ? L"Cascadia Mono" : L"Consolas"; }
}  // namespace

bool Ui::Init(HWND hwnd) {
    hwnd_ = hwnd;
    D3D_FEATURE_LEVEL fl;
    if (FAILED(CreateDeviceFor(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, &d3d_, &d3dctx_)) &&
        FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &d3d_, &fl, &d3dctx_)))
        return false;
    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(d3d_.As(&mt))) mt->SetMultithreadProtected(TRUE);  // the editor's decoder uses this device from its own thread
    ComPtr<IDXGIDevice> dxdev; d3d_.As(&dxdev);
    ComPtr<IDXGIAdapter> ad; dxdev->GetAdapter(&ad);
    ComPtr<IDXGIFactory2> fac; ad->GetParent(IID_PPV_ARGS(&fac));
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2; sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD; sd.Scaling = DXGI_SCALING_NONE; sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    if (FAILED(fac->CreateSwapChainForHwnd(d3d_.Get(), hwnd, &sd, nullptr, nullptr, &swap_))) {
        sd.Scaling = DXGI_SCALING_STRETCH;  // some older drivers refuse SCALING_NONE
        if (FAILED(fac->CreateSwapChainForHwnd(d3d_.Get(), hwnd, &sd, nullptr, nullptr, &swap_))) return false;
    }
    fac->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    D2D1_FACTORY_OPTIONS fo{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fo, (void**)d2f_.GetAddressOf()))) return false;
    if (FAILED(d2f_->CreateDevice(dxdev.Get(), &d2dev_))) return false;
    if (FAILED(d2dev_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc_))) return false;
    dc_->CreateSolidColorBrush(C(th.text), &brush_);
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)dw_.GetAddressOf()))) return false;
    const wchar_t* text = HasFont(dw_.Get(), L"Segoe UI Variable Text") ? L"Segoe UI Variable Text" : L"Segoe UI";
    const wchar_t* icons = HasFont(dw_.Get(), L"Segoe Fluent Icons") ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets";
    const wchar_t* mono = MonoFamily(dw_.Get());
    struct F { Font id; const wchar_t* fam; float size; DWRITE_FONT_WEIGHT w; } fonts[] = {
        {kBody, text, 14, DWRITE_FONT_WEIGHT_MEDIUM}, {kBodyBold, text, 14, DWRITE_FONT_WEIGHT_SEMI_BOLD}, {kSmall, text, 12, DWRITE_FONT_WEIGHT_NORMAL},
        {kSmallBold, text, 12, DWRITE_FONT_WEIGHT_SEMI_BOLD}, {kIcon, icons, 16, DWRITE_FONT_WEIGHT_NORMAL}, {kIconSmall, icons, 12, DWRITE_FONT_WEIGHT_NORMAL},
        {kIconBig, icons, 28, DWRITE_FONT_WEIGHT_NORMAL}, {kMono, mono, 12, DWRITE_FONT_WEIGHT_NORMAL}, {kLabel, mono, 11, DWRITE_FONT_WEIGHT_NORMAL}};
    for (auto& f : fonts) {
        if (FAILED(dw_->CreateTextFormat(f.fam, nullptr, f.w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, f.size, L"en-us", &fmt_[f.id]))) return false;
        dw_->CreateEllipsisTrimmingSign(fmt_[f.id].Get(), &ellipsis_[f.id]);
    }
    int hs = head_style_ < 0 ? 0 : head_style_;
    head_style_ = -1;
    SetHeadFont(hs);
    if (!fmt_[kTitle]) return false;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic_));
    CreateTarget();
    LARGE_INTEGER q; QueryPerformanceCounter(&q); last_qpc_ = q.QuadPart;
    return true;
}

// Titles, headings, big numbers and the Home headline share one typeface the user picks.
void Ui::SetHeadFont(int style) {
    if (style == head_style_ || !dw_) return;
    const wchar_t* fam = L"Segoe UI Variable Display";
    DWRITE_FONT_STRETCH st = DWRITE_FONT_STRETCH_NORMAL;
    float sz[4] = {28, 17, 30, 52};   // title, heading, big, display
    if (style == 0 && HasFont(dw_.Get(), L"Bahnschrift")) { fam = L"Bahnschrift"; st = DWRITE_FONT_STRETCH_CONDENSED; float c[4] = {32, 19, 34, 60}; std::copy(c, c + 4, sz); }
    else if (style == 2) { fam = MonoFamily(dw_.Get()); float m[4] = {25, 16, 27, 44}; std::copy(m, m + 4, sz); }
    else if (!HasFont(dw_.Get(), fam)) fam = L"Segoe UI";
    Font ids[4] = {kTitle, kHeading, kBig, kDisplay};
    DWRITE_FONT_WEIGHT w[4] = {DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_WEIGHT_BOLD};
    for (int i = 0; i < 4; i++) {
        ComPtr<IDWriteTextFormat> f;
        if (FAILED(dw_->CreateTextFormat(fam, nullptr, w[i], DWRITE_FONT_STYLE_NORMAL, st, sz[i], L"en-us", &f))) return;
        fmt_[ids[i]] = f;
        ellipsis_[ids[i]].Reset();
        dw_->CreateEllipsisTrimmingSign(f.Get(), &ellipsis_[ids[i]]);
    }
    head_style_ = style;
}

void Ui::CreateTarget() {
    dpi_ = test_dpi > 0 ? test_dpi : (float)GetDpiForWindow(hwnd_);
    ComPtr<IDXGISurface> surf;
    if (FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(&surf)))) return;
    D2D1_BITMAP_PROPERTIES1 bp{};
    bp.pixelFormat = {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE};
    bp.dpiX = bp.dpiY = dpi_;
    bp.bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
    dc_->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &target_);
    dc_->SetTarget(target_.Get());
    dc_->SetDpi(dpi_, dpi_);
    dc_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    RECT rc; GetClientRect(hwnd_, &rc);
    w_ = (rc.right - rc.left) * 96.f / dpi_;
    h_ = (rc.bottom - rc.top) * 96.f / dpi_;
}

void Ui::Resize() {
    if (!swap_) return;
    dc_->SetTarget(nullptr);
    target_.Reset();
    field_.Reset();
    swap_->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0);
    CreateTarget();
}

void Ui::Shutdown() {
    if (dc_) dc_->SetTarget(nullptr);
    target_.Reset(); layout_.Reset(); brush_.Reset(); field_.Reset();
    for (auto& f : fmt_) f.Reset();
    for (auto& e : ellipsis_) e.Reset();
    svgs_.clear();
    dc_.Reset(); d2dev_.Reset(); d2f_.Reset(); swap_.Reset(); d3dctx_.Reset(); d3d_.Reset(); dw_.Reset(); wic_.Reset();
    anim_.clear();
}

bool Ui::KeyPressed(UINT vk) const { return std::find(keys.begin(), keys.end(), vk) != keys.end(); }

void Ui::ClearInput() { pressed = released = rpressed = dbl = false; wheel = 0; chars.clear(); keys.clear(); }

bool Ui::BeginFrame() {
    if (!target_ || IsIconic(hwnd_)) return false;
    LARGE_INTEGER q, f; QueryPerformanceCounter(&q); QueryPerformanceFrequency(&f);
    dt_ = std::min(0.1f, (float)(q.QuadPart - last_qpc_) / f.QuadPart);
    last_qpc_ = q.QuadPart;
    next_frame_ms_ = -1;
    tip_.clear();
    hand = false;
    // A click outside an open dropdown only closes it.
    if (popup_.open && (pressed || rpressed) && !popup_.r.Has(mx, my)) { popup_.open = false; pressed = rpressed = false; }
    if (popup_.open && KeyPressed(VK_ESCAPE)) popup_.open = false;
    block_input = modal_open_;
    dc_->BeginDraw();
    dc_->SetTransform(D2D1::Matrix3x2F::Identity());
    dc_->Clear(C(th.bg));
    clips_.clear(); offsets_.clear(); ox_ = oy_ = 0;
    if (!down) active = 0;
    return true;
}

void Ui::EndFrame() {
    while (!clips_.empty()) PopClip();
    while (!offsets_.empty()) PopOffset();
    DrawPopups();
    DrawModal();
    // tooltip after hovering ~0.45 s
    if (!tip_.empty()) {
        if (tip_ != shown_tip_) { shown_tip_ = tip_; tip_since_ = NowMs(); tip_x_ = mx; tip_y_ = my; RequestFrame(460); }
        else if (NowMs() - tip_since_ >= 450) {
            float k = Ease((NowMs() - tip_since_ - 450) / 120.f);
            if (k < 1) RequestFrame();
            float tw = std::min(320.f, TextWidth(tip_, kSmall) + 18);
            Rect r{std::min(tip_x_ + 12, w_ - tw - 6), tip_y_ + 20 + (1 - k) * 4, tw, 26};
            if (r.B() > h_) r.y = tip_y_ - 32;
            Fill(r, Alpha(th.card2, k), 6); Stroke(r, Alpha(th.line, k), 6);
            Text(r.Inset(9, 0), tip_, kSmall, Alpha(th.text, k));
        } else RequestFrame((int)(450 - (NowMs() - tip_since_)) + 5);
    } else shown_tip_.clear();
    // toasts: bottom right, newest at the bottom; slide in, a hairline counts down their time
    int64_t now = NowMs();
    toasts_.erase(std::remove_if(toasts_.begin(), toasts_.end(), [&](const ToastMsg& t) { return t.until <= now; }), toasts_.end());
    float y = h_ - 20;
    for (auto it = toasts_.rbegin(); it != toasts_.rend(); ++it) {
        float in = th.motion ? Ease((now - it->t0) / 280.f) : 1.f, a = in * std::min(1.f, (it->until - now) / 260.f);
        const wchar_t* tag = it->error ? L"ERROR" : L"DONE";
        Color c = it->error ? th.danger : th.accent;
        float tagw = TextWidth(tag, kLabel) + 14;
        float tw = std::min(w_ - 40, TextWidth(it->text, kBody) + tagw + 34);
        Rect r{w_ - 20 - tw + (1 - in) * 48, y - 44, tw, 44};
        Fill({r.x, r.y + 6, r.w, r.h}, Hex(0, 0.35f * a), 10);
        Fill(r, Alpha(th.card2, a), 10); Stroke(r, Alpha(th.line, a), 10);
        Text({r.x + 16, r.y, tagw, r.h}, tag, kLabel, Alpha(c, a));
        Text({r.x + 16 + tagw, r.y, r.w - tagw - 30, r.h}, it->text, kBody, Alpha(th.text, a));
        float left = std::clamp((float)(it->until - now) / std::max<int64_t>(1, it->until - it->t0), 0.f, 1.f);
        Fill({r.x + 12, r.B() - 3, (r.w - 24) * left, 1.5f}, Alpha(c, 0.8f * a));
        y -= 52;
    }
    if (!toasts_.empty()) RequestFrame(th.motion ? 33 : 250);
    HRESULT hr = dc_->EndDraw();
    if (SUCCEEDED(hr) && capture_next) {   // test mode (--uishots): read the back buffer before it is presented
        capture_next = false;
        ComPtr<ID3D11Texture2D> bb, st;
        if (SUCCEEDED(swap_->GetBuffer(0, IID_PPV_ARGS(&bb)))) {
            D3D11_TEXTURE2D_DESC d; bb->GetDesc(&d);
            d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
            D3D11_MAPPED_SUBRESOURCE m;
            if (SUCCEEDED(d3d_->CreateTexture2D(&d, nullptr, &st))) {
                d3dctx_->CopyResource(st.Get(), bb.Get());
                if (SUCCEEDED(d3dctx_->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) {
                    captured.resize((size_t)d.Width * d.Height * 4);
                    for (UINT y = 0; y < d.Height; y++) memcpy(&captured[(size_t)y * d.Width * 4], (BYTE*)m.pData + (size_t)y * m.RowPitch, (size_t)d.Width * 4);
                    d3dctx_->Unmap(st.Get(), 0);
                    captured_w = d.Width; captured_h = d.Height;
                }
            }
        }
    }
    if (SUCCEEDED(hr)) hr = swap_->Present(1, 0);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == D2DERR_RECREATE_TARGET) {
        Shutdown();
        Init(hwnd_);  // GPU driver reset: rebuild everything; bitmaps owned by pages reload lazily
    }
    SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : IDC_ARROW));
}

ID2D1SolidColorBrush* Ui::Brush(Color c) { brush_->SetColor(C(c)); return brush_.Get(); }

// Corner radii are scaled by the theme (Appearance > Corners), so the whole app turns sharp or soft at once.
void Ui::Fill(Rect r, Color c, float radius) {
    radius *= th.round;
    if (radius > 0.5f) dc_->FillRoundedRectangle({R(r), radius, radius}, Brush(c));
    else dc_->FillRectangle(R(r), Brush(c));
}
void Ui::Stroke(Rect r, Color c, float radius, float width) {
    radius *= th.round;
    Rect s = r.Inset(width / 2);
    if (radius > 0.5f) dc_->DrawRoundedRectangle({R(s), radius, radius}, Brush(c), width);
    else dc_->DrawRectangle(R(s), Brush(c), width);
}
void Ui::Gradient(Rect r, Color a, Color b, float radius, bool vertical) {
    radius *= th.round;
    D2D1_GRADIENT_STOP st[2] = {{0, C(a)}, {1, C(b)}};
    ComPtr<ID2D1GradientStopCollection> sc; dc_->CreateGradientStopCollection(st, 2, &sc);
    ComPtr<ID2D1LinearGradientBrush> g;
    D2D1_POINT_2F p1 = {r.x, r.y}, p2 = vertical ? D2D1_POINT_2F{r.x, r.B()} : D2D1_POINT_2F{r.R(), r.y};
    dc_->CreateLinearGradientBrush({p1, p2}, sc.Get(), &g);
    if (radius > 0.5f) dc_->FillRoundedRectangle({R(r), radius, radius}, g.Get()); else dc_->FillRectangle(R(r), g.Get());
}
void Ui::Line(float x1, float y1, float x2, float y2, Color c, float width) { dc_->DrawLine({x1, y1}, {x2, y2}, Brush(c), width); }
void Ui::Circle(float cx, float cy, float rad, Color c, bool fill, float width) {
    D2D1_ELLIPSE e{{cx, cy}, rad, rad};
    if (fill) dc_->FillEllipse(e, Brush(c)); else dc_->DrawEllipse(e, Brush(c), width);
}

IDWriteTextLayout* Ui::Layout(const std::wstring& s, Font f, float w, float h, Align a, bool wrap) {
    layout_.Reset();
    if (FAILED(dw_->CreateTextLayout(s.c_str(), (UINT32)s.size(), fmt_[f].Get(), std::max(1.f, w), std::max(1.f, h), &layout_))) return nullptr;
    layout_->SetTextAlignment(a == kLeft ? DWRITE_TEXT_ALIGNMENT_LEADING : a == kCenter ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_TRAILING);
    layout_->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    if (!wrap) { DWRITE_TRIMMING t{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0}; layout_->SetTrimming(&t, ellipsis_[f].Get()); }
    if (f == kLabel) {   // mono labels get a little tracking, like printed captions
        ComPtr<IDWriteTextLayout1> l1;
        if (SUCCEEDED(layout_.As(&l1))) l1->SetCharacterSpacing(0, 1.3f, 0, {0, (UINT32)s.size()});
    }
    return layout_.Get();
}
void Ui::Text(Rect r, const std::wstring& s, Font f, Color c, Align h, bool vcenter, bool wrap) {
    if (s.empty() || r.w <= 0) return;
    IDWriteTextLayout* l = Layout(s, f, r.w, r.h, h, wrap);
    if (!l) return;
    l->SetParagraphAlignment(vcenter ? DWRITE_PARAGRAPH_ALIGNMENT_CENTER : DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    dc_->DrawTextLayout({r.x, r.y}, l, Brush(c), D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
}
float Ui::TextWidth(const std::wstring& s, Font f) {
    if (s.empty()) return 0;
    IDWriteTextLayout* l = Layout(s, f, 10000, 100, kLeft, false);
    DWRITE_TEXT_METRICS m{}; if (l) l->GetMetrics(&m);
    return m.widthIncludingTrailingWhitespace;
}
float Ui::TextHeight(const std::wstring& s, Font f, float width) {
    IDWriteTextLayout* l = Layout(s.empty() ? L" " : s, f, width, 10000, kLeft, true);
    DWRITE_TEXT_METRICS m{}; if (l) l->GetMetrics(&m);
    return m.height;
}

std::vector<float> Ui::CharX(const std::wstring& s, Font f) {
    std::vector<float> x(s.size() + 1, 0);
    IDWriteTextLayout* l = s.empty() ? nullptr : Layout(s, f, 10000, 100, kLeft, false);
    for (size_t i = 0; l && i <= s.size(); i++) { FLOAT px, py; DWRITE_HIT_TEST_METRICS m; if (SUCCEEDED(l->HitTestTextPosition((UINT32)i, FALSE, &px, &py, &m))) x[i] = px; }
    return x;
}

std::wstring Ui::Scramble(const std::wstring& s, float k, uint32_t seed) {
    if (k >= 1) return s;
    static const wchar_t pool[] = L"#%&*+=-:/\\<>[]{}?!01";
    std::wstring o = s;
    size_t done = (size_t)(std::max(0.f, k) * s.size());
    uint32_t f = (uint32_t)(NowMs() / 45) + seed * 977u;
    for (size_t i = done; i < s.size(); i++) {
        if (s[i] == L' ') continue;
        uint32_t h = (uint32_t)i * 2654435761u ^ f * 40503u; h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
        o[i] = pool[h % (sizeof pool / sizeof *pool - 1)];
    }
    return o;
}

// The ambient field: overlapping slow waves decide where characters appear, so islands of " .:-=+*#" drift across
// the window. It is drawn into a cached bitmap at most ~8 times a second (while `live`) and blitted every frame, so
// moving the mouse doesn't redraw thousands of glyphs. Call with no clip pushed.
void Ui::AsciiField(Rect r, float opacity, bool live) {
    if (opacity <= 0.01f || !dc_) return;
    int64_t now = NowMs();
    UINT pw = (UINT)(w_ * dpi_ / 96 + 0.5f), ph = (UINT)(h_ * dpi_ / 96 + 0.5f);
    if (!pw || !ph) return;
    D2D1_SIZE_U cur = field_ ? field_->GetPixelSize() : D2D1_SIZE_U{0, 0};
    bool resized = cur.width != pw || cur.height != ph;
    if (resized || (live && now - field_ms_ >= 120) || !field_ms_) {
        if (resized) {
            field_.Reset();
            D2D1_BITMAP_PROPERTIES1 bp{};
            bp.pixelFormat = {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED};
            bp.dpiX = bp.dpiY = dpi_; bp.bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET;
            if (FAILED(dc_->CreateBitmap({pw, ph}, nullptr, 0, &bp, &field_))) return;
        }
        field_ms_ = now;
        ComPtr<ID2D1Image> old; dc_->GetTarget(&old);
        D2D1_MATRIX_3X2_F ot; dc_->GetTransform(&ot);
        dc_->SetTarget(field_.Get());
        dc_->SetTransform(D2D1::Matrix3x2F::Identity());
        dc_->Clear({0, 0, 0, 0});
        static const wchar_t ramp[] = L" ..::-=+";
        float adv = TextWidth(L"0000000000", kMono) / 10, lh = 18, t = (now % 3600000) / 1000.f;
        int cols = (int)(w_ / std::max(1.f, adv)) + 1, rows = (int)(h_ / lh) + 1;
        std::wstring row;
        for (int j = 0; j < rows; j++) {
            row.assign(cols, L' ');
            float y = j * lh;
            for (int i = 0; i < cols; i++) {
                float x = i * adv;
                float v = std::sin(x * 0.011f + t * 0.31f) + std::sin(y * 0.017f - t * 0.23f) + std::sin((x + y) * 0.006f + t * 0.17f) +
                          std::sin(std::sqrt((x - w_ * 0.7f) * (x - w_ * 0.7f) + (y - h_ * 0.3f) * (y - h_ * 0.3f)) * 0.018f - t * 0.45f);
                float d = ((v + 4) / 8 - 0.66f) / 0.34f;
                if (d > 0) row[i] = ramp[std::min(6, 1 + (int)(d * 6))];
            }
            Text({0, y - 2, w_ + adv, lh + 4}, row, kMono, th.faint);
        }
        dc_->SetTarget(old.Get());
        dc_->SetTransform(ot);
    }
    D2D1_RECT_F d = R(r);
    dc_->DrawBitmap(field_.Get(), &d, opacity, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, &d);
}

void Ui::Svg(Rect r, const char* svg) {
    ComPtr<ID2D1DeviceContext5> dc5;
    if (!svg || FAILED(dc_.As(&dc5))) return;   // SVG drawing needs Windows 10 1703+
    ID2D1SvgDocument* doc = nullptr;
    for (auto& e : svgs_) if (e.first == svg) doc = e.second.Get();
    if (!doc) {
        ComPtr<IStream> st; st.Attach(SHCreateMemStream((const BYTE*)svg, (UINT)strlen(svg)));
        ComPtr<ID2D1SvgDocument> d;
        if (!st || FAILED(dc5->CreateSvgDocument(st.Get(), {r.w, r.h}, &d))) return;
        svgs_.push_back({svg, d});
        doc = d.Get();
    }
    D2D1_SIZE_F vs = doc->GetViewportSize();
    if (vs.width != r.w || vs.height != r.h) doc->SetViewportSize({r.w, r.h});
    D2D1_MATRIX_3X2_F old; dc_->GetTransform(&old);
    dc_->SetTransform(D2D1::Matrix3x2F::Translation(r.x, r.y) * old);
    dc5->DrawSvgDocument(doc);
    dc_->SetTransform(old);
}

void Ui::Image(Rect r, ID2D1Bitmap* bmp, float opacity, bool cover, float radius) {
    if (!bmp) return;
    radius *= th.round;
    D2D1_SIZE_F s = bmp->GetSize();
    D2D1_RECT_F src{0, 0, s.width, s.height};
    Rect dst = r;
    float sa = s.width / std::max(1.f, s.height), da = r.w / std::max(1.f, r.h);
    if (cover) {  // crop the source to fill r
        if (sa > da) { float w = s.height * da; src.left = (s.width - w) / 2; src.right = src.left + w; }
        else { float h = s.width / da; src.top = (s.height - h) / 2; src.bottom = src.top + h; }
    } else {      // letterbox inside r
        if (sa > da) { dst.h = r.w / sa; dst.y = r.y + (r.h - dst.h) / 2; }
        else { dst.w = r.h * sa; dst.x = r.x + (r.w - dst.w) / 2; }
    }
    if (radius <= 0.5f) { dc_->DrawBitmap(bmp, R(dst), opacity, D2D1_INTERPOLATION_MODE_LINEAR, &src); return; }
    ComPtr<ID2D1BitmapBrush1> bb;
    D2D1_BITMAP_BRUSH_PROPERTIES1 bbp{D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP, D2D1_INTERPOLATION_MODE_LINEAR};
    if (FAILED(dc_->CreateBitmapBrush(bmp, &bbp, nullptr, &bb))) return;
    float sx = dst.w / (src.right - src.left), sy = dst.h / (src.bottom - src.top);
    bb->SetTransform(D2D1::Matrix3x2F::Scale(sx, sy) * D2D1::Matrix3x2F::Translation(dst.x - src.left * sx, dst.y - src.top * sy));
    bb->SetOpacity(opacity);
    dc_->FillRoundedRectangle({R(dst), radius, radius}, bb.Get());
}

void Ui::Polyline(const std::vector<D2D1_POINT_2F>& pts, Color c, float width, bool fill_below, float base_y) {
    if (pts.size() < 2) return;
    ComPtr<ID2D1PathGeometry> g; d2f_->CreatePathGeometry(&g);
    ComPtr<ID2D1GeometrySink> sk; g->Open(&sk);
    sk->BeginFigure(pts[0], fill_below ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
    for (size_t i = 1; i < pts.size(); i++) sk->AddLine(pts[i]);
    if (fill_below) { sk->AddLine({pts.back().x, base_y}); sk->AddLine({pts[0].x, base_y}); }
    sk->EndFigure(fill_below ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
    sk->Close();
    if (fill_below) dc_->FillGeometry(g.Get(), Brush(Alpha(c, 0.14f)));
    ComPtr<ID2D1PathGeometry> line; d2f_->CreatePathGeometry(&line);
    ComPtr<ID2D1GeometrySink> lk; line->Open(&lk);
    lk->BeginFigure(pts[0], D2D1_FIGURE_BEGIN_HOLLOW);
    for (size_t i = 1; i < pts.size(); i++) lk->AddLine(pts[i]);
    lk->EndFigure(D2D1_FIGURE_END_OPEN); lk->Close();
    dc_->DrawGeometry(line.Get(), Brush(c), width);
}

void Ui::PushClip(Rect r) {
    Rect s{r.x + ox_, r.y + oy_, r.w, r.h};
    if (!clips_.empty()) {  // intersect with the parent clip (screen space)
        Rect p = clips_.back();
        float x0 = std::max(s.x, p.x), y0 = std::max(s.y, p.y), x1 = std::min(s.R(), p.R()), y1 = std::min(s.B(), p.B());
        s = {x0, y0, std::max(0.f, x1 - x0), std::max(0.f, y1 - y0)};
    }
    clips_.push_back(s);
    dc_->PushAxisAlignedClip(R(r), D2D1_ANTIALIAS_MODE_ALIASED);
}
void Ui::PopClip() { if (clips_.empty()) return; clips_.pop_back(); dc_->PopAxisAlignedClip(); }
void Ui::PushOffset(float dx, float dy) {
    offsets_.push_back({dx, dy}); ox_ += dx; oy_ += dy;
    dc_->SetTransform(D2D1::Matrix3x2F::Translation(ox_, oy_));
}
void Ui::PopOffset() {
    if (offsets_.empty()) return;
    ox_ -= offsets_.back().first; oy_ -= offsets_.back().second; offsets_.pop_back();
    dc_->SetTransform(D2D1::Matrix3x2F::Translation(ox_, oy_));
}

ComPtr<ID2D1Bitmap1> Ui::BitmapFromPixels(const void* bgra, UINT w, UINT h, UINT stride) {
    ComPtr<ID2D1Bitmap1> b;
    D2D1_BITMAP_PROPERTIES1 bp{}; bp.pixelFormat = {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED}; bp.dpiX = bp.dpiY = 96;
    if (dc_) dc_->CreateBitmap({w, h}, bgra, stride, &bp, &b);
    return b;
}

static ComPtr<ID2D1Bitmap1> FromDecoder(ID2D1DeviceContext* dc, IWICImagingFactory* wic, IWICBitmapDecoder* dec, UINT max_w) {
    ComPtr<ID2D1Bitmap1> out;
    ComPtr<IWICBitmapFrameDecode> fr;
    if (FAILED(dec->GetFrame(0, &fr))) return out;
    ComPtr<IWICBitmapSource> src = fr;
    UINT w, h; fr->GetSize(&w, &h);
    if (max_w && w > max_w) {
        ComPtr<IWICBitmapScaler> sc; wic->CreateBitmapScaler(&sc);
        if (sc && SUCCEEDED(sc->Initialize(fr.Get(), max_w, std::max(1u, h * max_w / w), WICBitmapInterpolationModeFant))) src = sc;
    }
    ComPtr<IWICFormatConverter> cv; wic->CreateFormatConverter(&cv);
    if (!cv || FAILED(cv->Initialize(src.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) return out;
    dc->CreateBitmapFromWicBitmap(cv.Get(), nullptr, &out);
    return out;
}
ComPtr<ID2D1Bitmap1> Ui::LoadBitmap(const std::wstring& path, UINT max_w) {
    ComPtr<IWICBitmapDecoder> dec;
    if (!wic_ || FAILED(wic_->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec))) return nullptr;
    return FromDecoder(dc_.Get(), wic_.Get(), dec.Get(), max_w);
}
ComPtr<ID2D1Bitmap1> Ui::LoadBitmapRes(int res_id, UINT max_w) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(res_id), (LPCWSTR)RT_RCDATA);
    if (!r || !wic_) return nullptr;
    HGLOBAL g = LoadResource(nullptr, r);
    ComPtr<IWICStream> st; wic_->CreateStream(&st);
    if (!st || FAILED(st->InitializeFromMemory((BYTE*)LockResource(g), SizeofResource(nullptr, r)))) return nullptr;
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(wic_->CreateDecoderFromStream(st.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &dec))) return nullptr;
    return FromDecoder(dc_.Get(), wic_.Get(), dec.Get(), max_w);
}

bool Ui::Hover(Rect r) const {
    if (block_input || layer < top_layer) return false;
    if (popup_.open && popup_.r.Has(mx, my)) return false;
    if (!clips_.empty() && !clips_.back().Has(mx, my)) return false;
    return r.Has(mx - ox_, my - oy_);
}

float Ui::Anim(uint64_t id, float target, float speed) {
    auto it = anim_.find(id);
    if (it == anim_.end()) { anim_[id] = target; return target; }
    float v = it->second;
    if (th.motion == 0) v = target;   // Motion: Off
    else v += (target - v) * (1 - std::exp(-speed * (th.motion == 1 ? 0.7f : 1.f) * dt_));
    if (std::fabs(target - v) < 0.002f) v = target; else RequestFrame();
    it->second = v;
    return v;
}

// Buttons: primary = solid accent (no gradients), secondary = hairline outline. Hover lifts the fill, the glyph
// nudges forward, a press sinks the button by a pixel.
bool Ui::Button(uint64_t id, Rect r, const std::wstring& label, wchar_t glyph, bool primary, bool enabled) {
    bool hv = enabled && Hover(r);
    if (hv) hand = true;
    float t = Anim(id, hv ? 1.f : 0.f, 16);
    Rect b = hv && down ? r.Inset(1) : r;
    if (primary) {
        Fill(b, enabled ? Mix(th.accent, Hex(0xFFFFFF), 0.12f * t) : th.card2, 8);
    } else {
        Fill(b, Mix(th.card2, th.hover, t), 8);
        Stroke(b, Mix(th.line, Mix(th.line, th.text, 0.3f), t), 8);
    }
    Color tc = enabled ? (primary ? OnColor(th.accent) : th.text) : th.faint;
    float lw = label.empty() ? 0 : TextWidth(label, kBodyBold);
    float gw = glyph ? 22 : 0, total = lw + gw, x = b.x + (b.w - total) / 2;
    if (glyph) Icon({x + 1.5f * t, b.y, 18, b.h}, glyph, tc, kIconSmall);
    if (!label.empty()) Text({x + gw, b.y, b.w - (x + gw - b.x), b.h}, label, kBodyBold, tc);
    return hv && pressed;
}

bool Ui::IconButton(uint64_t id, Rect r, wchar_t glyph, const std::wstring& tip, bool on, bool enabled) {
    bool hv = enabled && Hover(r);
    if (hv) { hand = true; if (!tip.empty()) Tooltip(tip); }
    float t = Anim(id, hv ? 1.f : 0.f);
    if (on) Fill(r, Alpha(th.accent, 0.18f), 8);
    if (t > 0) Fill(r, Alpha(th.hover, t), 8);
    Icon(r, glyph, enabled ? (on ? th.accent : Mix(th.sub, th.text, std::max(t, 0.4f))) : th.faint, r.h >= 34 ? kIcon : kIconSmall);
    return hv && pressed;
}

bool Ui::Toggle(uint64_t id, Rect r, bool* v) {
    Rect p{r.x, r.y + (r.h - 22) / 2, 40, 22};
    bool hv = Hover(p);
    if (hv) hand = true;
    bool changed = false;
    if (hv && pressed) { *v = !*v; changed = true; }
    float t = Anim(id, *v ? 1.f : 0.f, 18);
    Fill(p, Mix(th.card2, th.accent, t), 11);
    if (t < 1) Stroke(p, Alpha(Mix(th.line, th.text, hv ? 0.25f : 0.f), 1 - t), 11);
    Fill({p.x + 3 + t * 18, p.y + 3, 16, 16}, Mix(th.sub, OnColor(th.accent), t), 8);
    return changed;
}

bool Ui::Checkbox(uint64_t id, Rect r, bool* v, const std::wstring& label) {
    Rect b{r.x, r.y + (r.h - 18) / 2, 18, 18};
    bool hv = Hover(r);
    if (hv) hand = true;
    bool changed = hv && pressed;
    if (changed) *v = !*v;
    float t = Anim(id, *v ? 1.f : 0.f, 20);
    Fill(b, Mix(th.card2, th.accent, t), 5);
    if (t < 1) Stroke(b, Mix(th.line, th.text, hv ? 0.25f : 0.f), 5);
    if (*v) Icon(b, icon::Check, Alpha(OnColor(th.accent), t), kIconSmall);
    Text({r.x + 26, r.y, r.w - 26, r.h}, label, kBody, th.text);
    return changed;
}

bool Ui::Slider(uint64_t id, Rect r, float* v, float lo, float hi, float step) {
    float cy = r.y + r.h / 2;
    bool hv = Hover(r);
    if (hv) hand = true;
    if (hv && pressed) active = id;
    bool changed = false;
    if (active == id && (down || pressed)) {   // pressed alone: a tap so quick it was over before this frame
        float t = std::clamp((mx - ox_ - r.x) / r.w, 0.f, 1.f), nv = lo + t * (hi - lo);
        if (step > 0) nv = lo + std::round((nv - lo) / step) * step;
        if (nv != *v) { *v = nv; changed = true; }
    }
    float t = hi > lo ? std::clamp((*v - lo) / (hi - lo), 0.f, 1.f) : 0;
    Fill({r.x, cy - 1, r.w, 2}, th.line);
    Fill({r.x, cy - 1, r.w * t, 2}, th.accent);
    float k = Anim(id, hv || active == id ? 1.f : 0.f);
    Fill({r.x + r.w * t - 2.5f, cy - 7 - 2 * k, 5, 14 + 4 * k}, Mix(th.text, th.accent, active == id ? 1.f : 0.f), 3);
    return changed;
}

bool Ui::Dropdown(uint64_t id, Rect r, const std::vector<std::wstring>& items, int* sel) {
    bool hv = Hover(r);
    if (hv) hand = true;
    float t = Anim(id, hv ? 1.f : 0.f);
    bool open = popup_.open && popup_.id == id;
    Fill(r, Mix(th.card2, th.hover, t), 8);
    if (open) Stroke(r, th.accent, 8);   // borderless until it opens
    std::wstring cur = *sel >= 0 && *sel < (int)items.size() ? items[*sel] : L"";
    Text({r.x + 12, r.y, r.w - 40, r.h}, cur, kBody, th.text);
    Icon(r.Right(32), open ? icon::Up : icon::Down, open ? th.accent : th.sub, kIconSmall);
    if (hv && pressed && !items.empty()) {
        popup_.open = true; popup_.id = id; popup_.items = items; popup_.sel = *sel; popup_.result = -1; popup_.t0 = NowMs();
        float ih = 32, ph = std::min<float>(items.size() * ih + 8, 10 * ih + 8);
        Rect s{r.x + ox_, r.B() + oy_ + 4, std::max(r.w, 160.f), ph};
        if (s.B() > h_ - 8) s.y = r.y + oy_ - ph - 4;
        if (s.y < 8) s.y = 8;
        popup_.r = s;
        pressed = false;
    }
    if (popup_.id == id && popup_.result >= 0) { *sel = popup_.result; popup_.result = -1; popup_.id = 0; return true; }
    return false;
}

void Ui::DrawPopups() {
    if (!popup_.open) return;
    float k = th.motion ? Ease((NowMs() - popup_.t0) / 150.f) : 1.f;
    if (k < 1) RequestFrame();
    Rect r = popup_.r;
    r.y -= (1 - k) * 6;
    float ih = 32;
    Fill({r.x, r.y + 6, r.w, r.h}, Hex(0, 0.4f * k), 10);
    Fill(r, th.card2, 10); Stroke(r, th.line, 10);
    int n = (int)popup_.items.size(), visible = std::min(n, 10);
    static int scroll = 0;
    if (r.Has(mx, my) && wheel != 0) scroll = std::clamp(scroll - (int)(wheel / std::fabs(wheel)), 0, std::max(0, n - visible));
    if (scroll > n - visible) scroll = std::max(0, n - visible);
    PushClip(r);
    for (int i = 0; i < visible; i++) {
        int it = i + scroll;
        Rect ir{r.x + 4, r.y + 4 + i * ih, r.w - 8, ih};
        bool hv = ir.Has(mx, my);
        if (hv) { Fill(ir, th.hover, 6); hand = true; }
        if (it == popup_.sel) Fill({ir.x, ir.y + 9, 2.5f, ih - 18}, th.accent, 1);
        Text({ir.x + 12 + (hv ? 2.f : 0.f), ir.y, ir.w - 20, ih}, popup_.items[it], kBody, it == popup_.sel ? th.text : Mix(th.text, th.sub, 0.3f));
        if (hv && pressed) { popup_.result = it; popup_.open = false; RequestFrame(0); }
    }
    PopClip();
}

bool Ui::TextInput(uint64_t id, Rect r, std::wstring* s, const std::wstring& placeholder, bool commit_on_enter) {
    bool hv = Hover(r);
    bool changed = false;
    if (hv) SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
    if (pressed) {
        if (hv) { if (focus != id) { focus = id; caret_ = s->size(); } caret_t0_ = NowMs(); }
        else if (focus == id) focus = 0;
    }
    // Save-on-Enter boxes type into edit_ (the caller's string is a fresh copy every frame, so typing into it was lost)
    // and hand it over when the box loses focus: Enter, a click anywhere else, another box. Esc throws it away.
    auto commit = [&] { if (edit_id_ != id) return; edit_id_ = 0; if (edit_ != *s) { *s = edit_; changed = true; } };
    if (commit_on_enter && focus == id && edit_id_ != id) { if (edit_id_) { pend_id_ = edit_id_; pend_ = edit_; } edit_id_ = id; edit_ = *s; }
    if (pend_id_ == id) { pend_id_ = 0; if (pend_ != *s) { *s = pend_; changed = true; } }
    if (commit_on_enter && focus != id) commit();
    std::wstring* v = commit_on_enter && edit_id_ == id ? &edit_ : s;
    bool f = focus == id;
    if (f) {
        caret_ = std::min(caret_, v->size());
        for (wchar_t c : chars) if (c >= 32 && c != 127) { v->insert(v->begin() + caret_++, c); changed = !commit_on_enter; }
        for (UINT k : keys) {
            if (k == VK_BACK && caret_ > 0) { v->erase(--caret_, 1); changed = !commit_on_enter; }
            else if (k == VK_DELETE && caret_ < v->size()) { v->erase(caret_, 1); changed = !commit_on_enter; }
            else if (k == VK_LEFT && caret_ > 0) caret_--;
            else if (k == VK_RIGHT && caret_ < v->size()) caret_++;
            else if (k == VK_HOME) caret_ = 0;
            else if (k == VK_END) caret_ = v->size();
            else if (k == 'V' && ctrl && OpenClipboard(hwnd_)) {
                if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
                    std::wstring p = (const wchar_t*)GlobalLock(h); GlobalUnlock(h);
                    p.erase(std::remove_if(p.begin(), p.end(), [](wchar_t c) { return c < 32; }), p.end());
                    v->insert(caret_, p); caret_ += p.size(); changed = !commit_on_enter;
                }
                CloseClipboard();
            } else if (k == VK_RETURN) { focus = 0; if (commit_on_enter) commit(); }
            else if (k == VK_ESCAPE) { focus = 0; if (edit_id_ == id) edit_id_ = 0; }
        }
        if (!keys.empty() || !chars.empty()) caret_t0_ = NowMs();
        RequestFrame(530);
    }
    Fill(r, f ? th.card : th.card2, 8);
    Stroke(r, f ? th.accent : hv ? Mix(th.line, th.text, 0.25f) : th.line, 8);
    Rect tr = r.Inset(10, 0);
    PushClip(tr);
    if (v->empty() && !f) Text(tr, placeholder, kBody, th.faint);
    else Text({tr.x, tr.y, 4000, tr.h}, *v, kBody, th.text);
    if (f && ((NowMs() - caret_t0_) / 530) % 2 == 0) {
        float cx = tr.x + TextWidth(v->substr(0, caret_), kBody);
        Fill({cx, r.y + 8, 2, r.h - 16}, th.accent);
    }
    PopClip();
    return changed;
}

// A choice of a few options as text tabs: a hairline baseline, the chosen one in full colour, an accent underline
// sliding between them.
bool Ui::Segmented(uint64_t id, Rect r, const std::vector<std::wstring>& items, int* sel) {
    size_t n = std::max<size_t>(1, items.size());
    float w = r.w / n;
    Line(r.x, r.B() - 0.5f, r.R(), r.B() - 0.5f, th.line);
    bool changed = false;
    for (size_t i = 0; i < items.size(); i++) {
        Rect c{r.x + w * i, r.y, w, r.h};
        bool hv = Hover(c), on = (int)i == *sel;
        if (hv) hand = true;
        if (hv && pressed && !on) { *sel = (int)i; changed = true; }
        float t = Anim(Id(id, i + 1), hv && !on ? 1.f : 0.f);
        if (t > 0) Fill({c.x + 2, c.y + 2, c.w - 4, c.h - 6}, Alpha(th.hover, 0.7f * t), 6);
        Text(c, items[i], on ? kBodyBold : kBody, on ? th.text : Mix(th.sub, th.text, t), kCenter);
    }
    if (items.empty()) return changed;
    int s = std::clamp(*sel, 0, (int)n - 1);
    float cx = Anim(id, r.x + w * (s + 0.5f), 18), uw = Anim(Id(id, 99), std::min(w - 12, TextWidth(items[s], kBodyBold) + 16), 18);
    Fill({cx - uw / 2, r.B() - 2, uw, 2}, th.accent);
    return changed;
}

void Ui::Toast(const std::wstring& s, bool error) {
    int64_t now = NowMs();
    toasts_.push_back({s, error, now + (error ? 5000 : 3000), now});
    if (toasts_.size() > 3) toasts_.erase(toasts_.begin());
    RequestFrame(0);
}

// Level meter as LED segments: green, then amber, then red at the top; a white tick holds the peak.
void Ui::Meter(Rect r, float level, float peak) {
    level = std::clamp(level, 0.f, 1.f); peak = std::clamp(peak, 0.f, 1.f);
    int n = std::max(4, (int)(r.w / 5));
    float gw = r.w / n;
    for (int i = 0; i < n; i++) {
        float p = (i + 0.5f) / n;
        Color c = p > 0.9f ? th.danger : p > 0.7f ? th.warn : th.ok;
        Fill({r.x + i * gw, r.y, gw - 1.5f, r.h}, p <= level ? c : th.card2, 1);
    }
    if (peak > 0.01f) Fill({r.x + r.w * peak - 1, r.y - 1, 2, r.h + 2}, Alpha(th.text, 0.85f));
}

void Ui::Progress(Rect r, float v) {
    Fill(r, th.card2, r.h / 2);
    v = std::clamp(v, 0.f, 1.f);
    if (v > 0) Fill({r.x, r.y, std::max(r.h, r.w * v), r.h}, th.accent, r.h / 2);
}

void Ui::DrawModal() {
    if (!modal_open_) return;
    float k = th.motion ? Ease((NowMs() - modal_t0_) / 220.f) : 1.f;
    if (k < 1) RequestFrame();
    Fill({0, 0, w_, h_}, Hex(0, 0.6f * k));
    float mw = std::min(460.f, w_ - 40), th_ = TextHeight(modal_.text, kBody, mw - 48);
    Rect r{(w_ - mw) / 2, (h_ - (th_ + 170)) / 2 + (1 - k) * 12, mw, th_ + 170};
    Fill(r, th.card, 14); Stroke(r, th.line, 14);
    Text({r.x + 24, r.y + 20, r.w - 48, 16}, modal_.danger ? L"CAREFUL" : L"CONFIRM", kLabel, modal_.danger ? th.danger : th.accent);
    Text({r.x + 24, r.y + 40, r.w - 48, 34}, modal_.title, kHeading, th.text);
    Text({r.x + 24, r.y + 80, r.w - 48, th_ + 4}, modal_.text, kBody, th.sub, kLeft, false, true);
    block_input = false;
    Rect ok{r.R() - 24 - 130, r.B() - 24 - 38, 130, 38}, cancel{ok.x - 10 - 110, ok.y, 110, 38};
    bool do_ok = false, do_cancel = false;
    if (modal_.danger) {
        bool hv = Hover(ok); if (hv) hand = true;
        Fill(ok, hv ? Mix(th.danger, Hex(0xFFFFFF), 0.12f) : th.danger, 8);
        Text(ok, modal_.ok, kBodyBold, Hex(0xFFFFFF), kCenter);
        do_ok = hv && pressed;
    } else do_ok = Button(Id(L"modal-ok"), ok, modal_.ok, 0, true);
    if (!modal_.cancel.empty()) do_cancel = Button(Id(L"modal-cancel"), cancel, modal_.cancel);
    if (KeyPressed(VK_ESCAPE)) do_cancel = true;
    if (KeyPressed(VK_RETURN)) do_ok = true;
    if (do_ok || do_cancel) {
        modal_open_ = false;
        auto cb = std::move(modal_.on_ok);
        modal_ = {};
        if (do_ok && cb) cb();
        RequestFrame(0);
    }
}

}  // namespace ui
