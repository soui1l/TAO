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
    const wchar_t* disp = HasFont(dw_.Get(), L"Segoe UI Variable Display") ? L"Segoe UI Variable Display" : L"Segoe UI";
    const wchar_t* icons = HasFont(dw_.Get(), L"Segoe Fluent Icons") ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets";
    struct F { const wchar_t* fam; float size; DWRITE_FONT_WEIGHT w; } fonts[kFontCount] = {
        {text, 14, DWRITE_FONT_WEIGHT_SEMI_BOLD}, {text, 14, DWRITE_FONT_WEIGHT_BOLD}, {text, 12, DWRITE_FONT_WEIGHT_SEMI_BOLD},
        {text, 12, DWRITE_FONT_WEIGHT_BOLD}, {disp, 26, DWRITE_FONT_WEIGHT_BOLD}, {disp, 17, DWRITE_FONT_WEIGHT_BOLD},
        {disp, 30, DWRITE_FONT_WEIGHT_EXTRA_BOLD}, {icons, 16, DWRITE_FONT_WEIGHT_NORMAL}, {icons, 12, DWRITE_FONT_WEIGHT_NORMAL},
        {icons, 28, DWRITE_FONT_WEIGHT_NORMAL}, {L"Consolas", 12, DWRITE_FONT_WEIGHT_NORMAL}};
    for (int i = 0; i < kFontCount; i++) {
        if (FAILED(dw_->CreateTextFormat(fonts[i].fam, nullptr, fonts[i].w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, fonts[i].size, L"en-us", &fmt_[i]))) return false;
        dw_->CreateEllipsisTrimmingSign(fmt_[i].Get(), &ellipsis_[i]);
    }
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic_));
    CreateTarget();
    LARGE_INTEGER q; QueryPerformanceCounter(&q); last_qpc_ = q.QuadPart;
    return true;
}

void Ui::CreateTarget() {
    dpi_ = (float)GetDpiForWindow(hwnd_);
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
    swap_->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0);
    CreateTarget();
}

void Ui::Shutdown() {
    if (dc_) dc_->SetTarget(nullptr);
    target_.Reset(); layout_.Reset(); brush_.Reset();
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
            float tw = std::min(320.f, TextWidth(tip_, kSmall) + 16);
            Rect r{std::min(tip_x_ + 12, w_ - tw - 6), tip_y_ + 20, tw, 26};
            if (r.B() > h_) r.y = tip_y_ - 32;
            Fill(r, th.card2, 8); Stroke(r, th.line, 8);
            Text(r.Inset(8, 0), tip_, kSmall, th.text);
        } else RequestFrame((int)(450 - (NowMs() - tip_since_)) + 5);
    } else shown_tip_.clear();
    // toasts, newest at the bottom
    int64_t now = NowMs();
    toasts_.erase(std::remove_if(toasts_.begin(), toasts_.end(), [&](const ToastMsg& t) { return t.until <= now; }), toasts_.end());
    float y = h_ - 24;
    for (auto it = toasts_.rbegin(); it != toasts_.rend(); ++it) {
        float a = std::min(1.f, (it->until - now) / 300.f);
        float tw = std::min(w_ - 40, TextWidth(it->text, kBody) + 48);
        Rect r{(w_ - tw) / 2, y - 40, tw, 40};
        Fill(r, Alpha(th.card2, a), 12); Stroke(r, Alpha(it->error ? th.danger : th.accent, a * 0.8f), 12);
        Icon(r.Left(36).Inset(4), it->error ? icon::Warning : icon::Check, Alpha(it->error ? th.danger : th.ok, a), kIconSmall);
        Text({r.x + 32, r.y, r.w - 40, r.h}, it->text, kBody, Alpha(th.text, a));
        y -= 48;
    }
    if (!toasts_.empty()) RequestFrame(toasts_.front().until - now < 300 ? 16 : 100);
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

