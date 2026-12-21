// Games: the game library (detected + added games), installed-game scan, and per-game recording profiles.
#include "pages.h"
#include "../games.h"
#include <shellapi.h>
#include <algorithm>

namespace page {
namespace {
std::mutex g_scan_m;
std::vector<InstalledGame> g_installed;
bool g_scanning = false, g_scanned = false;
std::wstring g_sel;  // selected profile exe
std::map<std::wstring, ComPtr<ID2D1Bitmap1>> g_icons;

void StartScan() {
    { std::lock_guard<std::mutex> l(g_scan_m); if (g_scanning) return; g_scanning = true; }
    std::thread([] {
        auto r = ScanInstalledGames();
        std::lock_guard<std::mutex> l(g_scan_m);
        g_installed = std::move(r); g_scanning = false; g_scanned = true;
        if (AppReady()) TheApp().RunOnMain([] { MainWindowRefresh(); });
    }).detach();
}

int Pick(const int* vals, int n, int v) { for (int i = 0; i < n; i++) if (vals[i] == v) return i; return 0; }
}  // namespace

// A program's own icon as a bitmap (cached until the window closes).
ID2D1Bitmap* ExeIcon(Ui& u, const std::wstring& path) {
    if (path.empty()) return nullptr;
    auto it = g_icons.find(path);
    if (it != g_icons.end()) return it->second.Get();
    ComPtr<ID2D1Bitmap1> bmp;
    SHFILEINFOW fi{};
    if (SHGetFileInfoW(path.c_str(), 0, &fi, sizeof fi, SHGFI_ICON | SHGFI_LARGEICON) && fi.hIcon && u.Wic()) {
        ComPtr<IWICBitmap> wb; ComPtr<IWICFormatConverter> cv;
        if (SUCCEEDED(u.Wic()->CreateBitmapFromHICON(fi.hIcon, &wb)) && SUCCEEDED(u.Wic()->CreateFormatConverter(&cv)) &&
            SUCCEEDED(cv->Initialize(wb.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
            u.Dc()->CreateBitmapFromWicBitmap(cv.Get(), nullptr, &bmp);
        DestroyIcon(fi.hIcon);
    }
    g_icons[path] = bmp;
    return bmp.Get();
}

void GamesRelease() { g_icons.clear(); }   // window closing: the icons hold the window's GPU device

void Games(Ctx& c) {
    Ui& u = c.u; App& a = c.a; Settings& d = c.d;
    if (!g_scanned) StartScan();
    float x = c.r.x + 32, y = c.r.y + 28, w = c.r.w - 64;
    Header(u, {x, y, w - 360, 64}, L"Games", L"tone deaf detects games when they run. Each game can have its own recording settings.");
    if (u.Button(Ui::Id(L"g-add"), {x + w - 170, y + 10, 170, 38}, L"Add a game...", icon::Add, true)) {
        auto f = PickFiles(nullptr, false, L"Programs", L"*.exe");
        if (!f.empty()) {
            std::wstring exe = f[0].substr(f[0].find_last_of(L'\\') + 1);
            auto it = std::find_if(d.profiles.begin(), d.profiles.end(), [&](auto& g) { return _wcsicmp(g.exe.c_str(), exe.c_str()) == 0; });
            if (it == d.profiles.end()) { GameProfile g; g.exe = exe; g.name = exe.substr(0, exe.find_last_of(L'.')); g.path = f[0]; d.profiles.push_back(g); }
            else { it->hidden = false; it->path = f[0]; }
            g_sel = exe; Commit(c);
        }
    }
    if (u.Button(Ui::Id(L"g-scan"), {x + w - 350, y + 10, 170, 38}, g_scanning ? L"Scanning..." : L"Scan installed", icon::Refresh, false, !g_scanning)) StartScan();
    y += 80;

    // ---------------- left: library list ----------------
    float lw = std::min(420.f, w * 0.42f), rx = x + lw + 24, rw = w - lw - 24;
    Rect list{x, y, lw, c.r.B() - y - 20};
    Card(u, list);
    BeginScroll(u, Ui::Id(L"g-list"), list.Inset(4));
    float ly = list.y + 10;
    std::vector<GameProfile*> lib;
    for (auto& g : d.profiles) if (!g.hidden) lib.push_back(&g);
    std::sort(lib.begin(), lib.end(), [](auto* p, auto* q) { return _wcsicmp(p->name.c_str(), q->name.c_str()) < 0; });
    u.Text({x + 16, ly, lw - 32, 22}, L"YOUR GAMES (" + std::to_wstring(lib.size()) + L")", kSmallBold, u.th.faint);
    ly += 30;
    if (lib.empty()) { u.Text({x + 16, ly, lw - 32, 60}, L"No games yet. Start a game and tone deaf adds it, or add one from the installed list below.", kSmall, u.th.sub, kLeft, false, true); ly += 64; }
    for (auto* g : lib) {
        Rect r{x + 8, ly, lw - 16, 56};
        bool on = _wcsicmp(g_sel.c_str(), g->exe.c_str()) == 0, hv = u.Hover(r), running = _wcsicmp(a.current_game_exe.c_str(), g->exe.c_str()) == 0;
        if (hv) u.hand = true;
        if (on || hv) u.Fill(r, on ? Alpha(u.th.accent, 0.16f) : u.th.hover, 9);
        if (ID2D1Bitmap* ic = ExeIcon(u, g->path)) u.Image({r.x + 10, r.y + 12, 32, 32}, ic, 1, false);
        else u.Icon({r.x + 10, r.y + 12, 32, 32}, icon::Game, u.th.sub);
        u.Text({r.x + 52, r.y + 8, r.w - 150, 22}, g->name, kBodyBold, u.th.text);
        std::wstring tags = g->capture ? L"Game capture" : L"Screen capture";
        if (g->auto_record || d.auto_record) tags += L" · Auto-record";
        u.Text({r.x + 52, r.y + 30, r.w - 150, 18}, tags, kSmall, u.th.sub);
        if (running) Pill(u, {r.R() - 84, r.y + 18, 74, 22}, L"Running", u.th.ok);
        if (hv && u.pressed) g_sel = g->exe;
        ly += 60;
    }
    ly += 12;
    {
        std::lock_guard<std::mutex> l(g_scan_m);
        std::vector<InstalledGame*> extra;
        for (auto& ig : g_installed) {
            bool known = std::any_of(d.profiles.begin(), d.profiles.end(), [&](auto& g) { return !g.hidden && _wcsicmp(g.exe.c_str(), ig.exe.c_str()) == 0; });
            if (!known) extra.push_back(&ig);
        }
        u.Text({x + 16, ly, lw - 32, 22}, g_scanning ? L"SCANNING STEAM, EPIC AND GOG..." : L"INSTALLED (" + std::to_wstring(extra.size()) + L")", kSmallBold, u.th.faint);
        ly += 30;
        for (auto* ig : extra) {
            Rect r{x + 8, ly, lw - 16, 50};
            if (ID2D1Bitmap* ic = ExeIcon(u, ig->path)) u.Image({r.x + 10, r.y + 11, 28, 28}, ic, 1, false);
            else u.Icon({r.x + 10, r.y + 11, 28, 28}, icon::Game, u.th.faint);
            u.Text({r.x + 48, r.y + 6, r.w - 140, 22}, ig->name, kBody, u.th.text);
            u.Text({r.x + 48, r.y + 27, r.w - 140, 18}, ig->source, kSmall, u.th.faint);
            if (u.Button(Ui::Id(ig->exe.c_str(), 61), {r.R() - 80, r.y + 9, 72, 32}, L"Add")) {
                auto it = std::find_if(d.profiles.begin(), d.profiles.end(), [&](auto& g) { return _wcsicmp(g.exe.c_str(), ig->exe.c_str()) == 0; });
                if (it == d.profiles.end()) { GameProfile g; g.exe = ig->exe; g.name = ig->name; g.path = ig->path; d.profiles.push_back(g); }
                else { it->hidden = false; it->name = ig->name; it->path = ig->path; }
                g_sel = ig->exe; Commit(c);
            }
            ly += 54;
        }
    }
    EndScroll(u, Ui::Id(L"g-list"), ly + 10);

    // ---------------- right: profile editor ----------------
    auto it = std::find_if(d.profiles.begin(), d.profiles.end(), [&](auto& g) { return !g.hidden && _wcsicmp(g.exe.c_str(), g_sel.c_str()) == 0; });
    if (it == d.profiles.end()) {
        Rect e = Card(u, {rx, y, rw, 200});
        u.Icon({e.x, e.y + 30, e.w, 40}, icon::Game, u.th.faint, kIconBig);
        u.Text({e.x + 20, e.y + 84, e.w - 40, 80}, L"Select a game to change how tone deaf records it: quality, audio, game capture, automatic recording and its own hotkey.", kBody, u.th.sub, kCenter, false, true);
        return;
    }
    GameProfile& g = *it;
    Rect pane{rx, y, rw, c.r.B() - y - 20};
    Card(u, pane);
    BeginScroll(u, Ui::Id(L"g-prof"), pane.Inset(2));
    float py = pane.y + 18, px = rx, pw = rw;
    if (ID2D1Bitmap* ic = ExeIcon(u, g.path)) u.Image({px + 20, py, 44, 44}, ic, 1, false);
    std::wstring name = g.name;
    if (u.TextInput(Ui::Id(L"g-name"), {px + 76, py + 2, pw - 260, 40}, &name, L"Game name", true)) { g.name = name.empty() ? g.exe : name; Commit(c); }
    if (u.Button(Ui::Id(L"g-remove"), {px + pw - 168, py + 4, 148, 36}, L"Remove", icon::Delete)) {
        std::wstring exe = g.exe;
        u.ShowModal({L"Remove " + g.name + L"?", L"tone deaf forgets its settings and won't treat it as a game any more (clips are not touched).", L"Remove", L"Cancel", true,
                     [exe, &c] { for (auto& p : c.d.profiles) if (p.exe == exe) p.hidden = true; Commit(c); g_sel.clear(); }});
    }
    py += 60;
    Rect r = Row(u, px, py, pw, L"Program", g.path.empty() ? g.exe : g.path, 150);
    if (u.Button(Ui::Id(L"g-path"), r, L"Change...", icon::Folder)) {
        auto f = PickFiles(nullptr, false, L"Programs", L"*.exe");
        if (!f.empty()) { g.path = f[0]; g.exe = f[0].substr(f[0].find_last_of(L'\\') + 1); g_sel = g.exe; Commit(c); }
    }
    Divider(u, px, py, pw);
    const wchar_t* ac = AntiCheat(g.exe, g.path);
    r = Row(u, px, py, pw, L"Game capture", ac ? std::wstring(L"Not available: ") + ac + L". tone deaf records the screen for this game to keep your account safe."
                                               : L"Record straight from the game (lower FPS cost than screen capture). Loads a small tone deaf file into the game, like OBS; only for single-player or casual games without anti-cheat. Direct3D 11 games.", 60);
    if (!ac) { bool v = g.capture; if (u.Toggle(Ui::Id(L"g-cap"), r, &v)) { g.capture = v; Commit(c); } }
    else u.Icon(r, icon::Shield, u.th.warn);
    Divider(u, px, py, pw);
    r = Row(u, px, py, pw, L"Record automatically", L"Start a recording when this game starts; stop when it closes.", 60);
    { bool v = g.auto_record; if (u.Toggle(Ui::Id(L"g-auto"), r, &v)) { g.auto_record = v; Commit(c); } }
    Divider(u, px, py, pw);
    static const int lens[] = {0, 15, 30, 60, 90, 120, 180};
    r = Row(u, px, py, pw, L"Replay length", L"", 220);
    { int i = Pick(lens, 7, g.seconds); if (u.Dropdown(Ui::Id(L"g-len"), r, {L"Same as global", L"15 s", L"30 s", L"1 min", L"90 s", L"2 min", L"3 min"}, &i)) { g.seconds = lens[i]; Commit(c); } }
    Divider(u, px, py, pw);
    static const int fpss[] = {0, 30, 60, 90, 120, 144, 165, 240};
    r = Row(u, px, py, pw, L"Frame rate", L"", 220);
    { int i = Pick(fpss, 8, g.fps); if (u.Dropdown(Ui::Id(L"g-fps"), r, {L"Same as global", L"30", L"60", L"90", L"120", L"144", L"165", L"240"}, &i)) { g.fps = fpss[i]; Commit(c); } }
    Divider(u, px, py, pw);
    static const int hs[] = {0, 720, 1080, 1440, 2160};
    r = Row(u, px, py, pw, L"Resolution", L"", 220);
    { int i = Pick(hs, 5, g.height); if (u.Dropdown(Ui::Id(L"g-res"), r, {L"Same as global", L"720p", L"1080p", L"1440p", L"4K"}, &i)) { g.height = hs[i]; Commit(c); } }
    Divider(u, px, py, pw);
    static const int ks[] = {0, 6000, 10000, 15000, 20000, 30000, 50000};
    r = Row(u, px, py, pw, L"Bitrate", L"", 220);
    { int i = Pick(ks, 7, g.video_kbps); if (u.Dropdown(Ui::Id(L"g-kbps"), r, {L"Same as global", L"6 Mbps", L"10 Mbps", L"15 Mbps", L"20 Mbps", L"30 Mbps", L"50 Mbps"}, &i)) { g.video_kbps = ks[i]; Commit(c); } }
    Divider(u, px, py, pw);
    r = Row(u, px, py, pw, L"Microphone", L"", 220);
    { int i = g.mic + 1; if (u.Dropdown(Ui::Id(L"g-mic"), r, {L"Same as global", L"Off for this game", L"On for this game"}, &i)) { g.mic = i - 1; Commit(c); } }
    Divider(u, px, py, pw);
    r = Row(u, px, py, pw, L"System audio", L"", 220);
    { int i = g.system + 1; if (u.Dropdown(Ui::Id(L"g-sys"), r, {L"Same as global", L"Off for this game", L"On for this game"}, &i)) { g.system = i - 1; Commit(c); } }
    Divider(u, px, py, pw);
    r = Row(u, px, py, pw, L"Save replay hotkey", L"A different save key while this game runs (empty = the global " + a.s.Hotkey(L"save") + L").", 220);
    {
        std::wstring key = L"game:" + g.exe;
        bool cap = KeyCaptureActive(key);
        if (u.Button(Ui::Id(L"g-hk"), {r.x, r.y, 150, r.h}, cap ? L"Press keys..." : g.hk_save.empty() ? L"Global" : g.hk_save, icon::Keyboard, cap)) BeginKeyCapture(key);
        if (u.Button(Ui::Id(L"g-hkclr"), {r.x + 158, r.y, 62, r.h}, L"Clear")) { g.hk_save.clear(); Commit(c); }
        std::wstring combo;
        if (TakeCapturedKey(key, &combo)) { g.hk_save = combo; Commit(c); a.HotkeysResume(); }
    }
    Divider(u, px, py, pw);
    r = Row(u, px, py, pw, L"Screenshot format", L"", 220);
    { int i = g.shot_format == L"png" ? 1 : g.shot_format == L"jpg" ? 2 : 0;
      if (u.Dropdown(Ui::Id(L"g-shot"), r, {L"Same as global", L"PNG", L"JPEG"}, &i)) { g.shot_format = i == 1 ? L"png" : i == 2 ? L"jpg" : L""; Commit(c); } }
    EndScroll(u, Ui::Id(L"g-prof"), py + 30);
}
}  // namespace page
