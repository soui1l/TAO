// TAO.exe --selftest <out.txt>: end-to-end checks on the real engine and hardware (no mocks). PASS/FAIL per line,
// exit code 0 only if everything passed. Used after every build (build\gt.ps1, docs/TESTING.md).
#include "app.h"
#include "library.h"
#include "editor.h"
#include <algorithm>
#include <cmath>
#include <mmsystem.h>
#include <dwmapi.h>
#include <cstdio>

// One decoded frame (BGRA, top-down) at `sec` seconds into a clip.
static std::vector<uint8_t> FrameAt(const std::wstring& path, double sec, UINT32* w, UINT32* h) {
    ComPtr<IMFAttributes> a; MFCreateAttributes(&a, 1);
    a->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    ComPtr<IMFSourceReader> r;
    if (HRESULT hr = MFCreateSourceReaderFromURL(path.c_str(), a.Get(), &r); FAILED(hr)) { Log("FrameAt: open 0x%08lx", (unsigned long)hr); return {}; }
    ComPtr<IMFMediaType> t; MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    if (HRESULT hr = r->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, t.Get()); FAILED(hr)) { Log("FrameAt: type 0x%08lx", (unsigned long)hr); return {}; }
    ComPtr<IMFMediaType> cur; r->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur);
    MFGetAttributeSize(cur.Get(), MF_MT_FRAME_SIZE, w, h);
    PROPVARIANT pos; PropVariantInit(&pos); pos.vt = VT_I8; pos.hVal.QuadPart = (LONGLONG)(sec * 1e7);
    r->SetCurrentPosition(GUID_NULL, pos);
    for (int tries = 0; tries < 30; tries++) {
        DWORD idx, fl; LONGLONG ts; ComPtr<IMFSample> s;
        if (HRESULT hr = r->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &idx, &fl, &ts, &s); FAILED(hr) || (fl & MF_SOURCE_READERF_ENDOFSTREAM)) { Log("FrameAt: read 0x%08lx fl %lu", (unsigned long)hr, (unsigned long)fl); return {}; }
        ComPtr<IMFMediaBuffer> b; BYTE* data = nullptr; DWORD len = 0;
        if (!s || FAILED(s->ConvertToContiguousBuffer(&b)) || FAILED(b->Lock(&data, nullptr, &len))) continue;
        LONG stride = (LONG)MFGetAttributeUINT32(cur.Get(), MF_MT_DEFAULT_STRIDE, *w * 4);   // negative: bottom-up rows
        std::vector<uint8_t> px;
        if (len >= (DWORD)std::abs(stride) * *h) {
            px.resize((size_t)*w * *h * 4);
            BYTE* line0 = stride < 0 ? data + (size_t)-stride * (*h - 1) : data;
            for (UINT32 y = 0; y < *h; y++) memcpy(&px[(size_t)y * *w * 4], line0 + (LONG)y * stride, (size_t)*w * 4);
        }
        b->Unlock();
        return px;
    }
    return {};
}

