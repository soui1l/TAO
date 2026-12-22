// Video: Desktop Duplication or game capture -> VideoProcessor (GPU scale + NV12) -> async hardware H.264/HEVC MFT -> Ring.
// Frames never leave the GPU until they are compressed packets.
#include "common.h"
#include "hook_shared.h"
#include <algorithm>
#include <cstring>
#include <initguid.h>
#include <codecapi.h>
#include <dwmapi.h>

namespace {
// Annex-B NAL scan: returns the parameter sets (with start codes) from a keyframe, for the MP4 avcC/hvcC box.
// H.264: SPS 7, PPS 8, IDR 5.  HEVC: VPS 32, SPS 33, PPS 34, IDR 19/20.
std::vector<uint8_t> ExtractParamSets(std::span<const uint8_t> d, bool hevc, bool* is_idr) {
    std::vector<uint8_t> out;
    size_t n = d.size(), i = 0;
    auto next_start = [&](size_t from) {
        for (size_t j = from; j + 3 <= n; j++)
            if (d[j] == 0 && d[j + 1] == 0 && (d[j + 2] == 1 || (j + 3 < n && d[j + 2] == 0 && d[j + 3] == 1))) return j;
        return n;
    };
    i = next_start(0);
    while (i < n) {
        size_t sc = d[i + 2] == 1 ? 3 : 4, nal = i + sc, end = next_start(nal);
        if (nal < n) {
            int type = hevc ? (d[nal] >> 1) & 0x3f : d[nal] & 0x1f;
            bool idr = hevc ? (type == 19 || type == 20) : type == 5;
            bool ps = hevc ? (type >= 32 && type <= 34) : (type == 7 || type == 8);
            if (idr && is_idr) *is_idr = true;
            if (ps) { out.insert(out.end(), {0, 0, 0, 1}); out.insert(out.end(), d.begin() + nal, d.begin() + end); }
        }
        i = end;
    }
    return out;
}

// AV1: the MP4 needs the sequence header OBU (from a keyframe's temporal unit).
std::vector<uint8_t> Av1SequenceHeader(std::span<const uint8_t> d) {
    size_t i = 0;
    while (i < d.size()) {
        size_t start = i;
        uint8_t h = d[i++];
        int type = (h >> 3) & 15;
        if (h & 4) i++;                       // extension header
        size_t size = d.size() - i;
        if (h & 2) {                          // leb128 size field
            size = 0;
            for (int k = 0; k < 8 && i < d.size(); k++) { uint8_t b = d[i++]; size |= (size_t)(b & 0x7f) << (7 * k); if (!(b & 0x80)) break; }
        }
        size_t end = std::min(d.size(), i + size);
        if (type == 1) return std::vector<uint8_t>(d.begin() + start, d.begin() + end);
        i = end;
    }
    return {};
}

HRESULT SetU32(ICodecAPI* api, const GUID& g, UINT32 v) {
    VARIANT var; VariantInit(&var); var.vt = VT_UI4; var.ulVal = v;
    return api->SetValue(&g, &var);
}
}  // namespace

HRESULT VideoEngine::Start(const Settings& s) {
    s_ = s;
    HR(Init());
    iv_.reset(NewInputViz(s.input));
    run_ = true;
    th_ = std::thread([this] { Loop(); });
    return S_OK;
}

VideoEngine::~VideoEngine() = default;

void VideoEngine::Stop() {
    run_ = false;
    // A stop that never ends freezes tao's recorder (hotkeys, status, settings): if it's slow, write down where it is.
    auto phase = phase_;
    auto done = std::make_shared<std::atomic<bool>>(false);
    std::thread([phase, done] {
        for (int i = 0; i < 50 && !*done; i++) Sleep(100);
        if (!*done) Log("capture stop is slow (5 s): the capture thread is at \"%s\"", phase->load());
    }).detach();
    if (th_.joinable()) th_.join();
    *phase_ = "stopping the encoder";
    wgc_.reset();
    CloseGame(false);
    if (mft_) { mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0); mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0); }
    if (auto sh = ComPtr<IMFShutdown>(); mft_ && SUCCEEDED(mft_.As(&sh))) sh->Shutdown();
    *done = true;
}

static std::atomic<int64_t> g_recorder_gpu{0};   // LUID of the recorder's adapter (0 = no device made yet in this process)
static int64_t Luid(IDXGIAdapter1* a) { DXGI_ADAPTER_DESC1 d; a->GetDesc1(&d); return ((int64_t)d.AdapterLuid.HighPart << 32) | d.AdapterLuid.LowPart; }

HRESULT CreateDeviceFor(HMONITOR m, UINT flags, ID3D11Device** dev, ID3D11DeviceContext** ctx) {
    ComPtr<IDXGIFactory1> fac; ComPtr<IDXGIAdapter1> ad, pick, by_monitor;
    int64_t rec = g_recorder_gpu;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&fac))))
        for (UINT i = 0; !pick && fac->EnumAdapters1(i, &ad) != DXGI_ERROR_NOT_FOUND; i++) {
            if (rec && Luid(ad.Get()) == rec) pick = ad;
            ComPtr<IDXGIOutput> o;
            for (UINT j = 0; !by_monitor && ad->EnumOutputs(j, &o) != DXGI_ERROR_NOT_FOUND; j++) { DXGI_OUTPUT_DESC od; o->GetDesc(&od); if (od.Monitor == m) by_monitor = ad; }
        }
    if (!pick) pick = by_monitor;
    flags |= D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS;   // the driver's own threads keep 20-25 MB of buffers for every device
    HRESULT hr = D3D11CreateDevice(pick.Get(), pick ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION, dev, nullptr, ctx);
    if (SUCCEEDED(hr) && pick && !rec) g_recorder_gpu = Luid(pick.Get());   // the window process: its first device (the window's) decides for the decoder and exports too
    return hr;
}

