// A sign-in page in the browser that comes with Windows 11 (WebView2). Used to sign in to Riot once: it's Riot's own page, and the
// sign-in stays in a browser profile of its own on this PC. Only short-lived helper processes (--riot, --card) come here, so the
// browser never adds to the recorder's memory.
// Microsoft's loader isn't needed: it looks up this DLL and calls this function. The interfaces are declared only as far as they're used.
#include "common.h"
#include <functional>

namespace {
#define SKIP(n) virtual HRESULT STDMETHODCALLTYPE skip##n() = 0;
struct NavArgs : IUnknown { virtual HRESULT STDMETHODCALLTYPE get_Uri(LPWSTR*) = 0; SKIP(1) SKIP(2) SKIP(3) SKIP(4) virtual HRESULT STDMETHODCALLTYPE put_Cancel(BOOL) = 0; };
struct View : IUnknown {
    SKIP(1) virtual HRESULT STDMETHODCALLTYPE get_Source(LPWSTR*) = 0;
    virtual HRESULT STDMETHODCALLTYPE Navigate(LPCWSTR) = 0; SKIP(2)
    virtual HRESULT STDMETHODCALLTYPE add_NavigationStarting(IUnknown*, INT64*) = 0; SKIP(3) SKIP(4) SKIP(5)
    virtual HRESULT STDMETHODCALLTYPE add_SourceChanged(IUnknown*, INT64*) = 0; SKIP(6) SKIP(7) SKIP(8)
    virtual HRESULT STDMETHODCALLTYPE add_NavigationCompleted(IUnknown*, INT64*) = 0;
};
struct Controller : IUnknown {
    SKIP(1) virtual HRESULT STDMETHODCALLTYPE put_IsVisible(BOOL) = 0; SKIP(2)
    virtual HRESULT STDMETHODCALLTYPE put_Bounds(RECT) = 0;
    SKIP(3) SKIP(4) SKIP(5) SKIP(6) SKIP(7) SKIP(8) SKIP(9) SKIP(10) SKIP(11) SKIP(12) SKIP(13) SKIP(14) SKIP(15) SKIP(16) SKIP(17) SKIP(18) SKIP(19)
    virtual HRESULT STDMETHODCALLTYPE Close() = 0;
    virtual HRESULT STDMETHODCALLTYPE get_CoreWebView2(View**) = 0;
};
struct Environment : IUnknown { virtual HRESULT STDMETHODCALLTYPE CreateCoreWebView2Controller(HWND, IUnknown*) = 0; };
#undef SKIP
template <class A, class B> struct Callback final : IUnknown {   // never freed: the process ends right after
    IID is; std::function<void(A, B)> f;   // is: which of WebView2's callbacks it is (it asks)
    Callback(const IID& i, std::function<void(A, B)> fn) : is(i), f(std::move(fn)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** p) override { *p = id == is || id == IID_IUnknown ? this : nullptr; return *p ? S_OK : E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    virtual HRESULT STDMETHODCALLTYPE Invoke(A a, B b) { f(a, b); return S_OK; }
};
constexpr IID kEnvironment{0x4e8a3389, 0xc9d8, 0x4bd2, {0xb6, 0xb5, 0x12, 0x4f, 0xee, 0x6c, 0xc1, 0x4d}}, kController{0x6c4819f3, 0xc9b7, 0x4260, {0x81, 0x27, 0xc9, 0xf5, 0xbd, 0xe7, 0xf6, 0x8c}},
    kStarting{0x9adbe429, 0xf36d, 0x432b, {0x9d, 0xdc, 0xf8, 0x88, 0x1f, 0xbd, 0x76, 0xe3}}, kSource{0x3c067f9f, 0x5388, 0x4772, {0x8b, 0x48, 0x79, 0xf7, 0xef, 0x1a, 0xb3, 0x7c}}, kCompleted{0xd33a35bf, 0x1c49, 0x4f98, {0x93, 0xab, 0x00, 0x6e, 0x05, 0x33, 0xfe, 0x1c}};
std::wstring Take(LPWSTR p) { std::wstring s = p ? p : L""; CoTaskMemFree(p); return s; }

std::wstring Engine() {   // its DLL; empty: this PC doesn't have it
    for (HKEY root : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER}) {
        wchar_t dir[MAX_PATH]; DWORD n = sizeof dir;
        if (RegGetValueW(root, L"SOFTWARE\\Microsoft\\EdgeUpdate\\ClientState\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}", L"EBWebView", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY, nullptr, dir, &n)) continue;
        std::wstring dll = std::wstring(dir) + L"\\EBWebView\\x64\\EmbeddedBrowserWebView.dll";
        if (GetFileAttributesW(dll.c_str()) != INVALID_FILE_ATTRIBUTES) return dll;
    }
    return L"";
}
struct Page { Controller* c = nullptr; View* v = nullptr; std::wstring end, title; bool over = false; };
LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    auto p = (Page*)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (m == WM_SIZE && p && p->c) { RECT r; GetClientRect(h, &r); p->c->put_Bounds(r); }
    if (m == WM_CLOSE && p) { p->over = true; return 0; }
    return DefWindowProcW(h, m, w, l);
}
}  // namespace