void Ui::Fill(Rect r, Color c, float radius) {
    if (radius > 0) dc_->FillRoundedRectangle({R(r), radius, radius}, Brush(c));
    else dc_->FillRectangle(R(r), Brush(c));
}
void Ui::Stroke(Rect r, Color c, float radius, float width) {
    Rect s = r.Inset(width / 2);
    if (radius > 0) dc_->DrawRoundedRectangle({R(s), radius, radius}, Brush(c), width);
    else dc_->DrawRectangle(R(s), Brush(c), width);
}
void Ui::Gradient(Rect r, Color a, Color b, float radius, bool vertical) {
    D2D1_GRADIENT_STOP st[2] = {{0, C(a)}, {1, C(b)}};
    ComPtr<ID2D1GradientStopCollection> sc; dc_->CreateGradientStopCollection(st, 2, &sc);
    ComPtr<ID2D1LinearGradientBrush> g;
    D2D1_POINT_2F p1 = {r.x, r.y}, p2 = vertical ? D2D1_POINT_2F{r.x, r.B()} : D2D1_POINT_2F{r.R(), r.B()};
    dc_->CreateLinearGradientBrush({p1, p2}, sc.Get(), &g);
    if (radius > 0) dc_->FillRoundedRectangle({R(r), radius, radius}, g.Get()); else dc_->FillRectangle(R(r), g.Get());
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
    if (radius <= 0) { dc_->DrawBitmap(bmp, R(dst), opacity, D2D1_INTERPOLATION_MODE_LINEAR, &src); return; }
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
    if (fill_below) dc_->FillGeometry(g.Get(), Brush(Alpha(c, 0.18f)));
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
ComPtr<ID2D1Bitmap1> Ui::LoadBitmapRes(int res_id) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(res_id), (LPCWSTR)RT_RCDATA);
    if (!r || !wic_) return nullptr;
    HGLOBAL g = LoadResource(nullptr, r);
    ComPtr<IWICStream> st; wic_->CreateStream(&st);
    if (!st || FAILED(st->InitializeFromMemory((BYTE*)LockResource(g), SizeofResource(nullptr, r)))) return nullptr;
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(wic_->CreateDecoderFromStream(st.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &dec))) return nullptr;
    return FromDecoder(dc_.Get(), wic_.Get(), dec.Get(), 0);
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
    v += (target - v) * (1 - std::exp(-speed * dt_));
    if (std::fabs(target - v) < 0.002f) v = target; else RequestFrame();
    it->second = v;
    return v;
}

bool Ui::Button(uint64_t id, Rect r, const std::wstring& label, wchar_t glyph, bool primary, bool enabled) {
    bool hv = enabled && Hover(r);
    if (hv) hand = true;
    float t = Anim(id, hv ? (down ? 2.f : 1.f) : 0.f);
    if (primary) {
        Gradient(r, enabled ? th.accent : th.card2, enabled ? Mix(th.accent, th.accent2, 0.55f) : th.card2, 8);
        if (t > 0) Fill(r, Hex(0xFFFFFF, 0.08f * std::min(t, 1.f)), 10);
    } else {
        Fill(r, Mix(th.card2, th.hover, std::min(t, 1.f)), 10);
        Stroke(r, th.line, 10);
    }
    Color tc = enabled ? (primary ? Hex(0xFFFFFF) : th.text) : th.faint;
    float lw = label.empty() ? 0 : TextWidth(label, kBodyBold);
    float gw = glyph ? 22 : 0, total = lw + gw, x = r.x + (r.w - total) / 2;
    if (glyph) Icon({x, r.y, 18, r.h}, glyph, tc, kIconSmall);
    if (!label.empty()) Text({x + gw, r.y, r.w - (x + gw - r.x), r.h}, label, kBodyBold, tc);
    return hv && pressed;
}

bool Ui::IconButton(uint64_t id, Rect r, wchar_t glyph, const std::wstring& tip, bool on, bool enabled) {
    bool hv = enabled && Hover(r);
    if (hv) { hand = true; if (!tip.empty()) Tooltip(tip); }
    float t = Anim(id, hv ? 1.f : 0.f);
    if (on) Fill(r, Alpha(th.accent, 0.22f), 10);
    if (t > 0) Fill(r, Alpha(th.hover, t), 10);
    Icon(r, glyph, enabled ? (on ? th.accent : th.text) : th.faint, r.h >= 34 ? kIcon : kIconSmall);
    return hv && pressed;
}

