// Keyboard + mouse drawn into the recorded video (Settings > Overlay > Keyboard & mouse in clips). Never on screen.
// D2D draws the panel into a small BGRA texture only when a key or the style changes; each encoded frame then gets it
// blended onto its NV12 planes by two tiny GPU draws (luma, then the half-size chroma plane): microseconds per frame.
#include "common.h"
#include <d2d1_3.h>
#include <dwrite.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cwchar>

namespace {
struct Key { const wchar_t* label; float x, y, w; int vk; };   // position/width in key units
const Key kKeys[] = {
    {L"1", 1, 0, 1, '1'}, {L"2", 2, 0, 1, '2'}, {L"3", 3, 0, 1, '3'}, {L"4", 4, 0, 1, '4'},
    {L"TAB", 0, 1, 1.5f, VK_TAB}, {L"Q", 1.5f, 1, 1, 'Q'}, {L"W", 2.5f, 1, 1, 'W'}, {L"E", 3.5f, 1, 1, 'E'}, {L"R", 4.5f, 1, 1, 'R'},
    {L"SHIFT", 0, 2, 1.75f, VK_SHIFT}, {L"A", 1.75f, 2, 1, 'A'}, {L"S", 2.75f, 2, 1, 'S'}, {L"D", 3.75f, 2, 1, 'D'}, {L"F", 4.75f, 2, 1, 'F'},
    {L"CTRL", 0, 3, 1.5f, VK_CONTROL}, {L"ALT", 1.5f, 3, 1.25f, VK_MENU}, {L"SPACE", 2.75f, 3, 3, VK_SPACE},
};
constexpr int kNumKeys = sizeof(kKeys) / sizeof(kKeys[0]);
const int kMouse[] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2};   // bits kNumKeys.. (physical buttons)
constexpr float kU = 36, kGap = 4, kPad = 10, kKbW = 5.75f * kU - kGap, kMouseW = 2.4f * kU, kH = 4 * kU - kGap;  // DIPs at 1080p

D2D1_COLOR_F Col(const std::wstring& hex, float a = 1) {
    uint32_t v = wcstoul(hex.c_str(), nullptr, 16);
    return {((v >> 16) & 255) / 255.f, ((v >> 8) & 255) / 255.f, (v & 255) / 255.f, a};
}
float Lum(D2D1_COLOR_F c) { return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b; }
D2D1_COLOR_F Mix(D2D1_COLOR_F a, D2D1_COLOR_F b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, 1}; }

// Premultiplied BGRA panel -> BT.709 limited-range Y and CbCr, blended "over" the frame (ONE, INV_SRC_ALPHA).
const char kHlsl[] = R"(
cbuffer C : register(b0) { float4 rect; };
Texture2D t : register(t0); SamplerState s : register(s0);
struct V { float4 p : SV_Position; float2 uv : TEXCOORD; };
V vs(uint id : SV_VertexID) { float2 q = float2(id & 1, id >> 1); V o; o.p = float4(lerp(rect.xy, rect.zw, q), 0, 1); o.uv = q; return o; }
float4 ps_y(V i) : SV_Target { float4 c = t.Sample(s, i.uv); return float4(dot(c.rgb, float3(0.18259, 0.61423, 0.06201)) + c.a * 0.06275, 0, 0, c.a); }
float4 ps_uv(V i) : SV_Target { float4 c = t.Sample(s, i.uv);
    return float4(dot(c.rgb, float3(-0.10064, -0.33857, 0.43922)) + c.a * 0.50196, dot(c.rgb, float3(0.43922, -0.39894, -0.04027)) + c.a * 0.50196, 0, c.a); }
)";
}  // namespace

uint32_t InputHeld() {
    uint32_t m = 0;
    for (int i = 0; i < kNumKeys; i++) if (GetAsyncKeyState(kKeys[i].vk) & 0x8000) m |= 1u << i;
    for (int i = 0; i < 5; i++) if (GetAsyncKeyState(kMouse[i]) & 0x8000) m |= 1u << (kNumKeys + i);
    return m;
}

void InputPanelSize(const InputStyle& st, float s, float* w, float* h) {
    float k = s * st.scale / 100.f;
    float cw = (st.keys ? kKbW : 0) + (st.mouse ? kMouseW : 0) + (st.keys && st.mouse ? 12 : 0);
    *w = st.On() ? (cw + 2 * kPad) * k : 0;
    *h = st.On() ? (kH + 2 * kPad) * k : 0;
}