bool WebSignInHere() { return !Engine().empty(); }

// Opens url and waits for the page to move on to an address that starts with done. That address is the answer, and what comes after its #
// never leaves the browser: sites don't get that part.
// title: a window to sign in with (the site's name is added to it). None: hidden, and over at the first page that wants anything.
std::wstring WebSignIn(const std::wstring& url, const std::wstring& done, const std::wstring& profile, const wchar_t* title, DWORD ms) {
    using Create = HRESULT(STDAPICALLTYPE*)(bool, int, PCWSTR, IUnknown*, IUnknown*);
    HMODULE dll = LoadLibraryW(Engine().c_str());
    auto create = dll ? (Create)(void*)GetProcAddress(dll, "CreateWebViewEnvironmentWithOptionsInternal") : nullptr;
    if (!create) return L"";
    static Page p; p = {}; p.title = title ? title : L"";
    WNDCLASSW wc{}; wc.lpfnWndProc = Proc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"tone-deaf-sign-in";
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1)); wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    RegisterClassW(&wc);
    POINT at{}; GetCursorPos(&at);
    MONITORINFO mi{sizeof mi}; GetMonitorInfoW(MonitorFromPoint(at, MONITOR_DEFAULTTOPRIMARY), &mi);
    HWND h = CreateWindowExW(0, wc.lpszClassName, p.title.c_str(), WS_OVERLAPPEDWINDOW, mi.rcWork.left, mi.rcWork.top, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);
    if (!h) return L"";
    int dpi = GetDpiForWindow(h), W = std::min<int>(500 * dpi / 96, mi.rcWork.right - mi.rcWork.left), H = std::min<int>(820 * dpi / 96, mi.rcWork.bottom - mi.rcWork.top);
    SetWindowPos(h, nullptr, (mi.rcWork.left + mi.rcWork.right - W) / 2, (mi.rcWork.top + mi.rcWork.bottom - H) / 2, W, H, SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)&p);

    auto started = new Callback<View*, NavArgs*>(kStarting, [done](View*, NavArgs* a) {
        LPWSTR u = nullptr; a->get_Uri(&u);
        std::wstring to = Take(u);
        if (to.rfind(done, 0) == 0) { a->put_Cancel(TRUE); p.end = to; p.over = true; }
    });
    auto moved = new Callback<View*, IUnknown*>(kSource, [h](View* v, IUnknown*) {   // which site this is, like a browser's address bar
        LPWSTR u = nullptr; v->get_Source(&u);
        std::wstring s = Take(u); size_t a = s.find(L"://"), e = a == std::wstring::npos ? a : s.find_first_of(L"/?#", a + 3);
        if (a != std::wstring::npos) SetWindowTextW(h, (p.title + L"  \u00b7  " + s.substr(a + 3, e - a - 3)).c_str());
    });
    auto loaded = new Callback<View*, IUnknown*>(kCompleted, [title](View*, IUnknown*) { if (!title) p.over = true; });
    auto ready = new Callback<HRESULT, Controller*>(kController, [=](HRESULT hr, Controller* c) {
        if (FAILED(hr) || !c || FAILED(c->get_CoreWebView2(&p.v))) { p.over = true; return; }
        c->AddRef(); p.c = c;
        RECT r; GetClientRect(h, &r); c->put_Bounds(r); c->put_IsVisible(title != nullptr);
        INT64 t;
        p.v->add_NavigationStarting(started, &t); p.v->add_SourceChanged(moved, &t); p.v->add_NavigationCompleted(loaded, &t);
        p.v->Navigate(url.c_str());
    });
    auto env = new Callback<HRESULT, Environment*>(kEnvironment, [=](HRESULT hr, Environment* e) { if (FAILED(hr) || !e || FAILED(e->CreateCoreWebView2Controller(h, ready))) p.over = true; });
    if (FAILED(create(true, 0, profile.c_str(), nullptr, env))) p.over = true;
    if (title) {   // in front, also when Windows won't let a helper take the focus
        ShowWindow(h, SW_SHOW); SetForegroundWindow(h);
        SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE); SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    }
    for (ULONGLONG end = GetTickCount64() + ms; !p.over && GetTickCount64() < end;) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 200, QS_ALLINPUT);
        for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
    if (p.v) p.v->Release();
    if (p.c) { p.c->Close(); p.c->Release(); p.c = nullptr; }   // the browser saves the profile and closes by itself
    DestroyWindow(h);
    return p.end;
}