bool Ui::Toggle(uint64_t id, Rect r, bool* v) {
    Rect p{r.x, r.y + (r.h - 22) / 2, 42, 22};
    bool hv = Hover(p);
    if (hv) hand = true;
    bool changed = false;
    if (hv && pressed) { *v = !*v; changed = true; }
    float t = Anim(id, *v ? 1.f : 0.f, 18);
    Fill(p, Mix(th.card2, th.accent, t), 11);
    if (t < 1) Stroke(p, Alpha(th.line, 1 - t), 11);
    Circle(p.x + 11 + t * 20, p.y + 11, 7.5f, Mix(th.sub, Hex(0xFFFFFF), t));
    return changed;
}

bool Ui::Checkbox(uint64_t id, Rect r, bool* v, const std::wstring& label) {
    Rect b{r.x, r.y + (r.h - 18) / 2, 18, 18};
    bool hv = Hover(r);
    if (hv) hand = true;
    bool changed = hv && pressed;
    if (changed) *v = !*v;
    float t = Anim(id, *v ? 1.f : 0.f, 20);
    Fill(b, Mix(th.card2, th.accent, t), 4);
    if (t < 1) Stroke(b, th.line, 4);
    if (*v) Icon(b, icon::Check, Alpha(Hex(0xFFFFFF), t), kIconSmall);
    Text({r.x + 26, r.y, r.w - 26, r.h}, label, kBody, th.text);
    return changed;
}

bool Ui::Slider(uint64_t id, Rect r, float* v, float lo, float hi, float step) {
    float cy = r.y + r.h / 2;
    bool hv = Hover(r);
    if (hv) hand = true;
    if (hv && pressed) active = id;
    bool changed = false;
    if (active == id && down) {
        float t = std::clamp((mx - ox_ - r.x) / r.w, 0.f, 1.f), nv = lo + t * (hi - lo);
        if (step > 0) nv = lo + std::round((nv - lo) / step) * step;
        if (nv != *v) { *v = nv; changed = true; }
    }
    float t = hi > lo ? std::clamp((*v - lo) / (hi - lo), 0.f, 1.f) : 0;
    Fill({r.x, cy - 2, r.w, 4}, th.card2, 2);
    Gradient({r.x, cy - 2, r.w * t, 4}, th.accent, th.accent2, 2);
    float k = Anim(id, hv || active == id ? 1.f : 0.f);
    Circle(r.x + r.w * t, cy, 7 + k * 1.5f, Hex(0xFFFFFF));
    return changed;
}