HRESULT VideoEngine::Init() {
    ComPtr<IDXGIFactory1> fac;
    HR(CreateDXGIFactory1(IID_PPV_ARGS(&fac)));
    // The chosen display and the GPU it is wired to (on hybrid laptops that decides which encoder we must use).
    // Only outputs attached to the desktop: detached ones also report (0,0) and picked a dead NVIDIA output on a hybrid laptop.
    // Numbering: 1 = main display, then the others left to right (bench/medal/loadgame.cpp numbers them the same way).
    HMONITOR primary = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    struct Out { ComPtr<IDXGIAdapter1> ad; ComPtr<IDXGIOutput> o; DXGI_OUTPUT_DESC d; };
    std::vector<Out> outs;
    ComPtr<IDXGIAdapter1> ad;
    for (UINT i = 0; fac->EnumAdapters1(i, &ad) != DXGI_ERROR_NOT_FOUND; i++) {
        ComPtr<IDXGIOutput> o;
        for (UINT j = 0; ad->EnumOutputs(j, &o) != DXGI_ERROR_NOT_FOUND; j++) {
            DXGI_OUTPUT_DESC d; o->GetDesc(&d);
            if (d.AttachedToDesktop) outs.push_back({ad, o, d});
        }
    }
    std::stable_sort(outs.begin(), outs.end(), [&](const Out& a, const Out& b) {
        if ((a.d.Monitor == primary) != (b.d.Monitor == primary)) return a.d.Monitor == primary;
        return a.d.DesktopCoordinates.left != b.d.DesktopCoordinates.left ? a.d.DesktopCoordinates.left < b.d.DesktopCoordinates.left
                                                                          : a.d.DesktopCoordinates.top < b.d.DesktopCoordinates.top;
    });
    if (outs.empty()) { Log("no display output found"); return E_FAIL; }
    if (s_.monitor > (int)outs.size()) Log("display %d not found (%zu connected), recording the main display", s_.monitor, outs.size());
    const Out& pick = outs[s_.monitor >= 1 && s_.monitor <= (int)outs.size() ? s_.monitor - 1 : 0];
    pick.o.As(&output_); adapter_ = pick.ad; out_desc_ = pick.d;
    g_recorder_gpu = Luid(adapter_.Get());
    DXGI_ADAPTER_DESC1 add; adapter_->GetDesc1(&add);
    Log("capture adapter: %ls", add.Description);
    if (s_.width <= 0 || s_.height <= 0) {  // "native": the display's own size
        s_.width = (out_desc_.DesktopCoordinates.right - out_desc_.DesktopCoordinates.left) & ~1;
        s_.height = (out_desc_.DesktopCoordinates.bottom - out_desc_.DesktopCoordinates.top) & ~1;
    }
    out_w = s_.width; out_h = s_.height;

    HR(D3D11CreateDevice(adapter_.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                         nullptr, 0, D3D11_SDK_VERSION, &dev_, nullptr, &ctx_));
    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(dev_.As(&mt))) mt->SetMultithreadProtected(TRUE);  // the encoder MFT uses this device from its own threads
    HR(dev_.As(&vdev_));
    HR(ctx_.As(&vctx_));

    D3D11_TEXTURE2D_DESC td{(UINT)s_.width, (UINT)s_.height, 1, 1, DXGI_FORMAT_NV12, {1, 0}, D3D11_USAGE_DEFAULT,
                            D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    HR(dev_->CreateTexture2D(&td, nullptr, &latest_));
    for (int i = 0; i < kPool; i++) {
        HR(dev_->CreateTexture2D(&td, nullptr, &pool_tex_[i]));
        ComPtr<IMFMediaBuffer> buf;
        HR(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), pool_tex_[i].Get(), 0, FALSE, &buf));
        ComPtr<IMF2DBuffer> b2; DWORD len = 0;
        if (SUCCEEDED(buf.As(&b2)) && SUCCEEDED(b2->GetContiguousLength(&len))) buf->SetCurrentLength(len);
        HR(MFCreateSample(&pool_[i]));
        HR(pool_[i]->AddBuffer(buf.Get()));
    }
    // Duplication can be refused for a moment (UAC prompt, mode switch, protected video): the loop keeps retrying.
    if (FAILED(OpenDuplication())) Log("duplication not available yet, will retry");
    HR(CreateEncoder());
    return S_OK;
}

// VideoProcessor for a W x H source: scale into the recording size (letterboxed), full-range RGB -> BT.709 limited-range NV12.
HRESULT VideoEngine::MakeProc(UINT W, UINT H, UINT rotation, Proc& p) {
    p = {};
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, {(UINT)s_.fps, 1}, W, H,
                                          {(UINT)s_.fps, 1}, (UINT)s_.width, (UINT)s_.height, D3D11_VIDEO_USAGE_OPTIMAL_SPEED};
    HR(vdev_->CreateVideoProcessorEnumerator(&cd, &p.ven));
    HR(vdev_->CreateVideoProcessor(p.ven.Get(), 0, &p.vp));
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{D3D11_VPOV_DIMENSION_TEXTURE2D};
    HR(vdev_->CreateVideoProcessorOutputView(latest_.Get(), p.ven.Get(), &ovd, &p.out));
    // Full-range RGB in, BT.709 limited-range YUV out (what every player assumes for HD video).
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE in{}, out{};
    in.RGB_Range = 0;
    out.YCbCr_Matrix = 1; out.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    vctx_->VideoProcessorSetStreamColorSpace(p.vp.Get(), 0, &in);
    vctx_->VideoProcessorSetOutputColorSpace(p.vp.Get(), &out);
    Letterbox(p, W, H);
    D3D11_VIDEO_COLOR black{}; black.YCbCr = {0.0625f, 0.5f, 0.5f, 1.0f};
    vctx_->VideoProcessorSetOutputBackgroundColor(p.vp.Get(), TRUE, &black);
    if (rotation > DXGI_MODE_ROTATION_IDENTITY)
        vctx_->VideoProcessorSetStreamRotation(p.vp.Get(), 0, TRUE, (D3D11_VIDEO_PROCESSOR_ROTATION)(rotation - 1));
    return S_OK;
}

// Black bars if the picture's aspect differs from the recording's.
void VideoEngine::Letterbox(Proc& p, UINT W, UINT H) {
    double sa = (double)W / std::max(1u, H), da = (double)s_.width / s_.height;
    RECT dst{0, 0, s_.width, s_.height};
    if (sa > da) { int h = (int)(s_.width / sa) & ~1; dst.top = (s_.height - h) / 2; dst.bottom = dst.top + h; }
    else if (sa < da) { int w = (int)(s_.height * sa) & ~1; dst.left = (s_.width - w) / 2; dst.right = dst.left + w; }
    vctx_->VideoProcessorSetStreamDestRect(p.vp.Get(), 0, TRUE, &dst);
}

