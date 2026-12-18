// Synthetic "game" for recorder-impact benchmarks: borderless fullscreen D3D11 on the primary monitor, flip model,
// uncapped (tearing), GPU-heavy pixel shader. Writes every frame's QPC timestamp so the harness can slice phases.
//   TaoBenchGame.exe <out.bin> [shader_iterations=256]
// Stops when the window gets WM_CLOSE (harness sends it).
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_5.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <algorithm>
using Microsoft::WRL::ComPtr;

static const char* kShader = R"(
cbuffer C : register(b0) { float t; float iters; float2 res; };
float4 vs(uint id : SV_VertexID) : SV_Position { float2 p = float2((id << 1) & 2, id & 2); return float4(p * float2(2, -2) + float2(-1, 1), 0, 1); }
float4 ps(float4 pos : SV_Position) : SV_Target {
    float2 uv = pos.xy / res; float3 c = 0;
    for (int i = 0; i < (int)iters; i++) { float f = i * 0.013 + t; c += 0.5 + 0.5 * cos(f + uv.xyx * 6.0 + float3(0, 2, 4)) * sin(uv.y * 9.0 + f); }
    return float4(c / iters, 1);
})";

static bool g_quit = false;
static LRESULT CALLBACK Wnd(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_CLOSE || m == WM_DESTROY) { g_quit = true; return 0; }
    return DefWindowProcW(h, m, w, l);
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) return 2;
    float iters = argc > 2 ? (float)_wtof(argv[2]) : 256.f;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // argv[3] = display: 1 = main display, 2.. = the others left to right (same numbering as TAO's monitor= setting).
    std::vector<HMONITOR> mons;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM l) -> BOOL { ((std::vector<HMONITOR>*)l)->push_back(m); return TRUE; }, (LPARAM)&mons);
    HMONITOR prim = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    auto rc = [](HMONITOR m) { MONITORINFO i{sizeof i}; GetMonitorInfoW(m, &i); return i.rcMonitor; };
    std::stable_sort(mons.begin(), mons.end(), [&](HMONITOR a, HMONITOR b) {
        if ((a == prim) != (b == prim)) return a == prim;
        return rc(a).left != rc(b).left ? rc(a).left < rc(b).left : rc(a).top < rc(b).top;
    });
    int want = argc > 3 ? _wtoi(argv[3]) : 1;
    HMONITOR mon = want >= 1 && want <= (int)mons.size() ? mons[want - 1] : prim;
    MONITORINFO mi{sizeof mi}; GetMonitorInfoW(mon, &mi);
    int W = mi.rcMonitor.right - mi.rcMonitor.left, H = mi.rcMonitor.bottom - mi.rcMonitor.top;
    WNDCLASSW wc{}; wc.lpfnWndProc = Wnd; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"TaoBenchGame";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"TAO Bench Game", WS_POPUP | WS_VISIBLE, mi.rcMonitor.left, mi.rcMonitor.top, W, H,
                                nullptr, nullptr, wc.hInstance, nullptr);

    ComPtr<IDXGIFactory5> fac; CreateDXGIFactory1(IID_PPV_ARGS(&fac));
    BOOL tearing = FALSE; fac->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof tearing);
    // Render on the GPU that drives the primary monitor (same as a real game would by default on a MUX laptop).
    ComPtr<IDXGIAdapter1> ad, pick;
    for (UINT i = 0; !pick && fac->EnumAdapters1(i, &ad) != DXGI_ERROR_NOT_FOUND; i++) {
        ComPtr<IDXGIOutput> o;
        for (UINT j = 0; ad->EnumOutputs(j, &o) != DXGI_ERROR_NOT_FOUND; j++) { DXGI_OUTPUT_DESC d; o->GetDesc(&d); if (d.Monitor == mon) pick = ad; }
    }
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    if (FAILED(D3D11CreateDevice(pick.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) return 3;
    DXGI_SWAP_CHAIN_DESC1 sd{}; sd.Width = W; sd.Height = H; sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 3; sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.Flags = tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    ComPtr<IDXGISwapChain1> sc;
    if (FAILED(fac->CreateSwapChainForHwnd(dev.Get(), hwnd, &sd, nullptr, nullptr, &sc))) return 4;
    ComPtr<ID3D11Texture2D> bb; sc->GetBuffer(0, IID_PPV_ARGS(&bb));
    ComPtr<ID3D11RenderTargetView> rtv; dev->CreateRenderTargetView(bb.Get(), nullptr, &rtv);

    ComPtr<ID3DBlob> vsb, psb, err;
    if (FAILED(D3DCompile(kShader, strlen(kShader), nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vsb, &err)) ||
        FAILED(D3DCompile(kShader, strlen(kShader), nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &psb, &err))) return 5;
    ComPtr<ID3D11VertexShader> vs; dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs);
    ComPtr<ID3D11PixelShader> ps; dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps);
    struct { float t, iters, w, h; } cb{0, iters, (float)W, (float)H};
    D3D11_BUFFER_DESC bd{sizeof cb, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER};
    ComPtr<ID3D11Buffer> cbuf; dev->CreateBuffer(&bd, nullptr, &cbuf);
    D3D11_VIEWPORT vp{0, 0, (float)W, (float)H, 0, 1};

    std::vector<int64_t> stamps; stamps.reserve(1 << 21);
    LARGE_INTEGER q;
    while (!g_quit) {
        MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        cb.t += 0.01f;
        ctx->UpdateSubresource(cbuf.Get(), 0, nullptr, &cb, 0, 0);
        ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
        ctx->RSSetViewports(1, &vp);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs.Get(), nullptr, 0); ctx->PSSetShader(ps.Get(), nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, cbuf.GetAddressOf());
        ctx->Draw(3, 0);
        sc->Present(0, tearing ? DXGI_PRESENT_ALLOW_TEARING : 0);
        QueryPerformanceCounter(&q); stamps.push_back(q.QuadPart);
    }
    if (FILE* f = _wfopen(argv[1], L"wb")) { fwrite(stamps.data(), 8, stamps.size(), f); fclose(f); }
    return 0;
}
