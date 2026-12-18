// C++ side of the C++-vs-Rust test. Hot loop must stay identical to ../rust/src/main.rs.
// Loop: Desktop Duplication frame -> GPU VideoProcessor BGRA->NV12 1080p -> release. Self-reports CPU + RAM as JSON.
//   capbench.exe 30          run 30 s
//   capbench.exe --animate   full-refresh animated window (shared screen load for both runs)
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <psapi.h>
#include <dwmapi.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#pragma comment(lib, "d3d11")
#pragma comment(lib, "dxgi")
#pragma comment(lib, "dwmapi")
#pragma comment(lib, "user32")
#pragma comment(lib, "gdi32")
using Microsoft::WRL::ComPtr;

static int animate() {
    WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"taoanim";
    RegisterClassW(&wc);
    HWND h = CreateWindowExW(WS_EX_TOPMOST, L"taoanim", L"anim", WS_POPUP | WS_VISIBLE, 100, 100, 600, 600, nullptr, nullptr, wc.hInstance, nullptr);
    for (unsigned t = 0;; t++) {
        MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { if (m.message == WM_QUIT) return 0; DispatchMessageW(&m); }
        HDC dc = GetDC(h);
        HBRUSH b = CreateSolidBrush(RGB(t * 7, t * 3, 255 - t * 5));
        RECT r{0, 0, 600, 600}; FillRect(dc, &r, b); DeleteObject(b);
        ReleaseDC(h, dc);
        DwmFlush();  // one update per compositor refresh
    }
}

int main(int argc, char** argv) {
    if (argc > 1 && !strcmp(argv[1], "--animate")) return animate();
    // --duponly N: hold a duplication and acquire/release at 60 Hz, no GPU work. Isolates the cost of
    // "someone is duplicating the screen" (DWM composition) from the cost of converting/encoding.
    bool duponly = argc > 2 && !strcmp(argv[1], "--duponly");
    int seconds = duponly ? atoi(argv[2]) : argc > 1 ? atoi(argv[1]) : 30;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    ComPtr<IDXGIFactory1> fac; CreateDXGIFactory1(IID_PPV_ARGS(&fac));
    ComPtr<IDXGIAdapter1> ad; ComPtr<IDXGIOutput> out;
    for (UINT i = 0; fac->EnumAdapters1(i, &ad) != DXGI_ERROR_NOT_FOUND; i++) {
        ComPtr<IDXGIOutput> o;
        for (UINT j = 0; ad->EnumOutputs(j, &o) != DXGI_ERROR_NOT_FOUND; j++) {
            DXGI_OUTPUT_DESC d; o->GetDesc(&d);
            if (d.DesktopCoordinates.left == 0 && d.DesktopCoordinates.top == 0) { out = o; break; }  // primary monitor
        }
        if (out) break;
    }
    if (!out) { fprintf(stderr, "no primary output\n"); return 1; }

    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    HRESULT hr = D3D11CreateDevice(ad.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                   nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    if (FAILED(hr)) { fprintf(stderr, "D3D11CreateDevice %08lx\n", hr); return 1; }
    ComPtr<IDXGIOutput1> o1; out.As(&o1);
    ComPtr<IDXGIOutputDuplication> dup;
    hr = o1->DuplicateOutput(dev.Get(), &dup);
    if (FAILED(hr)) { fprintf(stderr, "DuplicateOutput %08lx\n", hr); return 1; }
    DXGI_OUTDUPL_DESC dd; dup->GetDesc(&dd);
    UINT W = dd.ModeDesc.Width, H = dd.ModeDesc.Height;
    if (duponly) {
        ULONGLONG end = GetTickCount64() + seconds * 1000ull;
        while (GetTickCount64() < end) {
            DXGI_OUTDUPL_FRAME_INFO fi; ComPtr<IDXGIResource> res;
            if (SUCCEEDED(dup->AcquireNextFrame(0, &fi, &res))) dup->ReleaseFrame();
            Sleep(16);
        }
        return 0;
    }

    ComPtr<ID3D11VideoDevice> vdev; dev.As(&vdev);
    ComPtr<ID3D11VideoContext> vctx; ctx.As(&vctx);
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, {60, 1}, W, H, {60, 1}, 1920, 1080, D3D11_VIDEO_USAGE_OPTIMAL_SPEED};
    ComPtr<ID3D11VideoProcessorEnumerator> ven; vdev->CreateVideoProcessorEnumerator(&cd, &ven);
    ComPtr<ID3D11VideoProcessor> vp; vdev->CreateVideoProcessor(ven.Get(), 0, &vp);
    D3D11_TEXTURE2D_DESC td{1920, 1080, 1, 1, DXGI_FORMAT_NV12, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    ComPtr<ID3D11Texture2D> nv12; dev->CreateTexture2D(&td, nullptr, &nv12);
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{D3D11_VPOV_DIMENSION_TEXTURE2D}; ovd.Texture2D.MipSlice = 0;
    ComPtr<ID3D11VideoProcessorOutputView> ov; hr = vdev->CreateVideoProcessorOutputView(nv12.Get(), ven.Get(), &ovd, &ov);
    if (FAILED(hr)) { fprintf(stderr, "output view %08lx\n", hr); return 1; }

    auto cpu_now = [] { FILETIME c, e, k, u; GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
        auto t = [](FILETIME f) { return (double)(((ULONGLONG)f.dwHighDateTime << 32) | f.dwLowDateTime) / 10000.0; }; return t(k) + t(u); };
    double init_cpu = cpu_now();
    ULONGLONG end = GetTickCount64() + seconds * 1000ull;
    long frames = 0, timeouts = 0;
    while (GetTickCount64() < end) {
        DXGI_OUTDUPL_FRAME_INFO fi; ComPtr<IDXGIResource> res;
        hr = dup->AcquireNextFrame(100, &fi, &res);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) { timeouts++; continue; }
        if (FAILED(hr)) { fprintf(stderr, "AcquireNextFrame %08lx\n", hr); return 1; }
        if (fi.LastPresentTime.QuadPart) {
            ComPtr<ID3D11Texture2D> tex; res.As(&tex);
            D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{0, D3D11_VPIV_DIMENSION_TEXTURE2D}; ivd.Texture2D.MipSlice = 0;
            ComPtr<ID3D11VideoProcessorInputView> iv;
            if (SUCCEEDED(vdev->CreateVideoProcessorInputView(tex.Get(), ven.Get(), &ivd, &iv))) {
                D3D11_VIDEO_PROCESSOR_STREAM st{}; st.Enable = TRUE; st.pInputSurface = iv.Get();
                vctx->VideoProcessorBlt(vp.Get(), ov.Get(), 0, 1, &st);
                frames++;
            }
        }
        dup->ReleaseFrame();
    }
    ctx->Flush();

    double loop_cpu = cpu_now() - init_cpu;
    PROCESS_MEMORY_COUNTERS_EX pm{}; GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pm, sizeof pm);
    printf("{\"lang\":\"cpp\",\"seconds\":%d,\"src\":\"%ux%u\",\"frames\":%ld,\"timeouts\":%ld,\"init_cpu_ms\":%.1f,\"loop_cpu_ms\":%.1f,"
           "\"peak_ws_kb\":%zu,\"private_kb\":%zu}\n",
           seconds, W, H, frames, timeouts, init_cpu, loop_cpu, pm.PeakWorkingSetSize / 1024, pm.PrivateUsage / 1024);
    return 0;
}