// Window capture frames are the whole window, title bar and borders included. The game is the client area: find it
// inside the frame (the frame is the window's visible bounds), in real pixels whatever the DPI scaling.
RECT WindowClientCrop(HWND h, UINT cw, UINT ch) {
    RECT full{0, 0, (LONG)cw, (LONG)ch}, fr{}, cr{};
    POINT tl{0, 0};
    DPI_AWARENESS_CONTEXT old = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    bool ok = SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof fr)) && GetClientRect(h, &cr) && ClientToScreen(h, &tl);
    SetThreadDpiAwarenessContext(old);
    if (!ok) return full;
    LONG x = tl.x - fr.left, y = tl.y - fr.top;
    RECT r{std::max(0L, x) & ~1L, std::max(0L, y) & ~1L, std::min((LONG)cw, x + cr.right) & ~1L, std::min((LONG)ch, y + cr.bottom) & ~1L};
    if (r.right - r.left < 64 || r.bottom - r.top < 64) return full;   // an odd answer (minimized, closing): keep the whole frame
    return r;
}

// (Re)creates the duplication and its VideoProcessor for the current desktop mode.
// Called again after DXGI_ERROR_ACCESS_LOST (resolution change, fullscreen switch, UAC secure desktop) and when game capture ends.
HRESULT VideoEngine::OpenDuplication() {
    dup_.Reset(); dda_ = {}; cached_view_.Reset(); cached_src_ = nullptr;
    // DuplicateOutput1 keeps working when the display is in HDR mode (DXGI tone-maps to BGRA8 for us);
    // plain DuplicateOutput returns DXGI_ERROR_UNSUPPORTED there.
    ComPtr<IDXGIOutput5> o5;
    DXGI_FORMAT fmts[] = {DXGI_FORMAT_B8G8R8A8_UNORM};
    if (SUCCEEDED(output_.As(&o5))) HR(o5->DuplicateOutput1(dev_.Get(), 0, 1, fmts, &dup_));
    else HR(output_->DuplicateOutput(dev_.Get(), &dup_));
    DXGI_OUTDUPL_DESC dd; dup_->GetDesc(&dd);
    UINT W = dd.ModeDesc.Width, H = dd.ModeDesc.Height;
    if (dd.Rotation == DXGI_MODE_ROTATION_ROTATE90 || dd.Rotation == DXGI_MODE_ROTATION_ROTATE270) std::swap(W, H);
    if (HRESULT hr = MakeProc(W, H, dd.Rotation, dda_); FAILED(hr)) { dup_.Reset(); return hr; }
    Log("duplication: %ux%u -> %dx%d @ %d fps", W, H, s_.width, s_.height, s_.fps);
    return S_OK;
}

void VideoEngine::Tell(const wchar_t* title, const std::wstring& text) {
    Log("%ls: %ls", title, text.c_str());
    if (HWND h = notify) PostMessageW(h, kTellMsg, 0, (LPARAM) new std::pair<std::wstring, std::wstring>(title, text));
}

// Game capture. Once a second: is an opted-in game running? Then load tao_hook.dll into it; the hook copies each
// presented frame into a shared texture. While game frames arrive the desktop duplication is released, which is the
// point: any duplication makes Windows compose the game through DWM, which cost ~9% FPS in bench/medal/composition.
void VideoEngine::PollGame() {
    auto widen = [](const char* a) { return std::wstring(a, a + strnlen(a, 160)); };
    if (game_pid_) {
        if (WaitForSingleObject(game_proc_, 0) != WAIT_TIMEOUT) { Log("game capture: %ls exited", game_name_.c_str()); CloseGame(false); return; }
        LONG st = game_sh_->state;
        bool never_loaded = st == 0 && Now100ns() - game_since_ > 15 * 10000000LL;
        if (st == -1 || never_loaded) {
            Tell(L"Game capture unavailable", game_name_ + L": " +
                 (st == -1 ? widen(game_sh_->status) : L"tao could not load into it (is it running as administrator?)") + L". Recording the screen instead.");
            CloseGame(true);
        } else if (++health_ % 10 == 5)  // every 10 s: health line
            Log("game capture: %ls state %ld, presents %lld, copied by hook %lld, taken %lld: %s", game_name_.c_str(), st,
                (long long)game_sh_->presents, (long long)game_sh_->frames, (long long)game_taken_, game_sh_->status);
        return;  // state 1 = hooked but the game hasn't presented yet (loading, minimized): keep waiting
    }
    if (s_.games.empty()) return;
    std::wstring name, path;
    DWORD pid = FindGame(s_.games, &name, &path);
    if (!pid || pid == refused_pid_) return;
    if (const wchar_t* why = AntiCheat(name, path)) {
        refused_pid_ = pid;
        Tell(L"Game capture off for safety", name + L": " + why + L". Recording the screen instead.");
        return;
    }
    wchar_t mn[64]; HookMapName(mn, 64, pid);
    game_pid_ = pid; game_name_ = name; game_since_ = Now100ns(); game_gen_ = -1;
    game_map_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(HookShared), mn);
    game_sh_ = game_map_ ? (HookShared*)MapViewOfFile(game_map_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(HookShared)) : nullptr;
    game_proc_ = OpenProcess(SYNCHRONIZE | PROCESS_DUP_HANDLE, FALSE, pid);  // DUP_HANDLE: to open the hook's fence
    if (!game_sh_ || !game_proc_) { Log("game capture: cannot set up shared memory for %ls", name.c_str()); CloseGame(true); return; }
    game_sh_->version = kHookVersion; game_sh_->want_fps = s_.fps; game_sh_->heartbeat = (LONG64)GetTickCount64();
    Log("game capture: %ls (pid %lu) is in the games list, loading hook", name.c_str(), pid);
    std::thread([pid] { InjectHook(pid); }).detach();  // takes ~20-50 ms: keep it off the capture clock
}