void DrawInputPanel(ID2D1DeviceContext* dc, IDWriteFactory* dw, float x, float y, float s, const InputStyle& st, uint32_t held) {
    if (!st.On()) return;
    float k = s * st.scale / 100.f, w, h;
    InputPanelSize(st, s, &w, &h);
    D2D1_COLOR_F key = Col(st.key), press = Col(st.press), text = Col(st.text);
    D2D1_COLOR_F ptext = Lum(press) > 0.6f && Lum(text) > 0.6f ? D2D1_COLOR_F{0.08f, 0.08f, 0.09f, 1} : text;  // readable on light presses
    ComPtr<ID2D1SolidColorBrush> b;
    if (FAILED(dc->CreateSolidColorBrush(Col(st.bg, st.bg_op / 100.f), &b))) return;
    if (st.bg_op > 0) dc->FillRoundedRectangle({{x, y, x + w, y + h}, 12 * k, 12 * k}, b.Get());
    float ox = x + kPad * k, oy = y + kPad * k, u = kU * k, g = kGap * k;
    if (st.keys) {
        ComPtr<IDWriteTextFormat> tf;
        dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 0.3f * u, L"", &tf);
        if (tf) { tf->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER); tf->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); }
        for (int i = 0; i < kNumKeys; i++) {
            const Key& kk = kKeys[i];
            bool on = held >> i & 1;
            D2D1_RECT_F r{ox + kk.x * u, oy + kk.y * u, ox + (kk.x + kk.w) * u - g, oy + (kk.y + 1) * u - g};
            b->SetColor(on ? press : key);
            dc->FillRoundedRectangle({r, 0.16f * u, 0.16f * u}, b.Get());
            b->SetColor(on ? ptext : text);
            if (tf) dc->DrawText(kk.label, (UINT32)wcslen(kk.label), tf.Get(), r, b.Get());
        }
        ox += kKbW * k + 12 * k;
    }
    if (st.mouse) {
        float mw = kMouseW * k, mh = kH * k, bh = mh * 0.42f, ww = 0.34f * u, cx = ox + mw / 2;
        ComPtr<ID2D1Factory> f; dc->GetFactory(&f);
        ComPtr<ID2D1RoundedRectangleGeometry> body;
        if (FAILED(f->CreateRoundedRectangleGeometry({{ox, oy, ox + mw, oy + mh}, mw * 0.45f, mw * 0.45f}, &body))) return;
        auto part = [&](D2D1_RECT_F r, D2D1_COLOR_F c) { b->SetColor(c); dc->FillRectangle(r, b.Get()); };
        auto bit = [&](int i) { return (held >> (kNumKeys + i) & 1) != 0; };
        D2D1_COLOR_F side = Mix(key, text, 0.25f);
        dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), body.Get()), nullptr);   // buttons follow the body's curve
        part({ox, oy, cx - ww / 2 - g, oy + bh}, bit(0) ? press : key);                     // left button
        part({cx + ww / 2 + g, oy, ox + mw, oy + bh}, bit(1) ? press : key);                // right button
        part({ox, oy + bh + g, ox + mw, oy + mh}, key);                                     // palm
        part({ox + 0.14f * u, oy + bh + g + 0.25f * u, ox + 0.34f * u, oy + bh + g + 0.7f * u}, bit(4) ? press : side);   // forward
        part({ox + 0.14f * u, oy + bh + g + 0.85f * u, ox + 0.34f * u, oy + bh + g + 1.3f * u}, bit(3) ? press : side);   // back
        dc->PopLayer();
        b->SetColor(bit(2) ? press : side);                                                 // wheel
        dc->FillRoundedRectangle({{cx - ww / 2, oy + 0.3f * u, cx + ww / 2, oy + bh - 0.3f * u}, ww / 2, ww / 2}, b.Get());
    }
}

// ------------------------------------------------------------------ GPU: panel texture blended into the NV12 frame

struct InputViz {
    std::mutex m;
    InputStyle next, st;
    int ver = 1, seen = 0;
    uint32_t drawn = ~0u;
    bool broken = false;
    ComPtr<ID2D1Factory1> f; ComPtr<ID2D1Device> d2d; ComPtr<ID2D1DeviceContext> dc; ComPtr<IDWriteFactory> dw;
    ComPtr<ID3D11Texture2D> tex; ComPtr<ID2D1Bitmap1> target; ComPtr<ID3D11ShaderResourceView> srv;
    UINT tw = 0, th = 0;
    ComPtr<ID3D11VertexShader> vs; ComPtr<ID3D11PixelShader> psy, psuv; ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11SamplerState> smp; ComPtr<ID3D11BlendState> blend; ComPtr<ID3D11RasterizerState> rs;
    ComPtr<ID3DDeviceContextState> state;   // our own pipeline state: never disturbs the encoder's use of the context
    struct Rt { ID3D11Texture2D* tex; ComPtr<ID3D11RenderTargetView> y, uv; };
    std::vector<Rt> rts;

