// TAO.exe --selftest <out.txt>: end-to-end checks on the real engine and hardware (no mocks). PASS/FAIL per line,
// exit code 0 only if everything passed. Used after every build (build\gt.ps1, docs/TESTING.md).
#include "app.h"
#include "library.h"
#include "editor.h"
#include <cmath>
#include <mmsystem.h>
#include <cstdio>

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

    // --- instant replay ---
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
        std::mutex mx; std::condition_variable cv; bool done = false; UINT sw = 0, sh = 0; std::vector<uint8_t> px;
        a.video.RequestScreenshot([&](std::vector<uint8_t>&& p, UINT w, UINT h) { std::lock_guard<std::mutex> l(mx); px = std::move(p); sw = w; sh = h; done = true; cv.notify_one(); });
        std::unique_lock<std::mutex> l(mx);
        cv.wait_for(l, std::chrono::seconds(3), [&] { return done; });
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
        TextItem tx; tx.text = L"TAO self-test"; tx.start = 0.2; tx.end = 1.5; p.texts.push_back(tx);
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
        if (quiet < 0.01f) {
            check(other > 0.03f, "system audio records other apps", other);
            check(own < 0.02f, "system audio leaves out TAO's own sounds", own);
        } else fprintf(f, "INFO  system audio check skipped: something else is playing (level %.2f)\n", quiet);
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