// Opens the hook's two frame textures and its fence on the main device. Nothing here ever waits on the GPU: a frame is
// taken only once the fence says the game's copy is done, so the encoder never queues behind a GPU-bound game.
HRESULT VideoEngine::OpenGameFrames() {
    for (int i = 0; i < kHookTex; i++) { game_view_[i].Reset(); game_tex_[i].Reset(); }
    game_fence_.Reset(); game_ = {};
    HANDLE fh = nullptr;
    if (!DuplicateHandle(game_proc_, (HANDLE)(uintptr_t)game_sh_->fence, GetCurrentProcess(), &fh, 0, FALSE, DUPLICATE_SAME_ACCESS))
        return HRESULT_FROM_WIN32(GetLastError());
    ComPtr<ID3D11Device5> dev5;
    HRESULT hr = dev_.As(&dev5);
    if (SUCCEEDED(hr)) hr = dev5->OpenSharedFence(fh, IID_PPV_ARGS(&game_fence_));
    CloseHandle(fh);
    HR(hr);
    HR(MakeProc(game_sh_->width, game_sh_->height, 0, game_));
    UINT fl = 0;
    HR(game_.ven->CheckVideoProcessorFormat((DXGI_FORMAT)game_sh_->format, &fl));
    if (!(fl & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT)) return E_NOTIMPL;
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{0, D3D11_VPIV_DIMENSION_TEXTURE2D};
    for (int i = 0; i < kHookTex; i++) {
        HR(dev_->OpenSharedResource((HANDLE)(uintptr_t)game_sh_->handle[i], IID_PPV_ARGS(&game_tex_[i])));
        HR(vdev_->CreateVideoProcessorInputView(game_tex_[i].Get(), game_.ven.Get(), &ivd, &game_view_[i]));
    }
    game_taken_ = game_sh_->frames;  // frames copied before we opened this set may belong to the old one: skip them
    game_sh_->taken = game_taken_;
    return S_OK;
}

// Called every tick while a game is attached. True if a new game frame was put into latest_.
bool VideoEngine::GameFrame() {
    game_sh_->heartbeat = (LONG64)GetTickCount64();
    if (game_sh_->state == 2 && game_sh_->generation != game_gen_) {  // first frame, or the game resized / recreated its swap chain
        long gen = game_sh_->generation;
        MemoryBarrier();
        DXGI_ADAPTER_DESC ad; adapter_->GetDesc(&ad);
        const wchar_t* fail = nullptr;
        HRESULT hr = S_OK;
        if (memcmp(&ad.AdapterLuid, &game_sh_->adapter, sizeof(LUID)) != 0)
            fail = L"it renders on a different GPU than the display tao records";  // ponytail: add a cross-GPU copy if hybrid laptops hit this
        else if (hr = OpenGameFrames(); FAILED(hr))
            fail = hr == E_NOTIMPL ? L"the GPU cannot convert its frame format" : L"tao could not open its frames";
        if (game_sh_->generation != gen) { game_fence_.Reset(); return false; }  // the game recreated them meanwhile: retry next tick
        if (fail) { Tell(L"Game capture unavailable", game_name_ + L": " + fail + L". Recording the screen instead."); CloseGame(true); return false; }
        game_gen_ = gen;
        Log("game capture: %ls frames %ux%u (format %u) -> %dx%d", game_name_.c_str(), game_sh_->width, game_sh_->height, game_sh_->format, s_.width, s_.height);
        if (!game_active_) {
            game_active_ = true; stats.game = true;
            dup_.Reset(); dda_ = {}; cached_view_.Reset(); cached_src_ = nullptr;  // let Windows flip the game straight to the screen again
            Tell(L"Game capture on", L"Recording " + game_name_ + L" straight from the game.");
        }
    }
    if (!game_fence_) return false;
    LONG64 f = (LONG64)std::min<UINT64>((UINT64)game_sh_->frames, game_fence_->GetCompletedValue());  // newest finished copy
    if (f <= game_taken_) return false;
    // ponytail: the hook rewrites this texture only after we take a later frame (>= 1 tick from now); the blt below is
    // long done by then. Add a main-device query per texture if a saturated GPU ever shows torn frames.
    D3D11_VIDEO_PROCESSOR_STREAM st{}; st.Enable = TRUE; st.pInputSurface = game_view_[f % kHookTex].Get();
    bool fresh = SUCCEEDED(vctx_->VideoProcessorBlt(game_.vp.Get(), game_.out.Get(), 0, 1, &st));
    if (shot_since_) TakeShot(game_tex_[f % kHookTex].Get());
    game_taken_ = f;
    game_sh_->taken = f;  // the hook may copy the next frame now
    stats.game_frames++;
    return fresh;
}

void VideoEngine::CloseGame(bool refuse) {
    if (refuse) refused_pid_ = game_pid_;  // don't retry this game until it restarts (new pid)
    for (int i = 0; i < kHookTex; i++) { game_view_[i].Reset(); game_tex_[i].Reset(); }
    game_fence_.Reset(); game_ = {}; game_taken_ = 0;
    if (game_sh_) UnmapViewOfFile(game_sh_);  // the hook sees no heartbeat within 3 s, frees its texture and idles
    if (game_map_) CloseHandle(game_map_);
    if (game_proc_) CloseHandle(game_proc_);
    game_sh_ = nullptr; game_map_ = game_proc_ = nullptr; game_pid_ = 0; game_gen_ = -1;
    game_active_ = false; stats.game = false;  // the loop reopens the duplication
}

