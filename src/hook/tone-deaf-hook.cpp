// tone-deaf-hook.dll: loaded into an opted-in game by tone deaf. Hooks IDXGISwapChain::Present/Present1 (D3D11) and copies the
// back buffer into shared textures that TAO encodes (handoff rules: hook_shared.h). Never blocks the game: if TAO
// hasn't taken the previous frame yet, this frame is simply skipped. If TAO isn't running (stale heartbeat) it idles.
#include "../hook_shared.h"
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <cstring>

namespace {
using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
constexpr int kPresent = 8, kPresent1 = 22;  // vtable slots: IUnknown(3) IDXGIObject(4) IDXGIDeviceSubObject(1) IDXGISwapChain(10) IDXGISwapChain1(5)

struct Patched { void** vt; PresentFn present; Present1Fn present1; };
Patched g_patched[4];
volatile LONG g_npatched = 0;
HMODULE g_module;
HookShared* g_sh;
SRWLOCK g_lock = SRWLOCK_INIT;

struct Cap {
    IDXGISwapChain* sc;  // identity only, not AddRef'd
    ID3D11DeviceContext4* ctx;
    ID3D11Texture2D* tex[kHookTex];
    ID3D11Fence* fence;
    HANDLE fence_handle;
    UINT w, h; DXGI_FORMAT fmt;
    ULONGLONG last_present;
    LONGLONG last_copy;  // QPC
} g_cap;

IDXGISwapChain* g_bad_sc;

// sRGB/typeless back buffers: share the plain UNORM twin (same bits, CopyResource allows it, the video processor reads it).
DXGI_FORMAT Plain(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    default: return f;
    }
}

void Status(const char* s) { if (g_sh) { strncpy(g_sh->status, s, sizeof g_sh->status - 1); g_sh->status[sizeof g_sh->status - 1] = 0; } }

void ReleaseCap() {
    if (g_sh && g_sh->state == 2) g_sh->state = 1;
    for (ID3D11Texture2D* t : g_cap.tex) if (t) t->Release();
    if (g_cap.fence) g_cap.fence->Release();
    if (g_cap.fence_handle) CloseHandle(g_cap.fence_handle);
    if (g_cap.ctx) g_cap.ctx->Release();
    g_cap = {};
}