    HRESULT Init(ID3D11Device* dev) {
        UINT fs = 0;
        if (FAILED(dev->CheckFormatSupport(DXGI_FORMAT_NV12, &fs)) || !(fs & D3D11_FORMAT_SUPPORT_RENDER_TARGET)) return E_NOTIMPL;
        auto compile = [&](const char* entry, const char* target, ComPtr<ID3DBlob>& out) {
            ComPtr<ID3DBlob> err;
            HRESULT hr = D3DCompile(kHlsl, sizeof(kHlsl) - 1, "inputviz", nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &out, &err);
            if (FAILED(hr) && err) Log("input overlay shader: %s", (const char*)err->GetBufferPointer());
            return hr;
        };
        ComPtr<ID3DBlob> bv, by, buv;
        HR(compile("vs", "vs_4_0", bv)); HR(compile("ps_y", "ps_4_0", by)); HR(compile("ps_uv", "ps_4_0", buv));
        HR(dev->CreateVertexShader(bv->GetBufferPointer(), bv->GetBufferSize(), nullptr, &vs));
        HR(dev->CreatePixelShader(by->GetBufferPointer(), by->GetBufferSize(), nullptr, &psy));
        HR(dev->CreatePixelShader(buv->GetBufferPointer(), buv->GetBufferSize(), nullptr, &psuv));
        D3D11_BUFFER_DESC bd{16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER};
        HR(dev->CreateBuffer(&bd, nullptr, &cb));
        D3D11_SAMPLER_DESC sd{D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP};
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        HR(dev->CreateSamplerState(&sd, &smp));
        D3D11_BLEND_DESC bl{};
        bl.RenderTarget[0] = {TRUE, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD,
                              D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
        HR(dev->CreateBlendState(&bl, &blend));
        D3D11_RASTERIZER_DESC rd{D3D11_FILL_SOLID, D3D11_CULL_NONE};
        rd.DepthClipEnable = TRUE;
        HR(dev->CreateRasterizerState(&rd, &rs));
        ComPtr<ID3D11Device1> d1; HR(dev->QueryInterface(IID_PPV_ARGS(&d1)));
        D3D_FEATURE_LEVEL fl = dev->GetFeatureLevel();
        HR(d1->CreateDeviceContextState(0, &fl, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device), nullptr, &state));
        HR(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, f.GetAddressOf()));
        ComPtr<IDXGIDevice> dx; HR(dev->QueryInterface(IID_PPV_ARGS(&dx)));
        HR(f->CreateDevice(dx.Get(), &d2d));
        HR(d2d->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc));
        dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);   // ClearType needs an opaque target
        return DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)dw.GetAddressOf());
    }

    HRESULT Resize(ID3D11Device* dev, UINT w, UINT h) {
        target.Reset(); srv.Reset(); tex.Reset(); tw = th = 0;
        D3D11_TEXTURE2D_DESC td{w, h, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT,
                                D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
        HR(dev->CreateTexture2D(&td, nullptr, &tex));
        HR(dev->CreateShaderResourceView(tex.Get(), nullptr, &srv));
        ComPtr<IDXGISurface> surf; HR(tex.As(&surf));
        auto bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                          D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        HR(dc->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &target));
        tw = w; th = h;
        return S_OK;
    }

    Rt* Views(ID3D11Device* dev, ID3D11Texture2D* t) {
        for (auto& r : rts) if (r.tex == t) return &r;
        Rt r{t};
        D3D11_RENDER_TARGET_VIEW_DESC vy{DXGI_FORMAT_R8_UNORM, D3D11_RTV_DIMENSION_TEXTURE2D}, vuv{DXGI_FORMAT_R8G8_UNORM, D3D11_RTV_DIMENSION_TEXTURE2D};
        if (FAILED(dev->CreateRenderTargetView(t, &vy, &r.y)) || FAILED(dev->CreateRenderTargetView(t, &vuv, &r.uv))) return nullptr;
        if (rts.size() >= 16) rts.clear();   // the engine only ever hands us its few pool textures
        rts.push_back(std::move(r));
        return &rts.back();
    }
};