HRESULT VideoEngine::CreateEncoder() {
    // Hardware H.264 encoder on the *same* GPU as the capture, so frames stay in VRAM. Matched by PCI vendor id
    // ("VEN_10DE" = NVIDIA): on a hybrid laptop the Intel QSV encoder could not read the NVIDIA texture.
    // ponytail: two GPUs from one vendor would match the first; switch to MFTEnum2 + adapter LUID if that ever matters.
    DXGI_ADAPTER_DESC ad; adapter_->GetDesc(&ad);
    wchar_t want[16]; swprintf(want, 16, L"VEN_%04X", ad.VendorId);
    codec_ = s_.codec == L"av1" ? 2 : s_.codec == L"hevc" ? 1 : 0;
    auto find_hw = [&](const GUID& codec) -> HRESULT {
        MFT_REGISTER_TYPE_INFO outinfo{MFMediaType_Video, codec};
        IMFActivate** acts = nullptr; UINT32 n = 0;
        HR(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, nullptr, &outinfo, &acts, &n));
        HRESULT hr = MF_E_NOT_FOUND;
        for (UINT32 i = 0; i < n; i++) {
            WCHAR* ven = nullptr; UINT32 len = 0;
            bool match = SUCCEEDED(acts[i]->GetAllocatedString(MFT_ENUM_HARDWARE_VENDOR_ID_Attribute, &ven, &len)) && _wcsicmp(ven, want) == 0;
            CoTaskMemFree(ven);
            if (match && !mft_) {
                WCHAR* name = nullptr;
                if (SUCCEEDED(acts[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &name, &len))) { encoder_name = name; CoTaskMemFree(name); }
                hr = acts[i]->ActivateObject(IID_PPV_ARGS(&mft_));
            }
            acts[i]->Release();
        }
        CoTaskMemFree(acts);
        return mft_ ? S_OK : hr;
    };
    HRESULT hr = MF_E_NOT_FOUND;
    if (s_.encoder != L"software") {
        const GUID codecs[3] = {MFVideoFormat_H264, MFVideoFormat_HEVC, MFVideoFormat_AV1};
        hr = find_hw(codecs[codec_]);
        if (FAILED(hr) && codec_ == 2) {   // AV1 asked for, GPU can't: HEVC keeps most of the size advantage
            Tell(L"AV1 isn't supported by this graphics card", L"Recording in HEVC instead (similar quality per MB).");
            codec_ = 1; hr = find_hw(codecs[1]);
        }
        if (FAILED(hr) && codec_ == 1) { codec_ = 0; hr = find_hw(codecs[0]); }
        if (FAILED(hr)) Tell(L"No hardware encoder found", L"Recording with the CPU encoder instead (uses more CPU).");
    }
    sync_ = !mft_;
    if (sync_) {   // CPU encoder (Windows' own H.264 MFT): H.264 only
        codec_ = 0;
        MFT_REGISTER_TYPE_INFO outinfo{MFMediaType_Video, MFVideoFormat_H264};
        IMFActivate** acts = nullptr; UINT32 n = 0;
        HR(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, nullptr, &outinfo, &acts, &n));
        hr = n ? acts[0]->ActivateObject(IID_PPV_ARGS(&mft_)) : MF_E_NOT_FOUND;
        if (n) { WCHAR* name = nullptr; UINT32 len; if (SUCCEEDED(acts[0]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &name, &len))) { encoder_name = name; CoTaskMemFree(name); } }
        for (UINT32 i = 0; i < n; i++) acts[i]->Release();
        CoTaskMemFree(acts);
        if (FAILED(hr) || !mft_) { Log("no video encoder at all (0x%08lx)", (unsigned long)hr); return FAILED(hr) ? hr : E_FAIL; }
        D3D11_TEXTURE2D_DESC td{(UINT)s_.width, (UINT)s_.height, 1, 1, DXGI_FORMAT_NV12, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
        HR(dev_->CreateTexture2D(&td, nullptr, &staging_));
    }
    s_.hevc = codec_ == 1;
    codec_used = codec_ == 2 ? L"av1" : codec_ == 1 ? L"hevc" : L"h264";
    const GUID codec = codec_ == 2 ? MFVideoFormat_AV1 : codec_ == 1 ? MFVideoFormat_HEVC : MFVideoFormat_H264;
    Log("encoder: %ls (%ls%ls)", encoder_name.c_str(), codec_used.c_str(), sync_ ? L", CPU" : L"");

    if (!sync_) {
        ComPtr<IMFAttributes> a; HR(mft_->GetAttributes(&a));
        HR(a->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE));
        HR(mft_.As(&events_));
    }
    if (mft_->GetStreamIDs(1, &in_id_, 1, &out_id_) == E_NOTIMPL) in_id_ = out_id_ = 0;

    if (!sync_) {
        UINT token = 0;
        HR(MFCreateDXGIDeviceManager(&token, &devmgr_));
        HR(devmgr_->ResetDevice(dev_.Get(), token));
        HR(mft_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)devmgr_.Get()));
    }

    auto video_type = [&](const GUID& sub, ComPtr<IMFMediaType>& t) -> HRESULT {
        HR(MFCreateMediaType(&t));
        HR(t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
        HR(t->SetGUID(MF_MT_SUBTYPE, sub));
        HR(MFSetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, s_.width, s_.height));
        HR(MFSetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, s_.fps, 1));
        HR(MFSetAttributeRatio(t.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1));
        HR(t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
        t->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
        t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
        t->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
        t->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
        return S_OK;
    };
    ComPtr<ICodecAPI> api;
    // Applied before the types (Windows' CPU H.264 encoder ignores B-frame/low-latency settings made later and then
    // emits B-frames, which the passthrough muxer can't time) and again after (what the GPU encoders were verified with).
    auto set_api = [&] {
        if (!api) return;
        // CBR (default): constant bitrate makes the RAM ring size predictable (seconds x bitrate). VBR: same average,
        // peaks up to 1.5x for fast motion.
        bool vbr = s_.rate == L"vbr";
        SetU32(api.Get(), CODECAPI_AVEncCommonRateControlMode, vbr ? eAVEncCommonRateControlMode_PeakConstrainedVBR : eAVEncCommonRateControlMode_CBR);
        SetU32(api.Get(), CODECAPI_AVEncCommonMeanBitRate, s_.video_kbps * 1000);
        if (vbr) SetU32(api.Get(), CODECAPI_AVEncCommonMaxBitRate, s_.video_kbps * 1500);
        SetU32(api.Get(), CODECAPI_AVEncMPVGOPSize, s_.fps * s_.keyframe_sec);  // a clip starts within one keyframe interval of the request
        SetU32(api.Get(), CODECAPI_AVEncMPVDefaultBPictureCount, 0);  // no B-frames: pts == dts, simplest exact muxing
        VARIANT v; VariantInit(&v); v.vt = VT_BOOL; v.boolVal = VARIANT_TRUE;
        api->SetValue(&CODECAPI_AVLowLatencyMode, &v);
    };
    if (SUCCEEDED(mft_->QueryInterface(IID_ICodecAPI, (void**)api.GetAddressOf()))) api_ = api;
    set_api();
    ComPtr<IMFMediaType> ot, it;
    HR(video_type(codec, ot));
    HR(ot->SetUINT32(MF_MT_AVG_BITRATE, s_.video_kbps * 1000));
    const UINT32 profile = codec_ == 1 ? (UINT32)eAVEncH265VProfile_Main_420_8 : (UINT32)eAVEncH264VProfile_High;
    if (codec_ != 2) HR(ot->SetUINT32(MF_MT_MPEG2_PROFILE, profile));
    HR(mft_->SetOutputType(out_id_, ot.Get(), 0));
    HR(video_type(MFVideoFormat_NV12, it));
    HR(mft_->SetInputType(in_id_, it.Get(), 0));
    set_api();
    MFT_OUTPUT_STREAM_INFO si{};
    if (SUCCEEDED(mft_->GetOutputStreamInfo(out_id_, &si)))
        provides_samples_ = si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES);
    HR(mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0));
    HR(mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));

    // Muxer type (sequence header added from the first keyframe).
    ComPtr<IMFMediaType> mux;
    HR(video_type(codec, mux));
    mux->SetUINT32(MF_MT_AVG_BITRATE, s_.video_kbps * 1000);
    if (codec_ != 2) mux->SetUINT32(MF_MT_MPEG2_PROFILE, profile);
    std::lock_guard<std::mutex> l(track.type_m);
    track.type = mux;  // published to the muxer only after have_header_ (see HandleOutput)
    return S_OK;
}