// Folders and auto-delete, on real files in a temporary clips folder. Records nothing: --selftest-library <out.txt> runs it alone.
template <typename F> static void LibraryFolders(const std::wstring& T, F check) {
    Library& L = Library::Get();
    const std::wstring root = T + L"tao_selftest_clips", was = L.clips_root;
    constexpr int64_t day = 864000000000LL;
    FILETIME ft; GetSystemTimeAsFileTime(&ft);
    const int64_t now = ((int64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    auto exists = [](const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; };
    auto file = [&](const std::wstring& name, int age) {   // a file this many days old, in the library
        std::wstring p = root + L"\\" + name;
        HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        DWORD n; WriteFile(h, "tao", 3, &n, nullptr);
        int64_t t = now - age * day; FILETIME f{(DWORD)t, (DWORD)(t >> 32)};
        SetFileTime(h, nullptr, nullptr, &f); CloseHandle(h);
        L.Import({p});
        return p;
    };
    CreateDirectoryW(root.c_str(), nullptr);
    L.clips_root = root;
    // folders
    check(L.CreateFolder(L"Best") && L.CreateFolder(L"\x30AF\x30EA\x30C3\x30D7, 1") && L.Folders().size() == 2, "folders are made and listed", (double)L.Folders().size());
    check(!L.CreateFolder(L"a\\b") && !L.CreateFolder(L"") && !L.CreateFolder(L"x."), "bad folder names are refused", 0);
    check(!L.FolderSafe(L"Best") && L.SetFolderSafe(L"Best", true) && L.FolderSafe(L"Best"), "a folder is made auto-delete safe", 0);
    MoveFileW((root + L"\\Best").c_str(), (root + L"\\Best of").c_str());
    check(L.FolderSafe(L"Best of"), "it stays safe when it's renamed in Explorer", 0);
    std::wstring one = file(L"Game 1.mp4", 100);
    L.SetFav(one, true);
    ClipInfo c{};
    check(L.MoveTo({one}, L"Best of") == 1 && L.Get(root + L"\\Best of\\Game 1.mp4", &c) && c.fav && c.Folder(root) == L"Best of", "a clip moves into a folder and keeps its star", 0);
    L.SetFav(c.path, false);
    one = file(L"Game 1.mp4", 100);
    check(L.MoveTo({one}, L"Best of") == 1 && exists(root + L"\\Best of\\Game 1.mp4") && exists(root + L"\\Best of\\Game 1 (2).mp4"), "a second clip with that name doesn't replace it", 0);
    // the rules, on made-up clips
    Settings s; s.out_dir = root; s.shot_dir = root + L" shots";
    const uint64_t GB = 1ull << 30;
    auto clip = [&](const std::wstring& path, int age, int opened, bool fav = false, bool ext = false) { ClipInfo x; x.path = path; x.mtime = now - age * day - 1; x.opened = now - opened * day - 1; x.size = 10 * GB; x.fav = fav; x.external = ext; return x; };
    std::vector<ClipInfo> all = {clip(root + L"\\old.mp4", 90, 90), clip(root + L"\\watched.mp4", 80, 2), clip(root + L"\\star.mp4", 95, 95, true), clip(root + L"\\Best of\\safe.mp4", 99, 99), clip(root + L"\\Best of\\deeper\\safe.mp4", 99, 99),
                                 clip(s.shot_dir + L"\\shot.png", 50, 50), clip(root + L"\\new.mp4", 0, 0), clip(L"Q:\\elsewhere\\imported.mp4", 99, 99, false, true), clip(L"Q:\\before\\moved.mp4", 99, 99)};
    auto due = [&] { std::wstring r; for (auto& x : DueForDelete(all, s, now)) r += x.Name() + L" "; return r; };
    s.cleanup_unopened = 30; s.cleanup_days = 30; s.cleanup_gb = 1;
    check(due().empty(), "auto-delete off: nothing goes, whatever the rules say", 0);
    s.cleanup = true; s.cleanup_unopened = s.cleanup_days = s.cleanup_gb = 0;
    check(due().empty(), "auto-delete on without a rule: nothing goes", 0);
    s.cleanup_unopened = 60;
    check(due() == L"old ", "not opened: only the clip nobody opened", 0);
    s.cleanup_unopened = 0; s.cleanup_days = 60;
    check(due() == L"old watched ", "older than: opened or not", 0);
    s.cleanup_days = 0; s.cleanup_gb = 55;   // 70 GB in tone deaf's folders
    check(due() == L"old watched ", "storage cap: the oldest go until it fits, imported files don't count", 0);
    s.cleanup_unopened = 40;
    check(due() == L"old shot ", "both: what wasn't opened goes first, and then it fits", 0);
    s.cleanup_unopened = 0; s.cleanup_gb = 5;
    check(due() == L"old watched shot ", "a cap that can't be met keeps stars, safe folders and today's clips", 0);
    s.cleanup_keep_fav = false; s.cleanup_gb = 0; s.cleanup_days = 92;
    check(due() == L"star ", "stars go too when they aren't kept", 0);
    // for real
    s.cleanup_days = 30;
    std::wstring gone = file(L"Game 2.mp4", 60), stays = file(L"Game 3.mp4", 3);
    L.suspended = true;
    check(L.Cleanup(s) == 0 && exists(gone), "nothing is deleted while the window process has the library", 0);
    L.suspended = false;
    check(L.Cleanup(s) == 1 && !exists(gone) && exists(stays) && exists(root + L"\\Best of\\Game 1.mp4") && !L.Get(gone, &c), "auto-delete deletes the due file and nothing else", 0);
    std::wstring late = file(L"Game 4.mp4", 60);
    s.cleanup_days = 0; s.cleanup_unopened = 7;
    check(L.Get(late, &c) && now - c.opened < day && L.Due(s).empty(), "an old file new to the library isn't \"not opened\" yet", 0);
    // what the settings file keeps
    std::wstring ini = T + L"tao_selftest_clean.ini";
    DeleteFileW(ini.c_str());
    s.cleanup_gb = 175; SaveSettings(ini, s);
    Settings b = LoadSettings(ini);
    check(b.cleanup && b.cleanup_gb == 175 && b.cleanup_unopened == 7, "the rules are saved", 0);
    WritePrivateProfileStringW(L"Clips", L"cleanup", nullptr, ini.c_str());
    check(LoadSettings(ini).cleanup, "a rule set before there was a switch stays on", 0);
    DeleteFileW(ini.c_str());
    check(!LoadSettings(ini).cleanup, "auto-delete is off until it's turned on", 0);
    DeleteFileW(ini.c_str());
    // clean up: only what this test made
    L.clips_root = was;
    for (auto& p : {root + L"\\Best of\\Game 1.mp4", root + L"\\Best of\\Game 1 (2).mp4", root + L"\\Best of\\.tone-deaf-safe", stays, late}) DeleteFileW(p.c_str());
    for (auto& p : {root + L"\\Best of", root + L"\\\x30AF\x30EA\x30C3\x30D7, 1", root}) RemoveDirectoryW(p.c_str());
    RemoveDirectoryW(s.shot_dir.c_str());
    check(!exists(root), "the test's folder is gone again", 0);
    L.Rescan();
}

int LibraryTest(const std::wstring& out) {
    FILE* f = _wfopen(out.c_str(), L"w");
    if (!f) return 2;
    int fails = 0;
    wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp);
    LibraryFolders(tmp, [&](bool ok, const char* what, double v) { fprintf(f, "%s  %s (%.2f)\n", ok ? "PASS" : "FAIL", what, v); fflush(f); fails += !ok; });
    fprintf(f, "%s\n", fails ? "FAILED" : "ALL PASSED");
    fclose(f);
    return fails ? 1 : 0;
}

int SelfTest(App& a, const std::wstring& out) {
    FILE* f = _wfopen(out.c_str(), L"w");
    if (!f) return 2;
    int fails = 0;
    auto check = [&](bool ok, const char* what, double v) { fprintf(f, "%s  %s (%.2f)\n", ok ? "PASS" : "FAIL", what, v); fflush(f); fails += !ok; };
    wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp);
    std::wstring T = tmp;

    // --- pure logic first (fast) ---
    UINT m, vk;
    check(Hotkeys::Parse(L"Ctrl+Alt+F9", &m, &vk) && m == (MOD_CONTROL | MOD_ALT) && vk == VK_F9, "hotkey parse Ctrl+Alt+F9", 0);
    check(Hotkeys::Parse(L"Mouse4", &m, &vk) && vk == VK_XBUTTON1, "hotkey parse Mouse4", 0);
    check(Hotkeys::Parse(L"Shift+Num+", &m, &vk) && vk == VK_ADD && m == MOD_SHIFT, "hotkey parse Shift+Num+", 0);
    check(!Hotkeys::Parse(L"Ctrl+Banana", &m, &vk), "hotkey rejects unknown key", 0);
    bool round = true;
    for (UINT k : {(UINT)VK_F11, (UINT)'M', (UINT)VK_XBUTTON2, (UINT)VK_NUMPAD5, (UINT)VK_OEM_PLUS})
        if (!Hotkeys::Parse(Hotkeys::Format(MOD_ALT, k), &m, &vk) || vk != k || m != MOD_ALT) round = false;
    check(round, "hotkey format/parse round trip", 0);
    {
        std::wstring ini = T + L"tao_selftest.ini";
        DeleteFileW(ini.c_str());
        Settings s = LoadSettings(ini);
        s.fps = 144; s.codec = L"hevc"; s.seconds = 90; s.mic_vol = 37;
        GameProfile g; g.exe = L"Test Game.exe"; g.name = L"Test Game"; g.capture = true; g.fps = 30; s.profiles.push_back(g);
        for (auto& h : s.hotkeys) if (h.first == L"screenshot") h.second = L"Ctrl+Shift+P";
        SaveSettings(ini, s);
        Settings r = LoadSettings(ini);
        bool ok = r.fps == 144 && r.codec == L"hevc" && r.hevc && r.seconds == 90 && r.mic_vol == 37 && r.Hotkey(L"screenshot") == L"Ctrl+Shift+P" &&
                  r.profiles.size() == 1 && r.profiles[0].fps == 30 && r.profiles[0].capture && r.games.size() == 1;
        check(ok, "settings save/load round trip (incl. game profile + hotkey)", 0);
        r.profiles.clear(); SaveSettings(ini, r);
        check(LoadSettings(ini).profiles.empty(), "removed game profile stays removed", 0);
        DeleteFileW(ini.c_str());
    }

    // --- keyboard + mouse overlay on the GPU, on a made-up gray NV12 frame (nothing captured) ---
    {
        ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
        int ky = -1, kv = -1, gap = -1, out = -1;
        const UINT W = 1920, H = 1080;
        if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) {
            std::vector<uint8_t> init(W * H * 3 / 2, 128);
            D3D11_SUBRESOURCE_DATA sd{init.data(), W};
            D3D11_TEXTURE2D_DESC td{W, H, 1, 1, DXGI_FORMAT_NV12, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
            InputStyle is; is.keys = true; is.key = L"FF0000";   // bottom left, 100%
            std::unique_ptr<InputViz, InputVizDeleter> iv(NewInputViz(is));
            ComPtr<ID3D11Texture2D> fr, st;
            if (SUCCEEDED(dev->CreateTexture2D(&td, &sd, &fr)) && InputVizDraw(iv.get(), dev.Get(), ctx.Get(), fr.Get(), W, H)) {
                td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                D3D11_MAPPED_SUBRESOURCE m;
                if (SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &st))) {
                    ctx->CopyResource(st.Get(), fr.Get());
                    if (SUCCEEDED(ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) {
                        auto* p = (const uint8_t*)m.pData;   // key W, left of its letter: frame (118, 932); its chroma sample (59, 466)
                        ky = p[932 * m.RowPitch + 118]; kv = p[(H + 466) * m.RowPitch + 59 * 2 + 1];
                        gap = p[932 * m.RowPitch + 146]; out = p[10 * m.RowPitch + 10];   // between W and E
                        ctx->Unmap(st.Get(), 0);
                    }
                }
            }
        }
        check(std::abs(ky - 63) <= 3 && std::abs(kv - 240) <= 4, "keyboard overlay: a red key comes out red (Y 63, V 240)", ky * 1000.0 + kv);
        check(gap == 128 && out == 128, "keyboard overlay: nothing behind the keys, the frame between them is untouched", gap);
    }

    // --- instant replay (with the keyboard + mouse panel drawn in, with blue keys) ---
    InputStyle tis; tis.keys = tis.mouse = true; tis.key = L"0000FF";
    a.video.SetInputStyle(tis);
    Sleep(8000);
    std::wstring path = T + L"tao_selftest.mp4";
    DeleteFileW(path.c_str());
    int64_t t = Now100ns();
    HRESULT hr = SaveClip(path, a.video.track, a.audio, 5);
    check(SUCCEEDED(hr), "clip saved", (double)(uint32_t)hr);
    check(true, "save time ms", (Now100ns() - t) / 1e4);
    check(GetFileAttributesW((path + L".part").c_str()) == INVALID_FILE_ATTRIBUTES, "no .part left behind", 0);
    double secs = 0; int frames = 0, astreams = 0;
    hr = ProbeClip(path, &secs, &frames, &astreams);
    check(SUCCEEDED(hr), "clip readable by Windows demuxer", (double)(uint32_t)hr);
    a.video.SetInputStyle(a.s.input);
    {
        UINT32 fw = 0, fh = 0;
        auto px = FrameAt(path, 2.0, &fw, &fh);
        float s = fh / 1080.f, pw = 0, ph = 0; InputPanelSize(tis, s, &pw, &ph);
        int tw = ((int)ceilf(pw) + 1) & ~1, th = ((int)ceilf(ph) + 1) & ~1, mg = (int)std::round(24 * s);
        int x0 = mg & ~1, y0 = ((int)fh - th - mg) & ~1;
        int b = -1, g = -1, r = -1;
        if (!px.empty() && y0 >= 0) {
            const uint8_t* q = &px[((size_t)(y0 + th / 2) * fw + x0 + (int)(8 * s)) * 4];   // Caps Lock, left of its icon
            b = q[0]; g = q[1]; r = q[2];
        }
        fprintf(f, "INFO  input panel check: frame %ux%u (%zu bytes), panel at %d,%d size %dx%d, bgr %d %d %d\n", fw, fh, px.size(), x0, y0, tw, th, b, g, r);
        check(b > 180 && g < 70 && r < 70, "keyboard + mouse panel is in the saved clip (bottom left)", b);
    }
    check(secs >= 5.0 && secs <= 6.2, "duration 5-6.2 s (starts on a keyframe <=1 s early)", secs);
    double fps = frames / (secs > 0 ? secs : 1);
    check(fps >= a.s.fps * 0.9 && fps <= a.s.fps * 1.05, "frame rate within 10% of target", fps);
    check(astreams == (int)a.audio.size(), "audio track count", astreams);
    check(a.video.stats.dropped <= a.video.stats.frames / 50, "dropped frames <= 2%", (double)a.video.stats.dropped);
    fprintf(f, "INFO  of %lld frames: %lld encoded, %lld dropped late (loop woke late), %lld busy (encoder full); encode latency %.1f ms\n",
            (long long)a.video.stats.frames.load(), (long long)a.video.stats.encoded.load(), (long long)a.video.stats.late.load(), (long long)a.video.stats.busy.load(), a.video.stats.enc_us / 1000.0);

    // --- file recording with pause/resume (same encoder as the replay) ---
    {
        std::wstring rp = T + L"tao_selftest_rec.mp4";
        DeleteFileW(rp.c_str());
        a.rec.want_keyframe = [&] { a.video.ForceKeyframe(); };
        hr = a.rec.Start(rp, a.video.track, a.audio, a.audio_names);
        check(SUCCEEDED(hr), "recording started", (double)(uint32_t)hr);
        Sleep(3000); a.rec.Pause(); Sleep(2000); a.rec.Resume(); Sleep(3000);
        double wall = a.rec.Seconds();
        a.rec.Stop(false);
        double rs = 0; int rf = 0, ra = 0;
        hr = ProbeClip(rp, &rs, &rf, &ra);
        check(SUCCEEDED(hr), "recording readable", (double)(uint32_t)hr);
        check(rs >= 5.0 && rs <= 7.0, "recording length excludes the 2 s pause (~6 s)", rs);
        check(wall >= 5.5 && wall <= 6.5, "recorder clock excludes the pause", wall);
        check(ra == (int)a.audio.size(), "recording audio tracks", ra);
        DeleteFileW(rp.c_str());
        std::wstring cp = T + L"tao_selftest_cancel.mp4";
        a.rec.Start(cp, a.video.track, a.audio, a.audio_names); Sleep(1500); a.rec.Stop(true);
        check(GetFileAttributesW(cp.c_str()) == INVALID_FILE_ATTRIBUTES && GetFileAttributesW((cp + L".part").c_str()) == INVALID_FILE_ATTRIBUTES,
              "cancelled recording leaves no file", 0);
    }

    // --- screenshot (full resolution of the recorded source) ---
    {
        // shared: a screenshot that comes after the wait is over must not write into what's on the stack by then
        struct Shot { std::mutex mx; std::condition_variable cv; bool done = false; UINT w = 0, h = 0; std::vector<uint8_t> px; };
        auto shot = std::make_shared<Shot>();
        a.video.RequestScreenshot([shot](std::vector<uint8_t>&& p, UINT w, UINT h) { std::lock_guard<std::mutex> l(shot->mx); shot->px = std::move(p); shot->w = w; shot->h = h; shot->done = true; shot->cv.notify_one(); });
        std::unique_lock<std::mutex> l(shot->mx);
        shot->cv.wait_for(l, std::chrono::seconds(3), [&] { return shot->done; });
        const bool done = shot->done; const UINT sw = shot->w, sh = shot->h; const auto& px = shot->px;
        if (!done) fprintf(f, "INFO  no screenshot within 3 s\n");
        check(done && sw > 0 && sh > 0 && px.size() == (size_t)sw * sh * 4, "screenshot captured", (double)sw);
        std::wstring sp = T + L"tao_selftest.png";
        hr = done && sw ? SaveImage(sp, px.data(), sw, sh, sw * 4, false) : E_FAIL;
        check(SUCCEEDED(hr) && GetFileAttributesW(sp.c_str()) != INVALID_FILE_ATTRIBUTES, "screenshot saved as PNG", (double)(uint32_t)hr);
        DeleteFileW(sp.c_str());
    }

    // --- anti-cheat guard on a fake Unreal-style install: <root>\EasyAntiCheat + <root>\G\Binaries\Win64\G.exe ---
    std::wstring root = T + L"tao_ac_test", exe = root + L"\\G\\Binaries\\Win64\\G.exe";
    for (const wchar_t* d : {L"", L"\\EasyAntiCheat", L"\\G", L"\\G\\Binaries", L"\\G\\Binaries\\Win64"}) CreateDirectoryW((root + d).c_str(), nullptr);
    check(AntiCheat(L"G.exe", exe) != nullptr, "game capture refused for a game with EasyAntiCheat beside it", 0);
    RemoveDirectoryW((root + L"\\EasyAntiCheat").c_str());
    check(AntiCheat(L"G.exe", exe) == nullptr, "game capture allowed for a plain game", 0);
    check(AntiCheat(L"VALORANT-Win64-Shipping.exe", root + L"\\VALORANT-Win64-Shipping.exe") != nullptr, "game capture refused for a known anti-cheat game", 0);
    for (const wchar_t* d : {L"\\G\\Binaries\\Win64", L"\\G\\Binaries", L"\\G", L""}) RemoveDirectoryW((root + d).c_str());
    if (a.video.stats.game) check(a.video.stats.game_frames >= a.video.stats.frames * 8 / 10, "game capture delivered >= 80% of frames", (double)a.video.stats.game_frames);

    // --- editor: two parts (one at 2x), crossfade, text, colour filter -> hardware export, then read back ---
    {
        Project p;
        p.segs.push_back({path, 0.5, 2.5, 1});
        p.segs.push_back({path, 3.0, 4.0, 2.0f});
        p.transition = 2; p.trans_dur = 0.4f;
        TextItem tx; tx.text = L"tone deaf self-test"; tx.start = 0.2; tx.end = 1.5; p.texts.push_back(tx);
        p.brightness = 0.1f; p.filter = 3; p.fade_out = 0.3f;
        ExportSettings xs; xs.width = 1280; xs.height = 720; xs.fps = 30; xs.path = T + L"tao_selftest_export.mp4";
        DeleteFileW(xs.path.c_str());
        int64_t t0 = Now100ns();
        auto job = StartExport(p, xs);
        for (int i = 0; i < 600 && !job->done; i++) Sleep(100);
        check(job->done && !job->failed, "editor export finished", (Now100ns() - t0) / 1e7);
        double es = 0; int ef = 0, ea = 0;
        HRESULT ehr = ProbeClip(xs.path, &es, &ef, &ea);
        double want = p.Duration();
        check(SUCCEEDED(ehr) && std::fabs(es - want) < 0.2, "export length matches the project (split + 2x + crossfade)", es);
        check(std::abs(ef - (int)std::lround(want * 30)) <= 3, "export frame count at 30 fps", ef);
        check(ea == 1, "export has one mixed audio track", ea);
        DeleteFileW(xs.path.c_str());
    }

    // --- window capture: the captured program exits (like a game closing) and the recorder stops without hanging ---
    {
        wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
        std::wstring exe = T + L"tao_testwin.exe";
        CopyFileW(self, exe.c_str(), FALSE);
        STARTUPINFOW si{sizeof si}; PROCESS_INFORMATION pi{};
        std::wstring cmd = L"\"" + exe + L"\" --testwindow";
        bool started = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);
        for (int i = 0; i < 50 && started && !FindProgramWindow(L"tao_testwin.exe"); i++) Sleep(100);
        bool found = started && FindProgramWindow(L"tao_testwin.exe");
        bool captured = false, crop_ok = false; double stop_s = -1; long crop_top = -1;
        if (found) {
            Settings ws = a.s; ws.source = L"window"; ws.window = L"tao_testwin.exe";
            auto ve = std::make_unique<VideoEngine>();
            if (SUCCEEDED(ve->Start(ws))) {
                for (int i = 0; i < 40 && !ve->stats.window; i++) Sleep(100);
                captured = ve->stats.window;
                crop_top = -1;
                if (HWND tw = FindProgramWindow(L"tao_testwin.exe")) {   // its title bar stays out of the video
                    RECT fr{}; DwmGetWindowAttribute(tw, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof fr);
                    RECT cr = WindowClientCrop(tw, fr.right - fr.left, fr.bottom - fr.top);
                    crop_top = cr.top; crop_ok = cr.top >= 20 && cr.bottom - cr.top < fr.bottom - fr.top;
                }
                Sleep(500);
                TerminateProcess(pi.hProcess, 0); WaitForSingleObject(pi.hProcess, 3000);   // gone, window and all
                auto stopped = std::make_shared<std::atomic<bool>>(false);
                int64_t t0 = Now100ns();
                VideoEngine* raw = ve.get();
                std::thread([raw, stopped] { raw->Stop(); *stopped = true; }).detach();
                for (int i = 0; i < 150 && !*stopped; i++) Sleep(100);
                stop_s = *stopped ? (Now100ns() - t0) / 1e7 : 99;
                if (!*stopped) ve.release();   // stuck: leave it alone (the self-test process ends soon)
            }
        }
        check(found && captured, "window capture: records a test program's window", captured);
        check(crop_ok, "window capture: the title bar is cropped out", crop_top);
        check(stop_s >= 0 && stop_s < 10, "window capture: stops promptly when the captured program exits", stop_s);
        if (pi.hProcess) { TerminateProcess(pi.hProcess, 0); CloseHandle(pi.hProcess); CloseHandle(pi.hThread); }
        // the game closes and the recorder carries on by itself: back to the display, still recording (no restart)
        PROCESS_INFORMATION p2{}; STARTUPINFOW s2{sizeof s2};
        bool fell_back = false; int64_t more = 0;
        if (CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &s2, &p2)) {
            for (int i = 0; i < 50 && !FindProgramWindow(L"tao_testwin.exe"); i++) Sleep(100);
            Settings keep = a.s;   // tao's own recorder in Game mode (a second one can't share the display capture)
            a.StopEngine(); a.s.source = L"window"; a.s.window = L"tao_testwin.exe";
            if (SUCCEEDED(a.StartEngine())) {
                for (int i = 0; i < 40 && !a.video.stats.window; i++) Sleep(100);
                TerminateProcess(p2.hProcess, 0); WaitForSingleObject(p2.hProcess, 3000);
                Sleep(2500);
                int64_t f1 = a.video.stats.frames; Sleep(1000); more = a.video.stats.frames - f1;
                fell_back = !a.video.stats.window && more > 20;
            }
            a.StopEngine(); a.s = keep; a.StartEngine();
            CloseHandle(p2.hProcess); CloseHandle(p2.hThread);
        }
        check(fell_back, "window capture: when the program exits, recording carries on from the display", (double)more);
        Sleep(300); DeleteFileW(exe.c_str());
    }

    // --- Compress: the plan for a long 1080p60 clip, then a real compress of the replay clip to a tight size ---
    {
        ExportSettings big = CompressSettings(60, 1920, 1080, 60, 20000, 20e6);
        check(big.height == 720 && big.fps == 30 && big.kbps > 2000 && big.kbps < 2500, "compress plan: 60 s of 1080p60 -> 720p30 at ~2.3 Mbps for 20 MB", big.kbps);
        ExportSettings small = CompressSettings(10, 1280, 720, 60, 3000, 20e6);
        check(small.height == 0 && small.kbps <= 3150, "compress plan: a clip already under the limit keeps its size and quality", small.kbps);
        double secs2 = 0; int fr2 = 0, as2 = 0;
        if (SUCCEEDED(ProbeClip(path, &secs2, &fr2, &as2)) && secs2 > 1) {
            Project p; p.segs.push_back({path, 0, secs2, 1});
            const double limit = 1.0e6;   // 1 MB for ~5 s: forces real compression
            ExportSettings xs = CompressSettings(secs2, 1280, 720, 60, 0, limit);
            xs.path = T + L"tao_selftest_compress.mp4";
            DeleteFileW(xs.path.c_str());
            auto job = StartExport(p, xs);
            for (int i = 0; i < 600 && !job->done; i++) Sleep(100);
            WIN32_FILE_ATTRIBUTE_DATA fa{}; uint64_t sz = 0;
            if (job->done && !job->failed && GetFileAttributesExW(xs.path.c_str(), GetFileExInfoStandard, &fa)) sz = ((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
            check(sz > 0 && sz <= limit, "compress: a real clip lands under the size limit (1 MB)", sz / 1e6);
            DeleteFileW(xs.path.c_str());
        }
    }

    // --- tao reuses names ("Roblox 1" after "Roblox 1" was deleted): the new clip must not get the old one's edits or pictures ---
    {
        double secs3 = 0; int fr3 = 0, as3 = 0;
        if (SUCCEEDED(ProbeClip(path, &secs3, &fr3, &as3)) && secs3 > 3) {
            std::wstring P = T + L"tao_selftest_reuse.mp4";
            CopyFileW(path.c_str(), P.c_str(), FALSE);
            Project ed; ed.segs.push_back({P, 0.5, secs3 - 0.5, 1});
            SaveProject(ed, P);
            Project back; bool kept = LoadProject(P, &back);   // same clip: its edit comes back
            std::shared_ptr<const Film> f1, f2;
            auto strip = [&](std::shared_ptr<const Film>* f) {   // a paused player makes it, and lets go of the file after
                Player pl; pl.SetProject(ed);
                for (int i = 0; i < 100 && !(*f = Filmstrip(P, secs3)); i++) Sleep(100);
            };
            strip(&f1);
            int drawn = 0; if (f1) for (auto& fr : f1->frames) drawn += !fr.empty();
            check(drawn == 40, "editor: the timeline gets its 40 pictures from the player's own decoder", drawn);
            DeleteFileW(P.c_str());
            CopyFileW(path.c_str(), P.c_str(), FALSE);   // a new clip under the same name, written now
            FILETIME now; GetSystemTimeAsFileTime(&now);
            HANDLE h = CreateFileW(P.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) { SetFileTime(h, nullptr, nullptr, &now); CloseHandle(h); }
            Project stale; bool reused = LoadProject(P, &stale);
            check(kept && !reused, "editor: a new clip with a deleted clip's name starts without the old clip's edits", reused);
            f2 = Filmstrip(P, secs3);
            check(f1 && f2 != f1, "editor: ...and without the old clip's timeline pictures", f1 != nullptr);
            Player pl; pl.SetProject(ed); pl.Seek(2); pl.Close();
            check(pl.Time() == 0, "preview: the next clip starts at 0:00, not where the last one stopped", pl.Time());
            DeleteFileW(P.c_str());
        }
    }

    // --- clip bot, without connecting to Discord: commands, finding clips, a real / command payload, the token, shrinking ---
    {
        BotCmd bc;
        bool p1 = BotParse(L"  ,p  clutch play ", &bc) && bc.name == L"p" && bc.arg == L"clutch play";
        bool p2 = BotParse(L",LIST", &bc) && bc.name == L"list" && bc.arg.empty();
        bool p3 = !BotParse(L"hello ,p x", &bc) && !BotParse(L",pizza time", &bc) && !BotParse(L",", &bc);
        check(p1 && p2 && p3, "clip bot: reads ,p and ,list and ignores other messages", 0);
        std::wstring vn, vt, vp;
        bool v1 = BotParse(L",val profile \"sai nara#demon\"", &bc) && bc.name == L"val" && !BotParse(L",help", &bc) && !BotParse(L",last", &bc);
        bool v2 = BotValId(L"profile \u201csai nara#demon\u201d", &vn, &vt, &vp) && vn == L"sai nara" && vt == L"demon" && vp == L"profile" && BotValId(L"match a b#1", &vn, &vt, &vp) && vp == L"match" && vn == L"a b";
        bool v3 = BotValId(L"\"a#b#1\"", &vn, &vt, &vp) && vn == L"a#b" && vt == L"1" && vp.empty() && !BotValId(L"profile nobody", &vn, &vt, &vp);
        check(v1 && v2 && v3, "clip bot: reads ,val and Riot IDs (quotes, spaces, profile); ,help and ,last are gone", 0);
        std::string vm = R"({"metadata":{"map":"Bind","mode":"Competitive","rounds_played":19,"game_start":1766300000},"rounds":[{"x":"]}\"["}],"kills":[[1,{"a":[]}]],)"
                         R"("players":{"all_players":[{"puuid":"me","team":"Red","character":"Reyna","damage_made":2812,"stats":{"score":4408,"kills":17,"deaths":8,"assists":3,"headshots":16,"bodyshots":30,"legshots":4}}]},)"
                         R"("teams":{"red":{"has_won":true,"rounds_won":13,"rounds_lost":6},"blue":{"has_won":false,"rounds_won":6,"rounds_lost":13}}})";
        check(BotValLine(vm, "me").find(L"**13\u20136** Bind \u00b7 Reyna \u00b7 **17/8/3** \u00b7 232 ACS \u00b7 32% HS \u00b7 <t:1766300000:R>") != std::wstring::npos,
              "clip bot: a Valorant match becomes one line (rounds and kills skipped)", 0);
        auto dl = [&](const wchar_t* in, const wchar_t* w, const wchar_t* v) { return BotDlId(in, &vn, &vp) && vn == w && vp == v; };
        check(BotParse(L",dl profile Some One", &bc) && bc.name == L"dl" && dl(L"profile Some One", L"Some One", L"profile") && dl(L"76561198060265728", L"100000000", L"") &&
              dl(L"match https://steamcommunity.com/profiles/76561198060265728/", L"100000000", L"match") && dl(L"https://steamcommunity.com/id/some_name/", L"id/some_name", L"") &&
              dl(L"[U:1:100000000]", L"100000000", L"") && dl(L"https://statlocker.gg/profile/100000000", L"100000000", L"") && !BotDlId(L" ", &vn, &vp) && !BotDlId(L"profile", &vn, &vp),
              "clip bot: reads ,dl with a Steam name, ID or profile link", 0);
        auto ow = [&](const wchar_t* in, const wchar_t* w, const wchar_t* v) { return BotOwId(in, &vn, &vp) && vn == w && vp == v; };
        check(BotParse(L",ow comp Name#1234", &bc) && bc.name == L"ow" && ow(L"comp Name#1234", L"Name#1234", L"comp") && ow(L"Name#1234", L"Name#1234", L"") && ow(L"heroes \"Some One\"", L"Some One", L"heroes") &&
              ow(L"profile https://steamcommunity.com/id/some_name/", L"id/some_name", L"profile") && ow(L"match", L"match", L"") && dl(L"comp x", L"comp x", L"") && !BotOwId(L"comp", &vn, &vp),
              "clip bot: reads ,ow with a BattleTag, Steam name or profile link", 0);
        std::string dh = R"([{"match_id":1,"hero_id":13,"start_time":1766200000,"game_mode":1,"match_mode":1,"player_team":0,"player_kills":1,"player_deaths":2,"player_assists":3,"net_worth":900,"match_duration_s":60,"match_result":1},)"
                         R"({"match_id":2,"hero_id":13,"start_time":1766300000,"game_mode":1,"match_mode":4,"player_team":1,"player_kills":14,"player_deaths":8,"player_assists":30,"net_worth":42600,"match_duration_s":2448,"match_result":1}])";
        check(BotDlLine(dh).find(L"**Victory** \u00b7 Haze \u00b7 Ranked \u00b7 14 / 8 / 30") == 0, "clip bot: the newest Deadlock match becomes one line", 0);
        {   // the stats cards come from the helper process, answer in a file (no player given: nothing is looked up)
            std::wstring base = T + L"tao_selftest_card"; wchar_t me[MAX_PATH]; GetModuleFileNameW(nullptr, me, MAX_PATH);
            if (FILE* q = _wfopen((base + L".req").c_str(), L"wb")) { fputs("{\"name\":\"dl\",\"arg\":\"\",\"slash\":true}", q); fclose(q); }
            std::wstring cl = L"\"" + std::wstring(me) + L"\" --card \"" + base + L"\"";
            STARTUPINFOW cs{sizeof cs}; PROCESS_INFORMATION cp{}; DWORD crc = 99; char ans[256] = {};
            if (CreateProcessW(nullptr, cl.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &cs, &cp)) { WaitForSingleObject(cp.hProcess, 30000); GetExitCodeProcess(cp.hProcess, &crc); CloseHandle(cp.hProcess); CloseHandle(cp.hThread); }
            if (FILE* q = _wfopen((base + L".json").c_str(), L"rb")) { fread(ans, 1, sizeof ans - 1, q); fclose(q); }
            DeleteFileW((base + L".req").c_str()); DeleteFileW((base + L".json").c_str());
            check(crc == 0 && strstr(ans, "Type a Steam name"), "clip bot: the card helper process answers", crc);
        }
        check(!WebSignInHere() || WebSignIn(L"https://example.invalid/done#access_token=ok", L"https://example.invalid/done#", T + L"tao_selftest_browser", nullptr, 20000).ends_with(L"#access_token=ok"),
              "clip bot: Windows' own browser opens for the Riot sign-in and hands over the address it ends on (no site is opened)", 0);
        std::vector<std::wstring> names = {L"nagi1", L"nagi", L"Roblox Game Client 2", L"3v1", L"bangbangchiken"};
        auto pick = [&](const std::wstring& q) { std::wstring top; int ts = 0; for (auto& n : names) { int s = BotScore(n, q); if (s > ts) { ts = s; top = n; } } return top; };
        check(pick(L"nagi") == L"nagi" && pick(L"game client") == L"Roblox Game Client 2" && pick(L"RGC2") == L"Roblox Game Client 2" &&
              pick(L"bang") == L"bangbangchiken" && pick(L"zzz").empty(), "clip bot: finds the right clip by name (exact, words, initials)", 0);
        std::string ix = R"({"id":"1","type":2,"token":"t","member":{"user":{"id":"4242","username":"x"}},"data":{"name":"p","options":[{"type":3,"name":"clip","value":"caf\u00e9 \"clutch\""}]}})";
        std::wstring who; BotCmd ic;
        check(BotReadInteraction(ix, &who, &ic) && who == L"4242" && ic.name == L"p" && ic.arg == L"caf\u00e9 \"clutch\"", "clip bot: reads a / command from Discord (user, command, clip name)", 0);
        auto mine = [](const char* rest, const char* me) { return BotRelayOk(std::string(R"({"id":"9","flags":128,"content":"","embeds":[],"attachments":[],"components":[])") + rest + "}", me); };
        const char* asked = R"(,"interaction_metadata":{"id":"8","type":2,"user":{"id":"4242"}})";
        check(mine(asked, "4242") && mine(R"(,"interaction":{"id":"8","user":{"id":"4242"}})", "4242") && !mine(asked, "4243") && !mine(asked, "") && !mine("", "") && !mine("", "4242") &&
              !BotRelayOk(std::string(R"({"embeds":[{"title":"x"}])") + asked + "}", "4242") && !BotRelayOk("", ""),
              "clip bot: a friend's PC answers only its own person's /p, once", 0);
        std::string card = BotClipCard(L"hell *1* \"x\"", L"VALORANT", 15.4, 1080, 60, 134107738000000000LL), odd = BotClipCard(L"\u5263", L"", 0, 0, 0, 0);
        check(card == "32768|### hell \\*1\\* \"x\"|attachment://hell_1_x.mp4|-# VALORANT \xC2\xB7 0:15 \xC2\xB7 1080p60 \xC2\xB7 <t:1766300200:R>" && odd == "32768|### \xE5\x89\xA3|attachment://clip.mp4",
              "clip bot: a clip becomes one post with its name, video and details", 0);
        std::wstring uv; std::string uu, us, hex(64, 'a'), link = "https://github.com/soui1l/tone-deaf/releases/download/v0.10.0/tone-deaf-setup.exe";
        auto rel = [&](const std::string& url, const std::string& digest) {
            return ReadRelease("{\"tag_name\":\"v0.10.0\",\"assets\":[{\"name\":\"tone-deaf-setup.exe\",\"digest\":" + digest + ",\"browser_download_url\":\"" + url + "\"}]}", &uv, &uu, &us); };
        check(rel(link, "\"sha256:" + hex + "\"") && uv == L"0.10.0" && uu == link && us == hex && !rel(link, "null") && !rel("https://example.com/x.exe", "\"sha256:" + hex + "\""),
              "updater: reads a GitHub release, refuses one without a checksum or from elsewhere", 0);
        check(NewerVersion(L"0.10.0", L"0.9.3") && !NewerVersion(L"0.3.1", L"0.3.1") && !NewerVersion(L"0.3.0", L"0.3.1") && !NewerVersion(L"x", L"0.3.1"), "updater: compares versions", 0);
        std::string srv = BotServerTest();
        if (!srv.empty()) Log("server test: %s", srv.c_str());
        check(srv.empty() && BotPurgeCount(L"") == 500 && BotPurgeCount(L"50") == 50 && BotPurgeCount(L"9999") == 500 && !BotPurgeCount(L"0") && !BotPurgeCount(L"-5") && !BotPurgeCount(L"all"),
              "clip bot: ,purge, ,remove and ,ping do what they should, only for the owner; ,gif only opens Discord's files", 0);
        std::wstring blob = BotProtectToken(L"MTU4.abc.def");
        check(blob.rfind(L"dpapi:", 0) == 0 && blob.find(L"MTU4") == std::wstring::npos && BotUnprotectToken(blob) == "MTU4.abc.def", "clip bot: the token is stored encrypted and reads back", 0);
        std::wstring out = T + L"tao_selftest_shrink.mp4";
        DeleteFileW(out.c_str());
        wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --shrink \"" + path + L"\" \"" + out + L"\" 800000";
        STARTUPINFOW si{sizeof si}; PROCESS_INFORMATION pi{}; DWORD rc = 99;
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, BELOW_NORMAL_PRIORITY_CLASS, nullptr, nullptr, &si, &pi)) {
            WaitForSingleObject(pi.hProcess, 120000); GetExitCodeProcess(pi.hProcess, &rc); CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
        }
        WIN32_FILE_ATTRIBUTE_DATA fa{}; double mb = GetFileAttributesExW(out.c_str(), GetFileExInfoStandard, &fa) ? fa.nFileSizeLow / 1e6 : 0;
        check(rc == 0 && mb > 0 && mb <= 0.8, "clip bot: a clip over the limit is shrunk to fit, by the helper process", mb);
        DeleteFileW(out.c_str());
        out = T + L"tao_selftest.gif";
        int grc = MakeGif(path, out, 9.5e6);
        mb = GetFileAttributesExW(out.c_str(), GetFileExInfoStandard, &fa) ? fa.nFileSizeLow / 1e6 : 0;
        check(grc == 0 && mb > 0 && mb <= 9.5, "clip bot: a clip becomes a GIF that fits Discord's limit", mb);
        DeleteFileW(out.c_str());
    }

    // --- system audio records other apps but not TAO's own sounds (clip sound, previews). 19 kHz: too high to hear ---
    if (a.s.system_audio && a.s.out_device.empty()) {
        std::wstring wav = T + L"tao_selftest_tone.wav";
        {
            const uint32_t rate = 48000, n = rate * 2, bytes = n * 2;
            std::vector<uint8_t> w(44 + bytes);
            auto p32 = [&](size_t at, uint32_t v) { memcpy(&w[at], &v, 4); };
            auto p16 = [&](size_t at, uint16_t v) { memcpy(&w[at], &v, 2); };
            memcpy(&w[0], "RIFF", 4); p32(4, 36 + bytes); memcpy(&w[8], "WAVEfmt ", 8); p32(16, 16); p16(20, 1); p16(22, 1); p32(24, rate);
            p32(28, rate * 2); p16(32, 2); p16(34, 16); memcpy(&w[36], "data", 4); p32(40, bytes);
            for (uint32_t i = 0; i < n; i++) { int16_t s = (int16_t)(0.05 * 32767 * std::sin(2 * 3.14159265358979 * 19000.0 * i / rate)); memcpy(&w[44 + i * 2], &s, 2); }
            if (FILE* tf = _wfopen(wav.c_str(), L"wb")) { fwrite(w.data(), 1, w.size(), tf); fclose(tf); }
        }
        auto loudest = [&](int ms) { float m = 0; for (int i = 0; i < ms / 20; i++) { m = std::max(m, a.sys.level.load()); Sleep(20); } return m; };
        float quiet = loudest(800);
        PlaySoundW(wav.c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);   // from TAO itself
        float own = loudest(1600);
        PlaySoundW(nullptr, nullptr, 0);
        float after = loudest(600);   // something else started playing meanwhile? then the reading isn't the tone
        // from another app: started through WMI so it isn't TAO's child (TAO's process tree is left out on purpose)
        std::wstring cmd = L"powershell.exe -NoProfile -Command \"Invoke-CimMethod -ClassName Win32_Process -MethodName Create -Arguments @{CommandLine="
                           L"'powershell.exe -NoProfile -Command (New-Object Media.SoundPlayer ''" + wav + L"'').PlaySync()'}\"";
        STARTUPINFOW si{sizeof si}; PROCESS_INFORMATION pi{};
        float other = 0;
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            other = loudest(6000);   // WMI + PowerShell start-up, then the 2 s tone
            WaitForSingleObject(pi.hProcess, 5000); CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        }
        DeleteFileW(wav.c_str());
        if (quiet < 0.01f && after < 0.01f) {
            check(other > 0.03f, "system audio records other apps", other);
            check(own < 0.02f, "system audio leaves out TAO's own sounds", own);
        } else fprintf(f, "INFO  system audio check skipped: something else is playing (level %.2f / %.2f)\n", quiet, after);
    }

    {   // --- Discord status text (always; the pipe test below needs Discord closed) ---
        DiscordState ds; ds.on = true; ds.game = L"Deadlock"; ds.mode = 0; ds.url = L"https://github.com/soui1l/TAO";
        std::string j = DiscordActivityJson(ds);
        ds.url.clear();
        std::string k = DiscordActivityJson(ds);
        check(j.find("\"details\":\"xoxo\"") != std::string::npos && j.find("\"label\":\"use tone deaf\",\"url\":\"https://github.com/soui1l/TAO\"") != std::string::npos &&
              k.find("buttons") == std::string::npos && j.find("Deadlock") == std::string::npos, "discord: \"xoxo\" + the use tone deaf button (none without a link)", (double)j.size());
    }
    // --- Discord: handshake + status over the local pipe, against a stand-in for the Discord app (skipped if Discord runs) ---
    if (!DiscordRunning()) {
        HANDLE sp = CreateNamedPipeW(L"\\\\.\\pipe\\discord-ipc-0", PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_WAIT, 1, 65536, 65536, 0, nullptr);
        std::string hello, act;
        std::thread srv([&] {
            auto frame = [&](std::string* out) {
                int32_t hd[2]; DWORD n = 0;
                if (!ReadFile(sp, hd, 8, &n, nullptr) || n != 8) return false;
                out->assign(hd[1], '\0');
                return ReadFile(sp, out->data(), hd[1], &n, nullptr) && n == (DWORD)hd[1];
            };
            auto reply = [&](const char* j) { int32_t hd[2] = {1, (int32_t)strlen(j)}; DWORD n; WriteFile(sp, hd, 8, &n, nullptr); WriteFile(sp, j, hd[1], &n, nullptr); };
            if (!ConnectNamedPipe(sp, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) return;
            if (frame(&hello)) reply("{\"cmd\":\"DISPATCH\",\"data\":{\"v\":1,\"user\":{\"id\":\"100000000000000042\",\"username\":\"stand-in\"}},\"evt\":\"READY\"}");
            if (frame(&act)) reply("{\"cmd\":\"SET_ACTIVITY\",\"evt\":null}");
        });
        DiscordState ds; ds.on = true; ds.game = L"Bob's \"Quote\" Game"; ds.mode = 0; ds.since = 1700000000; ds.url = L"https://example.com/tao";
        DiscordUpdate(ds);
        for (int i = 0; i < 50 && act.empty(); i++) Sleep(100);
        if (act.empty()) { CancelIoEx(sp, nullptr); DisconnectNamedPipe(sp); }
        srv.join();
        CloseHandle(sp);
        check(hello.find("\"client_id\":\"1583451939943751702\"") != std::string::npos, "discord: handshake with TAO's application id", (double)hello.size());
        check(act.find("\"details\":\"tao\"") != std::string::npos && act.find("\"label\":\"get\"") != std::string::npos &&
              act.find("\"start\":1700000000000") != std::string::npos && act.find("\"url\":\"https://example.com/tao\"") != std::string::npos,
              "discord: status has the game (escaped), state, start time and button", (double)act.size());
        auto users = DiscordLocalUsers();
        check(std::find(users.begin(), users.end(), "100000000000000042") != users.end(), "clip bot: learns who's signed in to Discord on this PC", (double)users.size());
        DiscordUpdate(DiscordState{});   // off again
    } else {
        fprintf(f, "INFO  discord check skipped: the Discord app is running\n");
        bool asked = DiscordProbeUser();   // the real Discord app: who's signed in (kept on this PC only)
        check(asked && !DiscordLocalUsers().empty(), "clip bot: learns who's signed in to Discord on this PC", (double)DiscordLocalUsers().size());
    }

    // --- clip names: "<Game> <N>", one more than the highest number already in the folder ---
    {
        std::wstring dir = T + L"tao_selftest_names";
        CreateDirectoryW(dir.c_str(), nullptr);
        for (const wchar_t* f : {L"\\Selftest Game 1.mp4", L"\\Selftest Game 7.png", L"\\Selftest Game x.mp4"}) CloseHandle(CreateFileW((dir + f).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr));
        std::wstring keep = a.current_game;
        a.current_game = L"Selftest Game";
        std::wstring p = a.NewClipPath(L".mp4", dir);
        a.current_game = L"";
        std::wstring q = a.NewClipPath(L".mp4", dir);
        a.current_game = keep;
        check(p == dir + L"\\Selftest Game 8.mp4" && q == dir + L"\\Desktop 1.mp4", "clip names: game + next number (Desktop without a game)", 0);
        for (const wchar_t* f : {L"\\Selftest Game 1.mp4", L"\\Selftest Game 7.png", L"\\Selftest Game x.mp4"}) DeleteFileW((dir + f).c_str());
        RemoveDirectoryW(dir.c_str());
    }
    // --- clip sound: a short Windows sound decodes (nothing is played) ---
    {
        wchar_t win[MAX_PATH]; GetWindowsDirectoryW(win, MAX_PATH);
        std::wstring snd = std::wstring(win) + L"\\Media\\Windows Notify System Generic.wav";
        double secs = 0;
        if (GetFileAttributesW(snd.c_str()) != INVALID_FILE_ATTRIBUTES) check(CheckSoundFile(snd, &secs) && secs > 0.1 && secs < 5, "a sound file decodes and reports its length", secs);
    }

    LibraryFolders(T, check);
    // --- library: import by reference, metadata + thumbnail, rename, favorite, tags ---
    {
        Library& L = Library::Get();
        int n = L.Import({path});
        check(n == 1, "library imports a clip by reference", n);
        ClipInfo c{};
        for (int i = 0; i < 100 && !(L.Get(path, &c) && c.probed && !L.ThumbPath(path).empty()); i++) Sleep(100);
        check(c.probed && c.duration > 4.5 && c.width == a.video.out_w, "library read clip duration + resolution", c.duration);
        check(!L.ThumbPath(path).empty(), "library made a thumbnail", 0);
        L.SetFav(path, true); L.SetTags(path, L"test, selftest");
        std::wstring np = L.Rename(path, L"tao_selftest_renamed");
        ClipInfo r{};
        check(!np.empty() && L.Get(np, &r) && r.fav && r.tags == L"test, selftest" && !L.ThumbPath(np).empty(), "rename keeps favorite, tags, thumbnail", 0);
        check(L.Rename(np, L"bad:name").empty(), "rename rejects invalid file names", 0);
        {   // renamed before its thumbnail was made: the new name still gets one
            std::wstring fresh = T + L"tao_selftest_fresh.mp4";
            CopyFileW(np.c_str(), fresh.c_str(), FALSE);
            L.Import({fresh});
            std::wstring fn = L.Rename(fresh, L"tao_selftest_fresh_renamed");
            for (int i = 0; i < 150 && !fn.empty() && L.ThumbPath(fn).empty(); i++) Sleep(100);
            check(!fn.empty() && !L.ThumbPath(fn).empty(), "a clip renamed before its thumbnail exists still gets one", 0);
            if (!fn.empty()) DeleteFileW(fn.c_str());
        }
        path = np.empty() ? path : np;
        LinkCommand(a, kCmdLibAdd, path + L"\nSelftest Game\n1.50;2.25;");   // how the recorder hands a clip to the window process
        ClipInfo h{};
        check(L.Get(path, &h) && h.game == L"Selftest Game" && h.marks.size() == 2 && std::abs(h.marks[1] - 2.25) < 0.01,
              "clip handed over by the recorder keeps game + bookmarks", (double)h.marks.size());
        DeleteFileW(path.c_str());
        L.Rescan();
        bool gone = false;
        for (int i = 0; i < 50 && !gone; i++) { Sleep(100); gone = !L.Get(path, &r); }
        check(gone, "a clip deleted outside TAO leaves the library on rescan", 0);
    }
    fprintf(f, "%s  clip: %ls\nencoder: %ls (%ls)\n", fails ? "FAILED" : "ALL PASSED", path.c_str(), a.video.encoder_name.c_str(), a.video.codec_used.c_str());
    fclose(f);
    return fails ? 1 : 0;
}
