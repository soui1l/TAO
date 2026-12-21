// Performance dashboard: TAO's own measured resource use (never estimated). History comes from App's 1 Hz sampler
// (a few bytes per second); GPU engine counters are queried from Windows only while this page is open.
#include "pages.h"
#include <cwctype>
#include <pdh.h>
#include <algorithm>

namespace page {
namespace {
struct Gpu {
    PDH_HQUERY q = nullptr;
    PDH_HCOUNTER c = nullptr;
    int64_t last = 0;
    float g3d = -1, enc = -1;
    void Sample() {
        if (NowMs() - last < 2000) return;
        last = NowMs();
        if (!q) {
            if (PdhOpenQueryW(nullptr, 0, &q) != ERROR_SUCCESS) { q = nullptr; return; }
            wchar_t path[128]; swprintf(path, 128, L"\\GPU Engine(pid_%lu_*)\\Utilization Percentage", TheApp().recorder_pid ? TheApp().recorder_pid : GetCurrentProcessId());   // the recorder's GPU use, also from the window process
            if (PdhAddEnglishCounterW(q, path, 0, &c) != ERROR_SUCCESS) { PdhCloseQuery(q); q = nullptr; return; }
            PdhCollectQueryData(q);
            return;
        }
        if (PdhCollectQueryData(q) != ERROR_SUCCESS) return;
        DWORD size = 0, n = 0;
        PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &size, &n, nullptr);
        if (!size) { g3d = enc = 0; return; }
        std::vector<BYTE> buf(size);
        auto* items = (PDH_FMT_COUNTERVALUE_ITEM_W*)buf.data();
        if (PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &size, &n, items) != ERROR_SUCCESS) return;
        float a = 0, e = 0;
        for (DWORD i = 0; i < n; i++) {
            std::wstring name = items[i].szName;
            if (name.find(L"engtype_3D") != std::wstring::npos) a += (float)items[i].FmtValue.doubleValue;
            else if (name.find(L"engtype_VideoEncode") != std::wstring::npos) e += (float)items[i].FmtValue.doubleValue;
        }
        g3d = a; enc = e;
    }
    void Close() { if (q) PdhCloseQuery(q); q = nullptr; c = nullptr; g3d = enc = -1; }
} g_gpu;
std::vector<float> g_g3d, g_enc;
}  // namespace