HRESULT VideoEngine::HandleOutput() {
    MFT_OUTPUT_DATA_BUFFER ob{}; ob.dwStreamID = out_id_;
    ComPtr<IMFSample> own;
    if (!provides_samples_) {
        MFT_OUTPUT_STREAM_INFO si{}; mft_->GetOutputStreamInfo(out_id_, &si);
        ComPtr<IMFMediaBuffer> b; HR(MFCreateMemoryBuffer(si.cbSize ? si.cbSize : 4 << 20, &b));
        HR(MFCreateSample(&own)); own->AddBuffer(b.Get()); ob.pSample = own.Get();
    }
    DWORD status = 0;
    HRESULT hr = mft_->ProcessOutput(0, 1, &ob, &status);
    if (ob.pEvents) ob.pEvents->Release();
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {  // some drivers renegotiate on the first frame
        ComPtr<IMFMediaType> t;
        if (SUCCEEDED(mft_->GetOutputAvailableType(out_id_, 0, &t))) mft_->SetOutputType(out_id_, t.Get(), 0);
        return S_OK;
    }
    if (FAILED(hr)) { if (provides_samples_ && ob.pSample) ob.pSample->Release(); return hr; }
    ComPtr<IMFSample> smp; smp.Attach(provides_samples_ ? ob.pSample : own.Detach());
    auto p = std::make_shared<Packet>();
    smp->GetSampleTime(&p->pts);
    if (FAILED(smp->GetSampleDuration(&p->dur))) p->dur = 10000000 / s_.fps;
    UINT32 clean = 0; smp->GetUINT32(MFSampleExtension_CleanPoint, &clean);
    ComPtr<IMFMediaBuffer> buf; HR(smp->ConvertToContiguousBuffer(&buf));
    BYTE* data; DWORD len;
    HR(buf->Lock(&data, nullptr, &len));
    hr = track.Put(*p, data, len);
    buf->Unlock();
    HR(hr);
    bool idr = false;
    std::vector<uint8_t> ps = codec_ == 2 ? Av1SequenceHeader(p->data) : ExtractParamSets(p->data, codec_ == 1, &idr);
    p->key = clean || idr;
    if (p->key && !have_header_ && !ps.empty()) {
        std::lock_guard<std::mutex> l(track.type_m);
        track.type->SetBlob(MF_MT_MPEG_SEQUENCE_HEADER, ps.data(), (UINT32)ps.size());
        have_header_ = true;
    }
    if (!have_header_) return S_OK;  // nothing decodable before the first keyframe
    stats.encoded++;
    for (int i = 0; i < 16; i++)
        if (lat_pts_[i] == p->pts) { int64_t us = (Now100ns() - lat_t_[i]) / 10; stats.enc_us = (stats.enc_us * 7 + us) / 8; break; }
    track.Push(std::move(p), ReplayWindow(s_, 2));  // +2 s: room to start on a keyframe
    return S_OK;
}

HRESULT VideoEngine::DrainEncoder() {
    for (;;) {
        ComPtr<IMFMediaEvent> ev;
        HRESULT hr = events_->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev);
        if (hr == MF_E_NO_EVENTS_AVAILABLE) return S_OK;
        HR(hr);
        MediaEventType t; ev->GetType(&t);
        if (t == METransformNeedInput) credits_++;
        else if (t == METransformHaveOutput) HandleOutput();
    }
}