bool Ui::Dropdown(uint64_t id, Rect r, const std::vector<std::wstring>& items, int* sel) {
    bool hv = Hover(r);
    if (hv) hand = true;
    float t = Anim(id, hv ? 1.f : 0.f);
    Fill(r, Mix(th.card2, th.hover, t), 10); Stroke(r, popup_.open && popup_.id == id ? th.accent : th.line, 10);
    std::wstring cur = *sel >= 0 && *sel < (int)items.size() ? items[*sel] : L"";
    Text({r.x + 12, r.y, r.w - 40, r.h}, cur, kBody, th.text);
    Icon(r.Right(32), icon::Down, th.sub, kIconSmall);
    if (hv && pressed && !items.empty()) {
        popup_.open = true; popup_.id = id; popup_.items = items; popup_.sel = *sel; popup_.result = -1;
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
    Rect r = popup_.r;
    float ih = 32;
    Fill({r.x + 2, r.y + 4, r.w, r.h}, Hex(0, 0.35f), 12);
    Fill(r, th.card2, 12); Stroke(r, th.line, 12);
    int n = (int)popup_.items.size(), visible = std::min(n, 10);
    static int scroll = 0;
    if (r.Has(mx, my) && wheel != 0) scroll = std::clamp(scroll - (int)(wheel / std::fabs(wheel)), 0, std::max(0, n - visible));
    if (scroll > n - visible) scroll = std::max(0, n - visible);
    PushClip(r);
    for (int i = 0; i < visible; i++) {
        int k = i + scroll;
        Rect ir{r.x + 4, r.y + 4 + i * ih, r.w - 8, ih};
        bool hv = ir.Has(mx, my);
        if (hv) { Fill(ir, th.hover, 8); hand = true; }
        if (k == popup_.sel) Fill({ir.x, ir.y + 8, 3, ih - 16}, th.accent, 1.5f);
        Text(ir.Inset(10, 0), popup_.items[k], kBody, k == popup_.sel ? th.text : Mix(th.text, th.sub, 0.25f));
        if (hv && pressed) { popup_.result = k; popup_.open = false; RequestFrame(0); }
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
    Fill(r, f ? th.card : th.card2, 10);
    Stroke(r, f ? th.accent : th.line, 10);
    Rect tr = r.Inset(10, 0);
    PushClip(tr);
    if (v->empty() && !f) Text(tr, placeholder, kBody, th.faint);
    else Text({tr.x, tr.y, 4000, tr.h}, *v, kBody, th.text);
    if (f && ((NowMs() - caret_t0_) / 530) % 2 == 0) {
        float cx = tr.x + TextWidth(v->substr(0, caret_), kBody);
        Line(cx, r.y + 8, cx, r.B() - 8, th.text, 1.2f);
    }
    PopClip();
    return changed;
}

bool Ui::Segmented(uint64_t id, Rect r, const std::vector<std::wstring>& items, int* sel) {
    Fill(r, th.card2, 11); Stroke(r, th.line, 11);
    float w = r.w / std::max<size_t>(1, items.size());
    float x = Anim(id, r.x + 3 + w * *sel, 18);
    Gradient({x, r.y + 3, w - 6, r.h - 6}, Alpha(th.accent, 0.9f), Alpha(Mix(th.accent, th.accent2, 0.5f), 0.9f), 7);
    bool changed = false;
    for (size_t i = 0; i < items.size(); i++) {
        Rect c{r.x + w * i, r.y, w, r.h};
        bool hv = Hover(c);
        if (hv) hand = true;
        if (hv && pressed && (int)i != *sel) { *sel = (int)i; changed = true; }
        Text(c, items[i], kBodyBold, (int)i == *sel ? Hex(0xFFFFFF) : th.sub, kCenter);
    }
    return changed;
}

void Ui::Toast(const std::wstring& s, bool error) {
    toasts_.push_back({s, error, NowMs() + (error ? 5000 : 3000)});
    if (toasts_.size() > 3) toasts_.erase(toasts_.begin());
    RequestFrame(0);
}

void Ui::Meter(Rect r, float level, float peak) {
    Fill(r, th.card2, r.h / 2);
    level = std::clamp(level, 0.f, 1.f); peak = std::clamp(peak, 0.f, 1.f);
    Color c = level > 0.9f ? th.danger : level > 0.7f ? th.warn : th.ok;
    if (level > 0.003f) Fill({r.x, r.y, std::max(r.h, r.w * level), r.h}, c, r.h / 2);
    if (peak > 0.01f) Fill({r.x + r.w * peak - 1.5f, r.y, 3, r.h}, Hex(0xFFFFFF, 0.85f), 1);
}

void Ui::Progress(Rect r, float v) {
    Fill(r, th.card2, r.h / 2);
    v = std::clamp(v, 0.f, 1.f);
    if (v > 0) Gradient({r.x, r.y, std::max(r.h, r.w * v), r.h}, th.accent, th.accent2, r.h / 2);
}

void Ui::DrawModal() {
    if (!modal_open_) return;
    Fill({0, 0, w_, h_}, Hex(0, 0.55f));
    float mw = std::min(460.f, w_ - 40), th_ = TextHeight(modal_.text, kBody, mw - 48);
    Rect r{(w_ - mw) / 2, (h_ - (th_ + 150)) / 2, mw, th_ + 150};
    Fill(r, th.card, 18); Stroke(r, th.line, 18);
    Text({r.x + 24, r.y + 20, r.w - 48, 30}, modal_.title, kHeading, th.text);
    Text({r.x + 24, r.y + 58, r.w - 48, th_ + 4}, modal_.text, kBody, th.sub, kLeft, false, true);
    block_input = false;
    Rect ok{r.R() - 24 - 130, r.B() - 24 - 38, 130, 38}, cancel{ok.x - 10 - 110, ok.y, 110, 38};
    bool do_ok = false, do_cancel = false;
    if (modal_.danger) {
        bool hv = Hover(ok); if (hv) hand = true;
        Fill(ok, hv ? Mix(th.danger, Hex(0xFFFFFF), 0.1f) : th.danger, 10);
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