void InputVizDeleter::operator()(InputViz* v) const { delete v; }
InputViz* NewInputViz(const InputStyle& st) { auto v = new InputViz; v->next = st; return v; }
void InputVizStyle(InputViz* v, const InputStyle& st) { std::lock_guard<std::mutex> l(v->m); v->next = st; v->ver++; }

bool InputVizDraw(InputViz* v, ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* nv12, int W, int H) {
    {
        std::lock_guard<std::mutex> l(v->m);
        if (v->ver != v->seen) { v->st = v->next; v->seen = v->ver; v->drawn = ~0u; }
    }
    if (!v->st.On() || v->broken) return false;
    if (!v->vs) {
        if (HRESULT hr = v->Init(dev); FAILED(hr)) {
            v->broken = true;
            Log("input overlay unavailable on this GPU (0x%08lx): clips are recorded without it", (unsigned long)hr);
            return false;
        }
    }
    float s = H / 1080.f, pw, ph;
    InputPanelSize(v->st, s, &pw, &ph);
    UINT tw = std::min<UINT>(((UINT)ceilf(pw) + 1) & ~1u, W), th = std::min<UINT>(((UINT)ceilf(ph) + 1) & ~1u, H);
    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&mt)))) mt->Enter();   // the encoder uses this device from its own threads
    bool ok = true;
    if ((tw != v->tw || th != v->th) && FAILED(v->Resize(dev, tw, th))) ok = false;
    uint32_t held = InputHeld();
    if (ok && held != v->drawn) {
        v->dc->SetTarget(v->target.Get());
        v->dc->BeginDraw();
        v->dc->Clear(D2D1::ColorF(0, 0, 0, 0));
        DrawInputPanel(v->dc.Get(), v->dw.Get(), 0, 0, s, v->st, held);
        ok = SUCCEEDED(v->dc->EndDraw());
        v->dc->SetTarget(nullptr);
        v->drawn = ok ? held : ~0u;
    }
    InputViz::Rt* rt = ok ? v->Views(dev, nv12) : nullptr;
    ComPtr<ID3D11DeviceContext1> c1;
    if (rt && SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&c1)))) {
        float m = std::round(24 * s);
        int px = ((v->st.pos & 1) ? W - (int)tw - (int)m : (int)m) & ~1, py = ((v->st.pos & 2) ? H - (int)th - (int)m : (int)m) & ~1;
        px = std::max(0, px); py = std::max(0, py);
        float rect[4] = {px * 2.f / W - 1, 1 - py * 2.f / H, (px + tw) * 2.f / W - 1, 1 - (py + th) * 2.f / H};
        ComPtr<ID3DDeviceContextState> prev;
        c1->SwapDeviceContextState(v->state.Get(), &prev);
        c1->UpdateSubresource(v->cb.Get(), 0, nullptr, rect, 0, 0);
        c1->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        c1->IASetInputLayout(nullptr);
        c1->VSSetShader(v->vs.Get(), nullptr, 0);
        c1->VSSetConstantBuffers(0, 1, v->cb.GetAddressOf());
        c1->PSSetShaderResources(0, 1, v->srv.GetAddressOf());
        c1->PSSetSamplers(0, 1, v->smp.GetAddressOf());
        c1->OMSetBlendState(v->blend.Get(), nullptr, 0xFFFFFFFF);
        c1->RSSetState(v->rs.Get());
        D3D11_VIEWPORT vp{0, 0, (float)W, (float)H, 0, 1};
        c1->OMSetRenderTargets(1, rt->y.GetAddressOf(), nullptr);
        c1->RSSetViewports(1, &vp);
        c1->PSSetShader(v->psy.Get(), nullptr, 0);
        c1->Draw(4, 0);
        vp.Width = W / 2.f; vp.Height = H / 2.f;   // chroma plane: half size, the sampler averages each 2x2
        c1->OMSetRenderTargets(1, rt->uv.GetAddressOf(), nullptr);
        c1->RSSetViewports(1, &vp);
        c1->PSSetShader(v->psuv.Get(), nullptr, 0);
        c1->Draw(4, 0);
        ID3D11ShaderResourceView* none = nullptr;
        c1->PSSetShaderResources(0, 1, &none);
        c1->OMSetRenderTargets(0, nullptr, nullptr);
        c1->SwapDeviceContextState(prev.Get(), nullptr);
    }
    if (mt) mt->Leave();
    return ok;
}