void VideoEngine::Loop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);   // window capture (Windows.Graphics.Capture) needs COM on this thread
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    PollWindow();
    // Wake exactly once per output frame (not once per desktop update: a 280 Hz desktop would cost ~5x the CPU).
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    const int64_t period = 10000000 / s_.fps;
    const int64_t t0 = Now100ns();
    int64_t n = 0, last_poll = 0, fps_t = t0, fps_frames = 0, fps_presents = -1;
    bool have_frame = false;
    while (run_) {
        *phase_ = "waiting for the next frame";
        int64_t next = t0 + n * period, now = Now100ns();
        if (next > now) {
            LARGE_INTEGER due; due.QuadPart = -(next - now);
            SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
            WaitForSingleObject(timer, 1000);
        }
        now = Now100ns();
        if (int64_t late = (now - next) / period; late > 0) { stats.dropped += late; stats.late += late; n += late; }  // missed ticks

        if (now - last_poll >= 10000000) { last_poll = now; *phase_ = "looking for the game/window"; PollGame(); PollWindow(); }
        if (game_sh_ && GameFrame()) have_frame = true;

        // Window source (Recording > Source > Window)
        if (wgc_ && !game_active_) {
            UINT cw = 0, ch = 0;
            *phase_ = "window capture frame";
            if (ID3D11Texture2D* tex = NextWindowFrame(wgc_.get(), &cw, &ch)) {
                if (cw != win_w_ || ch != win_h_ || !win_.vp) {
                    if (SUCCEEDED(MakeProc(cw, ch, 0, win_))) { win_w_ = cw; win_h_ = ch; crop_w_ = crop_h_ = 0; }
                    win_src_ = nullptr;
                }
                if (tex != win_src_ && win_.ven) {
                    win_view_.Reset();
                    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{0, D3D11_VPIV_DIMENSION_TEXTURE2D};
                    if (SUCCEEDED(vdev_->CreateVideoProcessorInputView(tex, win_.ven.Get(), &ivd, &win_view_))) win_src_ = tex;
                }
                if (win_view_ && win_.vp) {
                    RECT src = WindowClientCrop(WindowCaptureTarget(wgc_.get()), cw, ch);   // just the game: no title bar or borders
                    UINT sw = (UINT)(src.right - src.left), sh = (UINT)(src.bottom - src.top);
                    if (sw != crop_w_ || sh != crop_h_) { Letterbox(win_, sw, sh); crop_w_ = sw; crop_h_ = sh; }
                    vctx_->VideoProcessorSetStreamSourceRect(win_.vp.Get(), 0, TRUE, &src);
                    D3D11_VIDEO_PROCESSOR_STREAM st{}; st.Enable = TRUE; st.pInputSurface = win_view_.Get();
                    if (SUCCEEDED(vctx_->VideoProcessorBlt(win_.vp.Get(), win_.out.Get(), 0, 1, &st))) have_frame = true;
                }
                if (shot_since_) TakeShot(tex);
            }
        }

        // Screen source. Grab whatever the desktop looks like *now*; DDA accumulates updates so nothing is lost by not polling.
        DXGI_OUTDUPL_FRAME_INFO fi; ComPtr<IDXGIResource> res;
        *phase_ = "desktop frame";
        HRESULT hr = game_active_ || wgc_ ? DXGI_ERROR_WAIT_TIMEOUT : dup_ ? dup_->AcquireNextFrame(0, &fi, &res) : DXGI_ERROR_ACCESS_LOST;
        if (SUCCEEDED(hr)) {
            fps_frames += fi.AccumulatedFrames;
            if (fi.LastPresentTime.QuadPart) {
                ComPtr<ID3D11Texture2D> tex; res.As(&tex);
                if (shot_since_) TakeShot(tex.Get());
                if (tex.Get() != cached_src_) {
                    cached_view_.Reset();
                    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{0, D3D11_VPIV_DIMENSION_TEXTURE2D};
                    if (SUCCEEDED(vdev_->CreateVideoProcessorInputView(tex.Get(), dda_.ven.Get(), &ivd, &cached_view_))) cached_src_ = tex.Get();
                }
                if (cached_view_) {
                    D3D11_VIDEO_PROCESSOR_STREAM st{}; st.Enable = TRUE; st.pInputSurface = cached_view_.Get();
                    if (SUCCEEDED(vctx_->VideoProcessorBlt(dda_.vp.Get(), dda_.out.Get(), 0, 1, &st))) have_frame = true;
                }
            }
            dup_->ReleaseFrame();
        } else if (hr != DXGI_ERROR_WAIT_TIMEOUT) {
            if (dup_) { Log("duplication lost (0x%08lx), reopening", (unsigned long)hr); Sleep(50); }
            if (FAILED(OpenDuplication())) { Sleep(500); }
        }

        if (now - fps_t >= 10000000) {  // source frame rate, once a second (overlay / dashboard)
            if (game_active_ && game_sh_) {
                int64_t p = game_sh_->presents;
                if (fps_presents >= 0) stats.source_fps = (float)((p - fps_presents) * 1e7 / (now - fps_t));
                fps_presents = p;
            } else { stats.source_fps = (float)(fps_frames * 1e7 / (now - fps_t)); fps_presents = -1; }
            fps_frames = 0; fps_t = now;
        }
        // A static screen sends no new frames: answer a pending screenshot from GDI (exact, since nothing moves).
        if (int64_t ss = shot_since_; ss && Now100ns() - ss > 4000000) ShotFromGdi();
        *phase_ = "encoder";
        if (!sync_) DrainEncoder();
        if (have_frame && !paused_) {
            if (want_key_.exchange(false) && api_) {
                VARIANT v; VariantInit(&v); v.vt = VT_UI4; v.ulVal = 1;
                api_->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &v);
            }
            if (sync_) {
                if (SUCCEEDED(SubmitSoftware(t0 + n * period, period))) stats.frames++; else { stats.dropped++; stats.busy++; }
            } else if (credits_ > 0) {
                int k = (int)(n % kPool);
                ctx_->CopyResource(pool_tex_[k].Get(), latest_.Get());
                InputVizDraw(iv_.get(), dev_.Get(), ctx_.Get(), pool_tex_[k].Get(), s_.width, s_.height);   // keys/mouse, if on
                pool_[k]->SetSampleTime(t0 + n * period);
                pool_[k]->SetSampleDuration(period);
                if (SUCCEEDED(mft_->ProcessInput(in_id_, pool_[k].Get(), 0))) { credits_--; stats.frames++; lat_pts_[n % 16] = t0 + n * period; lat_t_[n % 16] = Now100ns(); }
                else { stats.dropped++; stats.busy++; }
            } else { stats.dropped++; stats.busy++; }  // encoder still busy: drop rather than stall the capture clock
        }
        n++;
    }
    CloseHandle(timer);
    *phase_ = "closing the window capture";
    wgc_.reset();   // WinRT objects belong to this thread's apartment
    *phase_ = "capture thread ended";
    CoUninitialize();
}

void VideoEngine::RequestScreenshot(ShotFn done) {
    std::lock_guard<std::mutex> l(shot_m_);
    shot_cb_ = std::move(done);
    shot_since_ = std::max<int64_t>(1, Now100ns());
}