void Capture(IDXGISwapChain* sc) {
    ULONGLONG now = GetTickCount64();
    if (now - (ULONGLONG)g_sh->heartbeat > 3000) { if (g_cap.ctx) ReleaseCap(); return; }  // TAO gone: free VRAM, stay idle
    ID3D11Texture2D* bb = nullptr;
    if (sc == g_bad_sc) return;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb))) {
        g_bad_sc = sc;  // D3D12 swap chain: only report it once
        if (!g_cap.sc) { Status("the game renders with Direct3D 12 (only Direct3D 11 is supported so far)"); g_sh->state = -1; }
        return;
    }
    D3D11_TEXTURE2D_DESC d; bb->GetDesc(&d);
    // Several swap chains (launcher, tools)? Keep the biggest one that is still presenting.
    if (g_cap.sc && sc != g_cap.sc && now - g_cap.last_present < 2000 && (UINT64)d.Width * d.Height <= (UINT64)g_cap.w * g_cap.h) { bb->Release(); return; }
    if (sc != g_cap.sc || d.Width != g_cap.w || d.Height != g_cap.h || d.Format != g_cap.fmt) {
        ReleaseCap();
        ID3D11Device* dev = nullptr; bb->GetDevice(&dev);
        D3D11_TEXTURE2D_DESC t{d.Width, d.Height, 1, 1, Plain(d.Format), {1, 0}, D3D11_USAGE_DEFAULT,
                               D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, D3D11_RESOURCE_MISC_SHARED};
        IDXGIResource* res[kHookTex] = {}; IDXGIDevice* dxgi = nullptr; IDXGIAdapter* ad = nullptr; HANDLE h[kHookTex] = {};
        ID3D11Device5* dev5 = nullptr; ID3D11DeviceContext* ctx = nullptr;
        dev->GetImmediateContext(&ctx);
        bool ok = SUCCEEDED(dev->QueryInterface(__uuidof(ID3D11Device5), (void**)&dev5)) &&
                  SUCCEEDED(ctx->QueryInterface(__uuidof(ID3D11DeviceContext4), (void**)&g_cap.ctx)) &&
                  SUCCEEDED(dev5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, __uuidof(ID3D11Fence), (void**)&g_cap.fence)) &&
                  SUCCEEDED(g_cap.fence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &g_cap.fence_handle)) &&
                  SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&ad));
        for (int i = 0; ok && i < kHookTex; i++)
            ok = SUCCEEDED(dev->CreateTexture2D(&t, nullptr, &g_cap.tex[i])) &&
                 SUCCEEDED(g_cap.tex[i]->QueryInterface(__uuidof(IDXGIResource), (void**)&res[i])) && SUCCEEDED(res[i]->GetSharedHandle(&h[i]));
        if (ok) {
            DXGI_ADAPTER_DESC ade; ad->GetDesc(&ade);
            g_cap.sc = sc; g_cap.w = d.Width; g_cap.h = d.Height; g_cap.fmt = d.Format;
            for (int i = 0; i < kHookTex; i++) g_sh->handle[i] = (uint64_t)(uintptr_t)h[i];
            g_sh->fence = (uint64_t)(uintptr_t)g_cap.fence_handle;
            g_sh->width = d.Width; g_sh->height = d.Height; g_sh->format = t.Format; g_sh->adapter = ade.AdapterLuid;
            InterlockedIncrement(&g_sh->generation);
            MemoryBarrier();
            g_sh->state = 2;
            Status("capturing");
        } else { ReleaseCap(); Status(dev5 ? "could not share this game's back buffer format" : "needs Windows 10 1703 or newer"); g_sh->state = -1; }
        for (IDXGIResource* r : res) if (r) r->Release();
        if (ad) ad->Release(); if (dxgi) dxgi->Release(); if (dev5) dev5->Release(); ctx->Release(); dev->Release();
        if (!ok) { bb->Release(); return; }
    }
    g_cap.last_present = now;
    LARGE_INTEGER q, qf; QueryPerformanceCounter(&q); QueryPerformanceFrequency(&qf);
    LONG64 n = g_sh->frames + 1;
    // Skip (never wait) if TAO is kHookTex-1 frames behind, or if the last copy is under half a recording frame old.
    if (n < g_sh->taken + kHookTex && (q.QuadPart - g_cap.last_copy) * 2 * (LONGLONG)(g_sh->want_fps ? g_sh->want_fps : 60) >= qf.QuadPart) {
        g_cap.last_copy = q.QuadPart;
        ID3D11Texture2D* dst = g_cap.tex[n % kHookTex];  // never the one TAO took last
        if (d.SampleDesc.Count > 1) g_cap.ctx->ResolveSubresource(dst, 0, bb, 0, Plain(d.Format));
        else g_cap.ctx->CopyResource(dst, bb);
        g_cap.ctx->Signal(g_cap.fence, (UINT64)n);  // reaches the GPU with this Present's flush
        InterlockedExchange64(&g_sh->frames, n);
    }
    bb->Release();
}

Patched* Find(void* obj) {
    void** vt = *(void***)obj;
    for (LONG i = 0; i < g_npatched; i++) if (g_patched[i].vt == vt) return &g_patched[i];
    return nullptr;
}

HRESULT STDMETHODCALLTYPE HookPresent(IDXGISwapChain* sc, UINT sync, UINT flags) {
    InterlockedIncrement64(&g_sh->presents);
    if (!(flags & DXGI_PRESENT_TEST)) { AcquireSRWLockExclusive(&g_lock); Capture(sc); ReleaseSRWLockExclusive(&g_lock); }
    Patched* p = Find(sc);  // null only if some other tool copied a patched vtable: any original Present will do
    return (p ? p : &g_patched[0])->present(sc, sync, flags);
}
HRESULT STDMETHODCALLTYPE HookPresent1(IDXGISwapChain1* sc, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* p) {
    InterlockedIncrement64(&g_sh->presents);
    if (!(flags & DXGI_PRESENT_TEST)) { AcquireSRWLockExclusive(&g_lock); Capture(sc); ReleaseSRWLockExclusive(&g_lock); }
    Patched* o = Find(sc);
    return (o ? o : &g_patched[0])->present1(sc, sync, flags, p);
}