void Perf(Ctx& c) {
    Ui& u = c.u; App& a = c.a;
    g_gpu.Sample();
    if (g_gpu.g3d >= 0 && (g_g3d.empty() || u.Dt() > 0)) {
        static int64_t pushed = 0;
        if (NowMs() - pushed >= 2000) { g_g3d.push_back(g_gpu.g3d); g_enc.push_back(g_gpu.enc); pushed = NowMs(); if (g_g3d.size() > 450) { g_g3d.erase(g_g3d.begin()); g_enc.erase(g_enc.begin()); } }
    }
    u.RequestFrame(1000);
    static int range = 1;
    BeginScroll(u, Ui::Id(L"perf-scroll"), c.r);
    float x = c.r.x + 32, w = c.r.w - 64, y = c.r.y + 28;
    Header(u, {x, y, w - 320, 64}, L"Performance", L"What tone deaf itself costs, measured live. Nothing here is estimated.");
    u.Segmented(Ui::Id(L"perf-range"), {x + w - 300, y + 10, 300, 38}, {L"1 min", L"5 min", L"15 min"}, &range);
    y += 80;
    size_t want = range == 0 ? 60 : range == 1 ? 300 : 900;
    size_t n = std::min(want, a.perf.size());
    auto series = [&](float PerfSample::*f) { std::vector<float> v; for (size_t i = a.perf.size() - n; i < a.perf.size(); i++) v.push_back(a.perf[i].*f); return v; };
    PerfSample cur = a.perf.empty() ? PerfSample{} : a.perf.back();

    struct Tile { const wchar_t* name; float val; const wchar_t* fmt; const wchar_t* help; };
    Tile tiles[] = {
        {L"tone deaf CPU", cur.cpu, L"%.2f %%", L"of the whole machine"}, {L"tone deaf RAM", cur.ram_mb, L"%.0f MB", L"as in Task Manager"},
        {L"GPU 3D", g_gpu.g3d, L"%.1f %%", L"tone deaf's share of the 3D engine"}, {L"GPU encoder", g_gpu.enc, L"%.1f %%", L"video encode engine"},
        {L"Recording FPS", cur.fps, L"%.0f", L"frames encoded per second"}, {L"Dropped frames", (float)a.video.stats.dropped.load(), L"%.0f", L"since the recorder started"},
        {L"Encoding latency", cur.enc_ms, L"%.1f ms", L"frame in -> packet out"}, {L"Bitrate", cur.kbps / 1000, L"%.1f Mbps", L"video + audio"},
        {L"Replay buffer", cur.buffer_mb, L"%.1f MB", L"compressed, in RAM"}, {L"Disk writes", cur.disk_mbps, L"%.1f MB/s", L"0 unless recording to a file"}};
    // the numbers: two rows of five columns split by hairlines, no boxes
    int cols = 5; float tw = w / cols, th = 92;
    for (int i = 0; i < 10; i++) {
        Rect r{x + (i % cols) * tw, y + (i / cols) * (th + 18), tw, th};
        if (i % cols == 0) u.Line(x, r.y, x + w, r.y, u.th.line);
        if (i % cols) u.Line(r.x, r.y + 12, r.x, r.B() - 4, u.th.line);
        float px = r.x + (i % cols ? 18 : 0);
        wchar_t no[8]; swprintf(no, 8, L"%02d", i + 1);
        std::wstring name = tiles[i].name; for (auto& chh : name) chh = (wchar_t)towupper(chh);
        u.Text({px, r.y + 12, r.w - 24, 16}, std::wstring(no) + L"  " + name, kLabel, u.th.sub);
        wchar_t b[32];
        if (tiles[i].val < 0) wcscpy(b, L"n/a"); else swprintf(b, 32, tiles[i].fmt, tiles[i].val);
        u.Text({px - 1, r.y + 32, r.w - 24, 40}, b, tw >= 190 ? kBig : kHeading, u.th.text);
        u.Text({px, r.y + 72, r.w - 24, 18}, tiles[i].help, kSmall, u.th.sub);
    }
    y += 2 * (th + 18) + 18;

    struct Chart { const wchar_t* name; std::vector<float> v; Color col; float max; const wchar_t* unit; };
    std::vector<Chart> charts = {
        {L"CPU (% of machine)", series(&PerfSample::cpu), u.th.accent, 0, L"%"}, {L"RAM (MB)", series(&PerfSample::ram_mb), u.th.accent2, 0, L"MB"},
        {L"Recording FPS", series(&PerfSample::fps), u.th.ok, 0, L""}, {L"Dropped frames per second", series(&PerfSample::dropped), u.th.danger, 0, L""},
        {L"Encoding latency (ms)", series(&PerfSample::enc_ms), u.th.warn, 0, L"ms"}, {L"Bitrate (kbps)", series(&PerfSample::kbps), u.th.accent2, 0, L"kbps"}};
    if (!g_g3d.empty()) charts.push_back({L"GPU 3D / encoder (%)", g_g3d, u.th.accent, 0, L"%"});
    float cw = (w - 28) / 2, ch = 160;
    for (size_t i = 0; i < charts.size(); i++) {   // charts: a caption over a hairline, the line itself, no card
        auto& ct = charts[i];
        Rect r{x + (i % 2) * (cw + 28), y + (i / 2) * (ch + 22), cw, ch};
        float mx = ct.v.empty() ? 1 : std::max(0.01f, *std::max_element(ct.v.begin(), ct.v.end()) * 1.15f);
        wchar_t top[48]; swprintf(top, 48, L"MAX %.2f %ls", mx / 1.15f, ct.unit);
        std::wstring name = ct.name; for (auto& chh : name) chh = (wchar_t)towupper(chh);
        u.Text({r.x, r.y, r.w - 150, 18}, name, kLabel, u.th.sub);
        u.Text({r.R() - 150, r.y, 150, 18}, top, kLabel, u.th.faint, kRight);
        u.Line(r.x, r.y + 24, r.R(), r.y + 24, u.th.line);
        Rect plot{r.x, r.y + 34, r.w, r.h - 40};
        for (int g = 1; g <= 3; g++) u.Line(plot.x, plot.y + plot.h * g / 3, plot.R(), plot.y + plot.h * g / 3, Alpha(u.th.line, 0.45f));
        Spark(u, plot, ct.v, ct.col, mx);
        if (ct.name[0] == L'G' && !g_enc.empty()) Spark(u, plot, g_enc, u.th.warn, mx);
    }
    y += ((charts.size() + 1) / 2) * (ch + 22) + 10;

    // idle vs instant replay vs recording
    y = Section(u, x, y, w, L"By mode", L"Averages over the history above, grouped by what tone deaf was doing.");
    Rect t{x, y, w, 160};
    const wchar_t* modes[] = {L"Idle (not recording)", L"Instant replay", L"Recording to a file"};
    float colx[] = {t.x, t.x + w * 0.38f, t.x + w * 0.54f, t.x + w * 0.70f, t.x + w * 0.86f};
    const wchar_t* hdr[] = {L"MODE", L"CPU", L"RAM", L"FPS", L"SECONDS"};
    for (int k = 0; k < 5; k++) u.Text({colx[k], t.y + 8, 200, 18}, hdr[k], kLabel, u.th.faint);
    for (int m = 0; m < 3; m++) {
        double cpu = 0, ram = 0, fps = 0; int cnt = 0;
        for (size_t i = a.perf.size() - n; i < a.perf.size(); i++) if (a.perf[i].mode == m) { cpu += a.perf[i].cpu; ram += a.perf[i].ram_mb; fps += a.perf[i].fps; cnt++; }
        float ry = t.y + 36 + m * 40;
        u.Line(t.x, ry - 4, t.R(), ry - 4, Alpha(u.th.line, 0.8f));
        u.Text({colx[0], ry, 260, 30}, modes[m], kBody, u.th.text);
        wchar_t b[64];
        if (cnt) {
            swprintf(b, 64, L"%.2f %%", cpu / cnt); u.Text({colx[1], ry, 160, 30}, b, kBody, u.th.text);
            swprintf(b, 64, L"%.0f MB", ram / cnt); u.Text({colx[2], ry, 160, 30}, b, kBody, u.th.text);
            swprintf(b, 64, L"%.0f", fps / cnt); u.Text({colx[3], ry, 160, 30}, b, kBody, u.th.text);
        } else u.Text({colx[1], ry, 300, 30}, L"no samples yet", kBody, u.th.faint);
        u.Text({colx[4], ry, 160, 30}, std::to_wstring(cnt), kBody, u.th.sub);
    }
    y += 180;
    EndScroll(u, Ui::Id(L"perf-scroll"), y + 40);
}
void PerfRelease() { g_gpu.Close(); g_g3d.clear(); g_enc.clear(); }
}  // namespace page