// Copies one source frame (desktop or game, full resolution) to CPU memory. The Map waits for the GPU copy, which
// can cost this capture tick a frame; screenshots are rare, so that's the simple trade.
void VideoEngine::TakeShot(ID3D11Texture2D* src) {
    ShotFn cb;
    { std::lock_guard<std::mutex> l(shot_m_); cb = std::move(shot_cb_); shot_cb_ = nullptr; shot_since_ = 0; }
    if (!cb) return;
    D3D11_TEXTURE2D_DESC d; src->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    d.MipLevels = 1; d.ArraySize = 1; d.SampleDesc = {1, 0};
    ComPtr<ID3D11Texture2D> st;
    D3D11_MAPPED_SUBRESOURCE m{};
    std::vector<uint8_t> px;
    if (SUCCEEDED(dev_->CreateTexture2D(&d, nullptr, &st))) {
        ctx_->CopyResource(st.Get(), src);
        if (SUCCEEDED(ctx_->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) {
            px.resize((size_t)d.Width * d.Height * 4);
            for (UINT y = 0; y < d.Height; y++) {
                const uint8_t* s = (const uint8_t*)m.pData + (size_t)y * m.RowPitch;
                uint8_t* o = &px[(size_t)y * d.Width * 4];
                for (UINT x = 0; x < d.Width; x++, o += 4) {
                    switch (d.Format) {
                    case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8X8_UNORM:
                        o[0] = s[x * 4]; o[1] = s[x * 4 + 1]; o[2] = s[x * 4 + 2]; break;
                    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
                        o[0] = s[x * 4 + 2]; o[1] = s[x * 4 + 1]; o[2] = s[x * 4]; break;
                    case DXGI_FORMAT_R10G10B10A2_UNORM: {
                        uint32_t v; memcpy(&v, s + x * 4, 4);
                        o[2] = (uint8_t)((v & 1023) >> 2); o[1] = (uint8_t)(((v >> 10) & 1023) >> 2); o[0] = (uint8_t)(((v >> 20) & 1023) >> 2); break;
                    }
                    default: px.clear(); x = d.Width; y = d.Height; break;  // ponytail: HDR (FP16) screenshots not supported yet
                    }
                    if (!px.empty()) o[3] = 255;  // games often leave junk in alpha
                }
            }
            ctx_->Unmap(st.Get(), 0);
        }
    }
    UINT w = px.empty() ? 0 : d.Width, h = px.empty() ? 0 : d.Height;
    std::thread([cb = std::move(cb), px = std::move(px), w, h]() mutable { cb(std::move(px), w, h); }).detach();
}

void VideoEngine::ShotFromGdi() {
    ShotFn cb;
    { std::lock_guard<std::mutex> l(shot_m_); cb = std::move(shot_cb_); shot_cb_ = nullptr; shot_since_ = 0; }
    if (!cb) return;
    RECT r = out_desc_.DesktopCoordinates;
    int w = r.right - r.left, h = r.bottom - r.top;
    std::thread([cb = std::move(cb), r, w, h]() mutable {
        std::vector<uint8_t> px;
        HDC screen = GetDC(nullptr), mem = CreateCompatibleDC(screen);
        BITMAPINFO bi{}; bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
        void* bits = nullptr;
        HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (bmp) {
            HGDIOBJ old = SelectObject(mem, bmp);
            if (BitBlt(mem, 0, 0, w, h, screen, r.left, r.top, SRCCOPY | CAPTUREBLT)) {
                px.assign((uint8_t*)bits, (uint8_t*)bits + (size_t)w * h * 4);
                for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
            }
            SelectObject(mem, old); DeleteObject(bmp);
        }
        DeleteDC(mem); ReleaseDC(nullptr, screen);
        cb(std::move(px), px.empty() ? 0 : w, px.empty() ? 0 : h);
    }).detach();
}

// Window capture: start when the chosen program's window exists; fall back to the display while it doesn't.
void VideoEngine::PollWindow() {
    if (s_.source != L"window") return;
    if (wgc_ && IsWindow(WindowCaptureTarget(wgc_.get()))) return;
    if (wgc_) {
        wgc_.reset(); win_ = {}; win_src_ = nullptr; win_view_.Reset(); win_w_ = win_h_ = 0; stats.window = false;
        Tell(L"Window closed", L"Recording the display until " + s_.window + L" is back.");
        OpenDuplication();
    }
    if (Now100ns() < wgc_retry_) return;
    wgc_retry_ = Now100ns() + 20000000;
    HWND h = FindProgramWindow(s_.window);
    if (!h) return;
    WinCap* w = StartWindowCapture(dev_.Get(), h);
    if (!w) return;
    wgc_.reset(w); stats.window = true;
    dup_.Reset(); dda_ = {}; cached_view_.Reset(); cached_src_ = nullptr;   // window frames only from now on
    Log("recording the window of %ls", s_.window.c_str());
}

// CPU encoder path: copy the converted NV12 frame to memory and run Windows' software H.264 encoder synchronously.
HRESULT VideoEngine::SubmitSoftware(int64_t t, int64_t dur) {
    ID3D11Texture2D* src = latest_.Get();
    ctx_->CopyResource(pool_tex_[0].Get(), src);   // the pool is idle on this path: compose the keys/mouse overlay there
    if (InputVizDraw(iv_.get(), dev_.Get(), ctx_.Get(), pool_tex_[0].Get(), s_.width, s_.height)) src = pool_tex_[0].Get();
    ctx_->CopyResource(staging_.Get(), src);
    D3D11_MAPPED_SUBRESOURCE m;
    HR(ctx_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &m));
    UINT w = s_.width, h = s_.height;
    DWORD size = w * h * 3 / 2;
    ComPtr<IMFMediaBuffer> b;
    HRESULT hr = MFCreateMemoryBuffer(size, &b);
    if (SUCCEEDED(hr)) {
        BYTE* d; b->Lock(&d, nullptr, nullptr);
        const BYTE* src = (const BYTE*)m.pData;
        for (UINT y = 0; y < h; y++) memcpy(d + (size_t)y * w, src + (size_t)y * m.RowPitch, w);                      // Y plane
        for (UINT y = 0; y < h / 2; y++) memcpy(d + (size_t)w * h + (size_t)y * w, src + (size_t)(h + y) * m.RowPitch, w);  // UV plane
        b->Unlock(); b->SetCurrentLength(size);
    }
    ctx_->Unmap(staging_.Get(), 0);
    HR(hr);
    ComPtr<IMFSample> smp; HR(MFCreateSample(&smp)); smp->AddBuffer(b.Get());
    smp->SetSampleTime(t); smp->SetSampleDuration(dur);
    HR(mft_->ProcessInput(in_id_, smp.Get(), 0));
    for (int i = 0; i < 8; i++) if (FAILED(HandleOutput())) break;   // NEED_MORE_INPUT ends the loop
    return S_OK;
}