// All swap chains of one DXGI class share a vtable in dxgi.dll, so patching the dummy's vtable hooks the game's too.
// Other overlays that inline-hook Present keep working: we call through the original pointer.
// ponytail: vtable patch, not an inline detour. Covers DXGI swap chains (D3D11, and the class D3D12 uses); switch to
// MinHook-style detours if a game ever ships a swap chain class with its own vtable.
void Patch(IDXGISwapChain* sc) {
    void** vt = *(void***)sc;
    if (Find(sc) || vt[kPresent] == (void*)HookPresent || g_npatched >= 4) return;
    Patched& p = g_patched[g_npatched];
    p.vt = vt; p.present = (PresentFn)vt[kPresent]; p.present1 = (Present1Fn)vt[kPresent1];
    MemoryBarrier();
    InterlockedIncrement(&g_npatched);  // visible to Find() before the game can reach our hook
    DWORD old;
    if (VirtualProtect(&vt[kPresent], (kPresent1 - kPresent + 1) * sizeof(void*), PAGE_READWRITE, &old)) {
        vt[kPresent] = (void*)HookPresent;
        vt[kPresent1] = (void*)HookPresent1;
        VirtualProtect(&vt[kPresent], (kPresent1 - kPresent + 1) * sizeof(void*), old, &old);
    }
}

HWND DummyWindow() {
    WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = g_module; wc.lpszClassName = L"TaoHookDummy";
    RegisterClassW(&wc);
    return CreateWindowExW(0, wc.lpszClassName, L"", WS_POPUP, 0, 0, 2, 2, nullptr, nullptr, g_module, nullptr);
}

DWORD WINAPI Init(void*) {
    wchar_t name[64]; HookMapName(name, 64, GetCurrentProcessId());
    HANDLE map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name);
    if (!map) return 1;
    auto* sh = (HookShared*)MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(HookShared));
    if (!sh || sh->version != kHookVersion) return 1;
    swprintf(name, 64, L"Local\\TAO_HookLoaded_%lu", GetCurrentProcessId());
    CreateMutexW(nullptr, FALSE, name);  // intentionally never closed: lives as long as the game
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;  // a hook from another TAO build is already active here
    g_sh = sh;
    // Make throwaway swap chains (legacy and flip model) only to learn their vtables.
    HWND w1 = DummyWindow(), w2 = DummyWindow();
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferDesc = {2, 2, {0, 1}, DXGI_FORMAT_B8G8R8A8_UNORM};
    sd.SampleDesc = {1, 0}; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 1;
    sd.OutputWindow = w1; sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    IDXGISwapChain* sc = nullptr; ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx);
    if (FAILED(hr)) hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx);
    if (SUCCEEDED(hr)) {
        IDXGIFactory2* f2 = nullptr; IDXGISwapChain1* sc1 = nullptr;
        if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory2), (void**)&f2))) {
            DXGI_SWAP_CHAIN_DESC1 d1{2, 2, DXGI_FORMAT_B8G8R8A8_UNORM, FALSE, {1, 0}, DXGI_USAGE_RENDER_TARGET_OUTPUT, 2,
                                     DXGI_SCALING_STRETCH, DXGI_SWAP_EFFECT_FLIP_DISCARD};
            f2->CreateSwapChainForHwnd(dev, w2, &d1, nullptr, nullptr, &sc1);
            f2->Release();
        }
        // Patch and publish the state under the lock the hooked Present takes: the game's next Present may start
        // capturing (state 2) the moment the vtable changes, and must never be overwritten with "waiting" after that.
        // (That race left TAO waiting forever under heavy GPU load.)
        AcquireSRWLockExclusive(&g_lock);
        Patch(sc);
        if (sc1) Patch(sc1);
        g_sh->state = g_npatched ? 1 : -1;
        Status(g_npatched ? "hooked, waiting for the game to present" : "could not hook Present");
        ReleaseSRWLockExclusive(&g_lock);
        if (sc1) sc1->Release();
        sc->Release(); ctx->Release(); dev->Release();
    } else { Status("could not create a D3D11 device to find Present"); g_sh->state = -1; }
    DestroyWindow(w1); DestroyWindow(w2);
    return 0;
}
}  // namespace

extern "C" BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = inst;
        DisableThreadLibraryCalls(inst);
        HMODULE pin;  // the game's vtable now points into this DLL: it must never unload
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)&DllMain, &pin);
        if (HANDLE t = CreateThread(nullptr, 0, Init, nullptr, 0, nullptr)) CloseHandle(t);  // no D3D inside DllMain (loader lock)
    }
    return TRUE;
}
