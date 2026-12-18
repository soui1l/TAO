// Window capture with Windows.Graphics.Capture (Windows 10 1903+): records one window's own content, even when other
// windows cover it. Frames arrive as GPU textures on TAO's capture device (no copies to RAM). Used for Recording >
// Source > Window; the engine falls back to display capture if the window can't be captured.
#include "common.h"
#include <roapi.h>
#include <winstring.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <psapi.h>

namespace WGC = ABI::Windows::Graphics::Capture;
namespace WD3D = ABI::Windows::Graphics::DirectX::Direct3D11;

namespace {
template <typename T> HRESULT Factory(const wchar_t* cls, T** out) {
    HSTRING h = nullptr;
    HRESULT hr = WindowsCreateString(cls, (UINT32)wcslen(cls), &h);
    if (SUCCEEDED(hr)) hr = RoGetActivationFactory(h, __uuidof(T), (void**)out);
    if (h) WindowsDeleteString(h);
    return hr;
}
}  // namespace

struct WinCap {
    HWND hwnd = nullptr;
    ComPtr<WGC::IGraphicsCaptureItem> item;
    ComPtr<WD3D::IDirect3DDevice> d3d;
    ComPtr<WGC::IDirect3D11CaptureFramePool> pool;
    ComPtr<WGC::IGraphicsCaptureSession> session;
    ComPtr<WGC::IDirect3D11CaptureFrame> frame;
    ComPtr<ID3D11Texture2D> tex;
    ABI::Windows::Graphics::SizeInt32 size{};
    ~WinCap() {
        if (session) { ComPtr<ABI::Windows::Foundation::IClosable> c; if (SUCCEEDED(session.As(&c))) c->Close(); }
        if (pool) { ComPtr<ABI::Windows::Foundation::IClosable> c; if (SUCCEEDED(pool.As(&c))) c->Close(); }
    }
};

void WinCapDeleter::operator()(WinCap* w) const { delete w; }

WinCap* StartWindowCapture(ID3D11Device* dev, HWND hwnd) {
    auto w = std::make_unique<WinCap>();
    w->hwnd = hwnd;
    ComPtr<IGraphicsCaptureItemInterop> interop;
    HRESULT hr = Factory(L"Windows.Graphics.Capture.GraphicsCaptureItem", interop.GetAddressOf());
    if (SUCCEEDED(hr)) hr = interop->CreateForWindow(hwnd, __uuidof(WGC::IGraphicsCaptureItem), (void**)w->item.GetAddressOf());
    ComPtr<IDXGIDevice> dxgi; ComPtr<IInspectable> insp;
    if (SUCCEEDED(hr)) hr = dev->QueryInterface(IID_PPV_ARGS(&dxgi));
    if (SUCCEEDED(hr)) hr = CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), &insp);
    if (SUCCEEDED(hr)) hr = insp.As(&w->d3d);
    if (SUCCEEDED(hr)) hr = w->item->get_Size(&w->size);
    ComPtr<WGC::IDirect3D11CaptureFramePoolStatics2> statics;
    if (SUCCEEDED(hr)) hr = Factory(L"Windows.Graphics.Capture.Direct3D11CaptureFramePool", statics.GetAddressOf());
    if (SUCCEEDED(hr)) hr = statics->CreateFreeThreaded(w->d3d.Get(), ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized, 2, w->size, &w->pool);
    if (SUCCEEDED(hr)) hr = w->pool->CreateCaptureSession(w->item.Get(), &w->session);
    if (FAILED(hr)) { Log("window capture unavailable (0x%08lx)", (unsigned long)hr); return nullptr; }
    ComPtr<WGC::IGraphicsCaptureSession3> s3;   // Windows 11: no yellow border around the captured window
    if (SUCCEEDED(w->session.As(&s3))) s3->put_IsBorderRequired(FALSE);
    hr = w->session->StartCapture();
    if (FAILED(hr)) { Log("window capture: StartCapture 0x%08lx", (unsigned long)hr); return nullptr; }
    Log("window capture: started (%d x %d)", w->size.Width, w->size.Height);
    return w.release();
}

// Newest frame since the last call (nullptr if none). *cw/*ch: the window content size inside the texture.
ID3D11Texture2D* NextWindowFrame(WinCap* w, UINT* cw, UINT* ch) {
    ComPtr<WGC::IDirect3D11CaptureFrame> f, newest;
    while (SUCCEEDED(w->pool->TryGetNextFrame(&f)) && f) { newest = f; f.Reset(); }
    if (!newest) return nullptr;
    ABI::Windows::Graphics::SizeInt32 cs{};
    newest->get_ContentSize(&cs);
    if (cs.Width > 0 && cs.Height > 0 && (cs.Width != w->size.Width || cs.Height != w->size.Height)) {  // window resized
        w->size = cs;
        w->pool->Recreate(w->d3d.Get(), ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized, 2, cs);
    }
    ComPtr<WD3D::IDirect3DSurface> surf;
    if (FAILED(newest->get_Surface(&surf))) return nullptr;
    ComPtr<Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess> acc;
    ComPtr<ID3D11Texture2D> tex;
    if (FAILED(surf.As(&acc)) || FAILED(acc->GetInterface(IID_PPV_ARGS(&tex)))) return nullptr;
    w->frame = newest; w->tex = tex;   // keep the frame alive while the encoder path uses its texture
    D3D11_TEXTURE2D_DESC d; tex->GetDesc(&d);
    *cw = std::min<UINT>(d.Width, (UINT)std::max(1, cs.Width)) & ~1u;
    *ch = std::min<UINT>(d.Height, (UINT)std::max(1, cs.Height)) & ~1u;
    return tex.Get();
}

HWND WindowCaptureTarget(WinCap* w) { return w ? w->hwnd : nullptr; }

// Largest visible top-level window of a program (by exe file name).
HWND FindProgramWindow(const std::wstring& exe) {
    if (exe.empty()) return nullptr;
    struct Ctx { std::wstring exe; HWND best; LONG area; } c{exe, nullptr, 0};
    EnumWindows([](HWND h, LPARAM p) -> BOOL {
        auto* c = (Ctx*)p;
        if (!IsWindowVisible(h) || IsIconic(h) || GetWindow(h, GW_OWNER)) return TRUE;
        DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
        HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!ph) return TRUE;
        wchar_t b[MAX_PATH * 2]; DWORD n = MAX_PATH * 2; bool match = false;
        if (QueryFullProcessImageNameW(ph, 0, b, &n)) { const wchar_t* name = wcsrchr(b, L'\\'); match = _wcsicmp(name ? name + 1 : b, c->exe.c_str()) == 0; }
        CloseHandle(ph);
        RECT r; GetWindowRect(h, &r);
        LONG area = (r.right - r.left) * (r.bottom - r.top);
        if (match && area > c->area) { c->best = h; c->area = area; }
        return TRUE;
    }, (LPARAM)&c);
    return c.best;
}
