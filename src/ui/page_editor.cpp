// Editor page: preview + transport, timeline (segments, waveform, text, bookmarks), and tool tabs.
// Non-destructive: edits live in a small project file; the original clips are never touched. Export writes a new file.
#include "pages.h"
#include "../editor.h"
#include "../library.h"
#include <algorithm>
#include <cmath>

namespace page {
namespace {
Project g_p;
std::wstring g_key;                       // the first clip: project files are keyed by it
Player g_player;
double g_left_at = 0;   // where the playhead was when the page was left
std::vector<Project> g_undo, g_redo;
ComPtr<ID2D1Bitmap1> g_ba, g_bb;
int g_tab = 0, g_sel = 0, g_text = -1;
float g_zoom = 0;                         // px per second (0 = fit)
double g_scroll = 0;                      // timeline start (seconds)
enum Drag { kNone, kPlayhead, kTrimL, kTrimR, kTextMove, kTextL, kTextR, kPreviewText } g_drag = kNone;
double g_drag_t0 = 0, g_drag_v0 = 0, g_drag_v1 = 0;
std::map<std::wstring, SourceInfo> g_info;
std::wstring g_status;
// export panel
int g_xres = 0, g_xfps = 0, g_xq = 1, g_xcodec = 0, g_xrange = 0;
bool g_xmix = true;
std::shared_ptr<ExportJob> g_job;
bool g_saving = false, g_save_ask = false, g_save_fresh = false, g_replace = false;   // g_replace: Save edited (the original goes to the Recycle Bin)
int g_compress = 0;              // g_job is a Compress: 1 first try, 2 the retry when the encoder overshot
ExportSettings g_cx;
const double kCompressBytes = 20e6;   // "under 20 MB"

const SourceInfo& Info(const std::wstring& src);

// Compress: the edited clip under 20 MB next to the original (never changed), added to the library.
void StartCompress() {
    const Segment& s0 = g_p.segs[0];
    const SourceInfo& si = Info(s0.src);
    D2D1_RECT_F sr; g_p.SourceRect(std::max(1, si.width), std::max(1, si.height), &sr);
    double src_kbps = 0;
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (si.duration > 0 && GetFileAttributesExW(s0.src.c_str(), GetFileExInfoStandard, &fa))
        src_kbps = (((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow) * 8.0 / si.duration / 1000;
    g_cx = CompressSettings(g_p.Duration(), (int)(sr.right - sr.left) & ~1, (int)(sr.bottom - sr.top) & ~1, si.fps, src_kbps, kCompressBytes);
    std::wstring base = s0.src.substr(0, s0.src.find_last_of(L'.'));
    g_cx.path = base + L" 20MB.mp4";
    for (int n = 2; GetFileAttributesW(g_cx.path.c_str()) != INVALID_FILE_ATTRIBUTES; n++) g_cx.path = base + L" 20MB " + std::to_wstring(n) + L".mp4";
    g_compress = 1; g_saving = false;
    g_job = StartExport(g_p, g_cx);
}   // g_job is a Save edits (adds the result to the library when done)
std::map<std::wstring, std::vector<ComPtr<ID2D1Bitmap1>>> g_film;   // timeline filmstrip bitmaps per source
bool g_picking = false, g_pick_add = false, g_dirty = false;   // g_dirty: a slider changed the project; saved when the drag ends

const SourceInfo& Info(const std::wstring& src) {
    auto it = g_info.find(src);
    if (it == g_info.end()) { SourceInfo si; ProbeSource(src, &si); it = g_info.emplace(src, si).first; }
    return it->second;
}

void Changed() {   // after every edit: preview + autosave
    g_player.SetProject(g_p);
    if (!g_key.empty()) SaveProject(g_p, g_key);
}
void Edit() {      // before every edit: undo point
    g_undo.push_back(g_p);
    if (g_undo.size() > 100) g_undo.erase(g_undo.begin());
    g_redo.clear();
}

void StartPlayer(double t) {
    g_player.on_frame = [] { if (AppReady()) TheApp().RunOnMain([] { MainWindowRefresh(); }); };
    g_player.SetProject(g_p);
    g_player.Seek(t);
}

void Load(const std::wstring& clip) {
    Library::Get().SetOpened(clip);
    g_key = clip; g_undo.clear(); g_redo.clear(); g_sel = 0; g_text = -1; g_zoom = 0; g_scroll = 0;
    g_ba.Reset(); g_bb.Reset();
    g_player.Close(); g_info.clear(); g_film.clear();   // nothing kept from a clip that had this name before
    if (!LoadProject(clip, &g_p)) {
        g_p = Project{};
        const SourceInfo& si = Info(clip);
        g_p.segs.push_back({clip, 0, si.duration, 1});
        ClipInfo ci;
        if (Library::Get().Get(clip, &ci)) g_p.marks = ci.marks;
    }
    StartPlayer(0);
}

std::wstring FrameTime(double t) { wchar_t b[32]; int m = (int)(t / 60); swprintf(b, 32, L"%d:%05.2f", m, t - m * 60); return b; }

void UploadFrames(Ui& u) {
    std::vector<uint8_t> a, b; int aw, ah, bw, bh;
    if (!g_player.Take(&a, &aw, &ah, &b, &bw, &bh)) return;
    auto up = [&](ComPtr<ID2D1Bitmap1>& bmp, std::vector<uint8_t>& px, int w, int h) {
        if (px.empty() || w <= 0) { bmp.Reset(); return; }
        if (bmp) { D2D1_SIZE_U s = bmp->GetPixelSize(); if ((int)s.width != w || (int)s.height != h) bmp.Reset(); }
        if (!bmp) bmp = u.BitmapFromPixels(px.data(), w, h, w * 4);
        else bmp->CopyFromMemory(nullptr, px.data(), w * 4);
    };
    up(g_ba, a, aw, ah);
    up(g_bb, b, bw, bh);
}

void Picker(Ctx& c, Rect area) {
    Ui& u = c.u;
    float x = area.x + 32, y = area.y + 28, w = area.w - 64;
    Header(u, {x, y, w - 200, 64}, g_pick_add ? L"Add a clip" : L"Editor", g_pick_add ? L"Pick a clip to add at the end (merge)." : L"Pick a clip to edit. Your original files are never changed.");
    if (u.Button(Ui::Id(L"ed-openfile"), {x + w - 180, y + 10, 180, 38}, L"Open a file...", icon::Open)) {
        auto f = PickFiles(nullptr, false, L"Videos", L"*.mp4;*.mov;*.m4v");
        if (!f.empty()) { Library::Get().Import(f); if (g_pick_add && !g_p.segs.empty()) { Edit(); g_p.segs.push_back({f[0], 0, Info(f[0]).duration, 1}); Changed(); } else Load(f[0]); g_picking = false; }
    }
    if (g_pick_add && u.Button(Ui::Id(L"ed-pickcancel"), {x + w - 370, y + 10, 180, 38}, L"Cancel")) g_picking = false;
    y += 80;
    auto clips = Library::Get().Recent(60, false);
    if (clips.empty()) { u.Text({x, y, w, 60}, L"No clips in the library yet.", kBody, u.th.sub); return; }
    BeginScroll(u, Ui::Id(L"ed-pick"), {area.x, y, area.w, area.B() - y});
    int cols = std::max(2, (int)((w + 16) / 256)); float tw = (w - 16 * (cols - 1)) / cols, th = tw * 9 / 16;
    for (size_t i = 0; i < clips.size(); i++) {
        auto& cl = clips[i];
        Rect t{x + (i % cols) * (tw + 16), y + (i / cols) * (th + 56), tw, th};
        bool hv = u.Hover({t.x, t.y, t.w, t.h + 48});
        if (hv) u.hand = true;
        u.Fill(t, u.th.card2, 10);
        if (ID2D1Bitmap* b = Thumb(u, cl.path)) u.Image(t, b, 1, true, 10); else u.Icon(t, icon::Video, u.th.faint, kIconBig);
        if (hv) u.Stroke(t, u.th.accent, 10, 2);
        if (cl.duration > 0) Pill(u, {t.R() - 58, t.B() - 28, 50, 20}, FormatDuration(cl.duration), Hex(0xFFFFFF));
        u.Text({t.x, t.B() + 6, t.w, 20}, cl.Name(), kSmallBold, u.th.text);
        u.Text({t.x, t.B() + 26, t.w, 18}, DateText(cl.mtime), kSmall, u.th.sub);
        if (hv && u.pressed) {
            if (g_pick_add && !g_p.segs.empty()) { Library::Get().SetOpened(cl.path); Edit(); g_p.segs.push_back({cl.path, 0, Info(cl.path).duration, 1}); Changed(); }
            else Load(cl.path);
            g_picking = false;
        }
    }
    EndScroll(u, Ui::Id(L"ed-pick"), y + ((clips.size() + cols - 1) / cols) * (th + 56) + 20);
}
}  // namespace

void EditorOpen(const std::wstring& clip) { Load(clip); g_picking = false; }
// Leaving the editor (or closing the window): its video decoder is 100 MB or more. Coming back picks up where it was, paused.
void EditorRelease() { if (g_player.Running()) g_left_at = g_player.Time(); g_player.Close(); g_ba.Reset(); g_bb.Reset(); g_film.clear(); }
void EditorSetTab(int tab) { g_tab = tab; }
bool ExportRunning() { return g_job && !g_job->done; }

void Editor(Ctx& c) {
    Ui& u = c.u;
    if (g_p.segs.empty() || g_picking) { Picker(c, c.r); return; }
    UploadFrames(u);
    if (g_saving && g_job && g_job->done) {   // Save edits finished
        g_saving = false;
        std::wstring name = g_job->path.substr(g_job->path.find_last_of(L'\\') + 1);
        if (g_job->failed) u.Toast(L"Couldn't save the edits: " + g_job->error, true);
        else if (g_replace) {   // Save edited: the original goes to the Recycle Bin (restorable) and the editor opens the edit
            std::wstring orig = g_key, out = g_job->path;
            g_player.Close();      // let go of the original file
            if (FileTime(orig) == Info(orig).mtime) Library::Get().Recycle({orig});   // still the clip that was edited, not a new one with its name
            Library::Get().Import({out});
            EditorOpen(out);
            u.Toast(L"Saved as " + name + L". The original is in the Recycle Bin.");
        } else { Library::Get().Import({g_job->path}); u.Toast(L"Saved a copy: " + name); }
    }
    if (g_compress && g_job && g_job->done) {   // Compress finished
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        uint64_t sz = !g_job->failed && GetFileAttributesExW(g_job->path.c_str(), GetFileExInfoStandard, &fa) ? ((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow : 0;
        if (g_job->failed) { g_compress = 0; u.Toast(L"Couldn't compress: " + g_job->error, true); }
        else if (sz > kCompressBytes && g_compress == 1) {   // the encoder overshot: once more, a little smaller
            g_cx.kbps = std::max(150, (int)(g_cx.kbps * kCompressBytes * 0.9 / sz));
            g_compress = 2;
            g_job = StartExport(g_p, g_cx);
        } else {
            g_compress = 0;
            Library::Get().Import({g_job->path});
            wchar_t mb[48]; swprintf(mb, 48, sz > kCompressBytes ? L"Still %.1f MB: " : L"Compressed to %.1f MB: ", sz / 1e6);
            u.Toast(mb + g_job->path.substr(g_job->path.find_last_of(L'\\') + 1));
        }
    }
    if (!(g_job && !g_job->done))   // (an export in progress keeps its project until it finishes)
        for (auto& s : g_p.segs)
            if (FileTime(s.src) != Info(s.src).mtime) {   // deleted, or a new clip took its name: don't keep showing a clip that isn't there
                g_player.Close(); g_p = Project{}; g_key.clear(); g_undo.clear(); g_redo.clear(); g_ba.Reset(); g_bb.Reset();
                u.Toast(L"The clip in the editor was deleted or replaced, so the editor closed it.");
                Picker(c, c.r);
                return;
            }
    if (u.released && g_dirty) { Changed(); g_dirty = false; }
    if (!g_player.Running()) StartPlayer(g_left_at);
    double dur = g_p.Duration(), t = g_player.Time();
    if (g_player.Playing()) u.RequestFrame(33);
    if (g_sel >= (int)g_p.segs.size()) g_sel = (int)g_p.segs.size() - 1;
    float fps = Info(g_p.segs[0].src).fps > 0 ? Info(g_p.segs[0].src).fps : 60;

    // ---- keyboard ----
    if (u.focus == 0 && !u.ModalOpen()) {
        if (u.KeyPressed(VK_SPACE)) g_player.Playing() ? g_player.Pause() : g_player.Play();
        if (u.KeyPressed(VK_LEFT)) { g_player.Pause(); g_player.Seek(t - (u.shift ? 1.0 : 1.0 / fps)); }
        if (u.KeyPressed(VK_RIGHT)) { g_player.Pause(); g_player.Seek(t + (u.shift ? 1.0 : 1.0 / fps)); }
        if (u.KeyPressed(VK_HOME)) g_player.Seek(0);
        if (u.KeyPressed(VK_END)) g_player.Seek(dur);
        if (u.ctrl && u.KeyPressed('Z') && !g_undo.empty()) { g_redo.push_back(g_p); g_p = g_undo.back(); g_undo.pop_back(); Changed(); }
        if (u.ctrl && u.KeyPressed('Y') && !g_redo.empty()) { g_undo.push_back(g_p); g_p = g_redo.back(); g_redo.pop_back(); Changed(); }
    }

    float x = c.r.x + 24, y = c.r.y + 18, w = c.r.w - 48;
    // ---- top bar ----
    std::wstring title = g_p.segs.size() == 1 ? g_p.segs[0].src.substr(g_p.segs[0].src.find_last_of(L'\\') + 1) : std::to_wstring(g_p.segs.size()) + L" clips";
    float bx = x + w;
    {   // Save edits: the edited clip as a new video next to the original (which is never changed), added to the library
        bool busy = g_job && !g_job->done;
        Rect sb{bx - 150, y, 150, 36};
        bool hv = u.Hover(sb) && !busy;
        if (hv) u.hand = true;
        Color ac = u.th.accent, ink = 0.2126f * ac.r + 0.7152f * ac.g + 0.0722f * ac.b > 0.6f ? Hex(0x0A0B0D) : Hex(0xFFFFFF);   // the one accent colour
        u.Fill(sb, busy ? Alpha(ac, 0.5f) : hv ? Mix(ac, Hex(0xFFFFFF), 0.12f) : ac, 10);
        u.Icon({sb.x + 12, sb.y, 22, sb.h}, icon::Save, ink, kIconSmall);
        u.Text({sb.x + 40, sb.y, sb.w - 46, sb.h}, busy && g_saving ? L"Saving " + std::to_wstring((int)(g_job->progress * 100)) + L"%" : L"Save edits", kBodyBold, ink);
        if (hv && u.pressed) { g_save_ask = g_save_fresh = true; u.top_layer = 1; }   // copy or replace? (asked below, over the editor)
        if (busy) u.RequestFrame(200);
        bx = sb.x;
    }
    {   // Compress: under 20 MB for Discord
        bool busy = g_job && !g_job->done;
        bx -= 152;
        std::wstring lbl = busy && g_compress ? L"Compressing " + std::to_wstring((int)(g_job->progress * 100)) + L"%" : L"Under 20 MB";
        if (u.Button(Ui::Id(L"ed-compress"), {bx, y, 144, 36}, lbl, icon::Storage, false, !busy)) StartCompress();
    }
    bx -= 118; if (u.Button(Ui::Id(L"ed-export"), {bx, y, 110, 36}, L"Export", icon::Export)) g_tab = 4;
    bx -= 44; if (u.IconButton(Ui::Id(L"ed-redo"), {bx, y, 36, 36}, icon::Redo, L"Redo (Ctrl+Y)", false, !g_redo.empty())) { g_undo.push_back(g_p); g_p = g_redo.back(); g_redo.pop_back(); Changed(); }
    bx -= 40; if (u.IconButton(Ui::Id(L"ed-undo"), {bx, y, 36, 36}, icon::Undo, L"Undo (Ctrl+Z)", false, !g_undo.empty())) { g_redo.push_back(g_p); g_p = g_undo.back(); g_undo.pop_back(); Changed(); }
    bx -= 140; if (u.Button(Ui::Id(L"ed-add"), {bx, y, 132, 36}, L"Add clip", icon::Merge)) { g_picking = true; g_pick_add = true; }
    bx -= 140; if (u.Button(Ui::Id(L"ed-open"), {bx, y, 132, 36}, L"Other clip", icon::Open)) { g_player.Pause(); g_picking = true; g_pick_add = false; }
    u.Text({x, y, std::max(40.f, bx - x - 12), 36}, title, kHeading, u.th.text);   // the name gets what the buttons leave
    y += 50;

    // ---- layout ----
    float panel_w = 340, tl_h = 196;
    Rect prev{x, y, w - panel_w - 20, c.r.B() - y - tl_h - 70};
    Rect panel{prev.R() + 20, y, panel_w, prev.h + 56};
    Rect transport{x, prev.B() + 8, prev.w, 44};
    Rect tl{x, c.r.B() - tl_h - 12, w, tl_h};

    // ---- preview ----
    u.Fill(prev, Hex(0x000000), 10);
    const SourceInfo& s0 = Info(g_p.segs[0].src);
    D2D1_RECT_F src; g_p.SourceRect(std::max(1, s0.width), std::max(1, s0.height), &src);
    float aspect = (src.right - src.left) / std::max(1.f, src.bottom - src.top);
    float ow = prev.w, oh = prev.w / aspect;
    if (oh > prev.h) { oh = prev.h; ow = oh * aspect; }
    Rect out{prev.x + (prev.w - ow) / 2, prev.y + (prev.h - oh) / 2, ow, oh};
    u.PushClip(prev);
    {
        int second = -1; float mix = 0;
        int act = g_p.Active(std::min(t, dur - 0.001), &second, &mix);
        const SourceInfo& ia = Info(g_p.segs[std::max(0, act)].src);
        const SourceInfo& ib = second >= 0 ? Info(g_p.segs[second].src) : ia;
        D2D1_MATRIX_3X2_F m; u.Dc()->GetTransform(&m);
        Compose(u.Dc(), u.Dw(), g_p, t, {out.x, out.y, out.R(), out.B()}, g_ba.Get(), ia.width, ia.height, second >= 0 ? g_bb.Get() : nullptr, ib.width, ib.height);
        u.Dc()->SetTransform(m);
    }
    // drag a text overlay around on the preview
    if (g_tab == 1 && g_text >= 0 && g_text < (int)g_p.texts.size()) {
        auto& tx = g_p.texts[g_text];
        float cx = out.x + tx.x * out.w, cy = out.y + tx.y * out.h, hh = tx.size * out.h;
        Rect hit{cx - out.w * 0.3f, cy - hh, out.w * 0.6f, hh * 2};
        if (t >= tx.start && t <= tx.end) u.Stroke(hit, Alpha(u.th.accent, 0.8f), 6, 1.5f);
        if (u.Hover(hit) && u.pressed) { Edit(); g_drag = kPreviewText; }
        if (g_drag == kPreviewText && u.down) {
            tx.x = std::clamp((u.mx - out.x) / out.w, 0.05f, 0.95f); tx.y = std::clamp((u.my - out.y) / out.h, 0.05f, 0.95f);
            g_player.SetProject(g_p);
        }
    }
    u.PopClip();

    // ---- transport ----
    {
        float tx = transport.x;
        if (u.IconButton(Ui::Id(L"ed-start"), {tx, transport.y + 4, 36, 36}, icon::Prev, L"Start (Home)")) g_player.Seek(0);
        tx += 40;
        if (u.IconButton(Ui::Id(L"ed-fb"), {tx, transport.y + 4, 36, 36}, icon::FrameBack, L"Previous frame (Left)")) { g_player.Pause(); g_player.Seek(t - 1.0 / fps); }
        tx += 40;
        if (u.IconButton(Ui::Id(L"ed-play"), {tx, transport.y, 44, 44}, g_player.Playing() ? icon::Pause : icon::Play, L"Play / pause (Space)", true))
            g_player.Playing() ? g_player.Pause() : g_player.Play();
        tx += 48;
        if (u.IconButton(Ui::Id(L"ed-ff"), {tx, transport.y + 4, 36, 36}, icon::FrameFwd, L"Next frame (Right)")) { g_player.Pause(); g_player.Seek(t + 1.0 / fps); }
        tx += 40;
        if (u.IconButton(Ui::Id(L"ed-end"), {tx, transport.y + 4, 36, 36}, icon::Next, L"End")) g_player.Seek(dur);
        tx += 50;
        u.Text({tx, transport.y, 190, 44}, FrameTime(t) + L" / " + FrameTime(dur), kMono, u.th.text);
        bool compact = transport.w < 760;   // narrow window: icon buttons with tooltips
        float bw = compact ? 40 : 120;
        auto action = [&](const wchar_t* id, float xx, const wchar_t* label, wchar_t glyph, const wchar_t* tip, bool enabled) {
            return compact ? u.IconButton(Ui::Id(id), {xx, transport.y + 4, 36, 36}, glyph, tip, false, enabled)
                           : u.Button(Ui::Id(id), {xx, transport.y + 4, 112, 36}, label, glyph, false, enabled);
        };
        float rx = transport.R();
        rx -= bw; if (action(L"ed-split", rx, L"Split (S)", icon::Cut, L"Split at the playhead (S)", true) || (u.focus == 0 && u.KeyPressed('S'))) {
            int a = g_p.Active(t);
            if (a >= 0) {
                Segment sg = g_p.segs[a];
                double st = sg.in + (t - g_p.SegStart(a)) * sg.speed;
                if (st - sg.in > 0.1 && sg.out - st > 0.1) {
                    Edit();
                    g_p.segs[a].out = st;
                    Segment b = sg; b.in = st;
                    g_p.segs.insert(g_p.segs.begin() + a + 1, b);
                    g_sel = a + 1; Changed();
                } else u.Toast(L"Move the playhead further from the cut to split here", true);
            }
        }
        rx -= bw; if (action(L"ed-del", rx, L"Delete", icon::Delete, L"Delete the selected part (Del)", g_p.segs.size() > 1) ||
                       (u.focus == 0 && u.KeyPressed(VK_DELETE) && g_text < 0 && g_p.segs.size() > 1)) {
            Edit(); g_p.segs.erase(g_p.segs.begin() + g_sel); g_sel = std::max(0, g_sel - 1); Changed();
        }
        rx -= bw; if (action(L"ed-mark", rx, L"Bookmark", icon::Bookmark, L"Add a bookmark here", true)) { Edit(); g_p.marks.push_back(t); Changed(); }
    }

    // ---- timeline: a filmstrip of the clip; the part you keep sits in a white frame with a handle at each end ----
    Card(u, tl);
    const Segment& s1 = g_p.segs[0];
    double srcdur = Info(s1.src).duration > 0 ? Info(s1.src).duration : s1.out;   // some files don't state their length
    bool whole = g_p.segs.size() == 1 && srcdur > 0;   // one clip: show all of it, the trimmed-off ends dimmed
    double full = whole ? srcdur : dur;                  // what the timeline spans
    auto P2V = [&](double p) { return whole ? s1.in + p * s1.speed : p; };   // project time -> timeline time
    auto V2P = [&](double v) { return whole ? (v - s1.in) / s1.speed : v; };
    float lx = tl.x + 18, lw = tl.w - 36;
    double view_dur = g_zoom > 0 ? lw / g_zoom : full;
    float pps = (float)(lw / std::max(0.1, view_dur));
    g_scroll = std::clamp(g_scroll, 0.0, std::max(0.0, full - view_dur));
    auto X = [&](double tt) { return lx + (float)((tt - g_scroll) * pps); };
    auto T = [&](float px) { return g_scroll + (px - lx) / pps; };
    if (u.Hover(tl) && u.wheel != 0) {
        if (u.ctrl) { double at = T(u.mx); g_zoom = std::clamp((g_zoom > 0 ? g_zoom : pps) * (u.wheel > 0 ? 1.25f : 0.8f), (float)(lw / std::max(0.5, full)), 2000.f); pps = g_zoom; g_scroll = at - (u.mx - lx) / pps; }
        else g_scroll -= u.wheel * view_dur * 0.1;
    }
    u.PushClip(tl.Inset(2));
    // ruler: times over the big ticks, small ticks between
    float ry = tl.y + 10;
    double step = view_dur > 120 ? 30 : view_dur > 60 ? 10 : view_dur > 20 ? 5 : view_dur > 8 ? 2 : 1;
    for (double s = std::floor(g_scroll / step) * step; s <= g_scroll + view_dur + step; s += step) {
        float px = X(s);
        u.Text({px - 30, ry, 60, 16}, FormatDuration(s), kSmall, u.th.sub, kCenter);
        u.Line(px, ry + 22, px, ry + 32, u.th.faint, 1.5f);
        for (int k = 1; k < 4; k++) { float mx = X(s + step * k / 4); u.Line(mx, ry + 27, mx, ry + 32, Alpha(u.th.faint, 0.6f)); }
    }
    if (u.Hover({tl.x, ry, tl.w, 34}) && u.pressed) { g_drag = kPlayhead; g_player.Pause(); }
    float vy = ry + 42, vh = 62;
    auto strip = [&](Rect r, const std::wstring& src, double a, double b) {   // src's frames from a to b seconds, tiled over r
        double fd = std::max(0.01, Info(src).duration > 0 ? Info(src).duration : b);
        auto it = g_film.find(src);
        if (it == g_film.end())
            if (auto f = Filmstrip(src, fd)) {
                auto& v = g_film[src];
                for (auto& px : f->frames) v.push_back(px.empty() ? nullptr : u.BitmapFromPixels(px.data(), f->w, f->h, f->w * 4));
                it = g_film.find(src);
            }
        u.Fill(r, u.th.card2, 8);
        if (it == g_film.end() || it->second.empty()) return;
        int n = (int)it->second.size();
        float tw = vh * 16 / 9.f;
        u.PushClip(r);
        for (float xx = r.x; xx < r.R(); xx += tw) {
            double tt = a + (b - a) * ((xx + tw / 2 - r.x) / std::max(1.f, r.w));
            int k = std::clamp((int)(tt / fd * n), 0, n - 1);
            if (it->second[k]) u.Image({xx, r.y, tw, r.h}, it->second[k].Get(), 1, true);
        }
        u.PopClip();
    };
    auto frame = [&](Rect r, float k, bool l_on, bool r_on) {   // white frame, thick handle bars with a grip line
        u.Stroke({r.x - 2, r.y - 3, r.w + 4, r.h + 6}, Alpha(Hex(0xFFFFFF), k), 9, 4);
        for (int side = 0; side < 2; side++) {
            Rect h{side ? r.R() - 10 : r.x - 2, r.y - 3, 12, r.h + 6};
            u.Fill(h, Alpha(Hex(0xFFFFFF), (side ? r_on : l_on) ? 1.f : k), 5);
            u.Line(h.x + 6, h.y + h.h / 2 - 7, h.x + 6, h.y + h.h / 2 + 7, Hex(0x18181B), 2);
        }
    };
    auto handles = [&](Rect r, Rect* le, Rect* re) { *le = {r.x - 12, r.y - 4, 22, r.h + 8}; *re = {r.R() - 10, r.y - 4, 22, r.h + 8}; };
    if (whole) {
        Rect all{X(0), vy, (float)(srcdur * pps), vh}, keep{X(s1.in), vy, (float)((s1.out - s1.in) * pps), vh};
        strip(all, s1.src, 0, srcdur);
        u.Fill({all.x, vy, keep.x - all.x, vh}, Hex(0, 0.62f));   // trimmed off: dimmed, drag a handle back over it to keep it
        u.Fill({keep.R(), vy, all.R() - keep.R(), vh}, Hex(0, 0.62f));
        Rect le, re; handles(keep, &le, &re);
        bool lh = u.Hover(le) || g_drag == kTrimL, rh = u.Hover(re) || g_drag == kTrimR;
        if (lh || rh) u.hand = true;
        frame(keep, 1.f, lh, rh);
        if (u.pressed && g_drag == kNone) {
            g_sel = 0;
            if (u.Hover(le)) { Edit(); g_drag = kTrimL; }
            else if (u.Hover(re)) { Edit(); g_drag = kTrimR; }
            else if (u.Hover(all)) { g_drag = kPlayhead; g_player.Pause(); }
        }
    } else {
        for (size_t i = 0; i < g_p.segs.size(); i++) {
            auto& sg = g_p.segs[i];
            Rect r{X(g_p.SegStart(i)) + 3, vy, (float)(g_p.SegDur(i) * pps) - 6, vh};
            strip(r, sg.src, sg.in, sg.out);
            bool sel = (int)i == g_sel, hv = u.Hover(r);
            Rect le, re; handles(r, &le, &re);
            bool lh = sel && (u.Hover(le) || g_drag == kTrimL), rh = sel && (u.Hover(re) || g_drag == kTrimR);
            if (lh || rh) u.hand = true;
            frame(r, sel ? 1.f : hv ? 0.5f : 0.22f, lh, rh);
            if (sg.speed != 1) { wchar_t b2[24]; swprintf(b2, 24, L"%.2gx", sg.speed); Pill(u, {r.x + 14, r.y + 6, 44, 20}, b2, Hex(0xFFFFFF)); }
            if ((hv || u.Hover(le) || u.Hover(re)) && u.pressed && g_drag == kNone) {
                bool was = sel;
                g_sel = (int)i; g_text = -1;
                if (was && u.Hover(le)) { Edit(); g_drag = kTrimL; g_drag_v0 = sg.in; g_drag_t0 = T(u.mx); }
                else if (was && u.Hover(re)) { Edit(); g_drag = kTrimR; g_drag_v0 = sg.out; g_drag_t0 = T(u.mx); }
                else { g_drag = kPlayhead; g_player.Pause(); }
            }
        }
    }
    // text track
    float ty = vy + vh + 10, th = 28;
    for (size_t i = 0; i < g_p.texts.size(); i++) {
        auto& tx = g_p.texts[i];
        float x0 = X(P2V(tx.start)), x1 = X(P2V(tx.end));
        Rect r{x0, ty, x1 - x0, th};
        bool sel = (int)i == g_text;
        u.Fill(r, Alpha(u.th.warn, sel ? 0.4f : 0.22f), 6);
        if (sel) u.Stroke(r, u.th.warn, 6, 1.5f);
        u.Icon({r.x + 2, r.y, 20, r.h}, icon::Text, u.th.text, kIconSmall);
        u.Text({r.x + 22, r.y, r.w - 26, r.h}, tx.text, kSmall, u.th.text);
        if (u.Hover(r) && u.pressed && g_drag == kNone) {
            g_text = (int)i; g_tab = 1; Edit();
            g_drag = u.mx < r.x + 8 ? kTextL : u.mx > r.R() - 8 ? kTextR : kTextMove;
            g_drag_t0 = T(u.mx); g_drag_v0 = tx.start; g_drag_v1 = tx.end;
        }
    }
    // bookmarks
    for (double m : g_p.marks) { float px = X(P2V(m)); u.Line(px, vy - 4, px, ty + th, Alpha(u.th.ok, 0.9f), 1.5f); u.Icon({px - 8, ry + 18, 16, 16}, icon::Bookmark, u.th.ok, kIconSmall); }
    // playhead: lime, with a knob on the ruler
    float phx = X(P2V(t));
    const Color lime = Hex(0xB4E847);
    u.Line(phx, ry + 20, phx, vy + vh + 4, lime, 2);
    u.Circle(phx, ry + 20, 6, lime);
    u.PopClip();
    // drags
    if (g_drag != kNone && !u.down) {
        if (g_drag == kTrimL || g_drag == kTrimR || g_drag == kTextL || g_drag == kTextR || g_drag == kTextMove || g_drag == kPreviewText) Changed();
        g_drag = kNone;
    }
    if (g_drag == kPlayhead && u.down) g_player.Seek(std::clamp(V2P(T(u.mx)), 0.0, dur));
    if ((g_drag == kTrimL || g_drag == kTrimR) && u.down && g_sel >= 0 && g_sel < (int)g_p.segs.size()) {
        auto& sg = g_p.segs[g_sel];
        double sd = Info(sg.src).duration > 0 ? Info(sg.src).duration : (whole ? srcdur : 0);
        if (whole) {   // the timeline is the clip itself: the handle goes where the mouse is
            if (g_drag == kTrimL) sg.in = std::clamp(T(u.mx), 0.0, sg.out - 0.1);
            else sg.out = std::clamp(T(u.mx), sg.in + 0.1, sd);
        } else {
            double delta = (T(u.mx) - g_drag_t0) * sg.speed;
            if (g_drag == kTrimL) sg.in = std::clamp(g_drag_v0 + delta, 0.0, sg.out - 0.1);
            else sg.out = std::clamp(g_drag_v0 + delta, sg.in + 0.1, sd > 0 ? sd : sg.out + 1);
        }
        g_player.SetProject(g_p);
        wchar_t b[32]; double len = g_p.SegDur(g_sel);
        swprintf(b, 32, L"%d:%04.1f", (int)(len / 60), std::fmod(len, 60.0));
        Rect tip{u.mx - 36, vy - 30, 72, 24};
        u.Fill(tip, u.th.card2, 8); u.Text(tip, b, kSmallBold, u.th.text, kCenter);
    }
    if ((g_drag == kTextMove || g_drag == kTextL || g_drag == kTextR) && u.down && g_text >= 0 && g_text < (int)g_p.texts.size()) {
        auto& tx = g_p.texts[g_text];
        double d = V2P(T(u.mx)) - V2P(g_drag_t0);
        if (g_drag == kTextMove) { double len = g_drag_v1 - g_drag_v0; tx.start = std::clamp(g_drag_v0 + d, 0.0, std::max(0.0, dur - len)); tx.end = tx.start + len; }
        else if (g_drag == kTextL) tx.start = std::clamp(g_drag_v0 + d, 0.0, tx.end - 0.2);
        else tx.end = std::clamp(g_drag_v1 + d, tx.start + 0.2, dur);
        g_player.SetProject(g_p);
    }
    u.Text({tl.R() - 380, tl.B() - 22, 370, 18}, L"Drag the white handles to trim  ·  Ctrl + wheel to zoom", kSmall, u.th.faint, kRight);

    // ---- tool panel ----
    Card(u, panel);
    u.Segmented(Ui::Id(L"ed-tabs"), {panel.x + 10, panel.y + 10, panel.w - 20, 36}, {L"Clip", L"Text", L"Audio", L"Look", L"Export"}, &g_tab);
    BeginScroll(u, Ui::Id(L"ed-panel"), {panel.x, panel.y + 52, panel.w, panel.h - 56});
    float px = panel.x + 16, pw = panel.w - 32, py = panel.y + 62;
    auto label = [&](const std::wstring& s) { u.Text({px, py, pw, 20}, s, kSmallBold, u.th.sub); py += 24; };
    auto slider = [&](const wchar_t* id, float* v, float lo, float hi, const wchar_t* fmt, float mul = 1) {
        if (u.pressed && u.Hover({px, py, pw - 64, 28})) Edit();
        if (u.Slider(Ui::Id(id), {px, py, pw - 64, 28}, v, lo, hi)) { g_player.SetProject(g_p); g_dirty = true; }
        wchar_t b[32]; swprintf(b, 32, fmt, *v * mul);
        u.Text({px + pw - 60, py, 60, 28}, b, kSmallBold, u.th.text, kRight);
        py += 36;
    };

    if (g_tab == 0) {  // ---- clip ----
        auto& sg = g_p.segs[g_sel];
        label(L"SELECTED PART  (" + std::to_wstring(g_sel + 1) + L" of " + std::to_wstring(g_p.segs.size()) + L")");
        u.Text({px, py, pw, 20}, sg.src.substr(sg.src.find_last_of(L'\\') + 1), kSmall, u.th.text); py += 22;
        u.Text({px, py, pw, 20}, L"From " + FrameTime(sg.in) + L" to " + FrameTime(sg.out) + L" of the source", kSmall, u.th.sub); py += 30;
        if (u.Button(Ui::Id(L"ed-setin"), {px, py, pw / 2 - 4, 34}, L"Start here")) {
            double st = sg.in + (t - g_p.SegStart(g_sel)) * sg.speed;
            if (st < sg.out - 0.1 && st >= 0) { Edit(); sg.in = st; Changed(); }
        }
        if (u.Button(Ui::Id(L"ed-setout"), {px + pw / 2 + 4, py, pw / 2 - 4, 34}, L"End here")) {
            double st = sg.in + (t - g_p.SegStart(g_sel)) * sg.speed;
            if (st > sg.in + 0.1) { Edit(); sg.out = st; Changed(); }
        }
        py += 44;
        label(L"SPEED");
        static const float speeds[] = {0.25f, 0.5f, 0.75f, 1, 1.5f, 2, 4};
        int si = 3; for (int i = 0; i < 7; i++) if (std::fabs(sg.speed - speeds[i]) < 0.01f) si = i;
        if (u.Dropdown(Ui::Id(L"ed-speed"), {px, py, pw, 36}, {L"0.25x (slow motion)", L"0.5x (slow motion)", L"0.75x", L"1x (normal)", L"1.5x", L"2x", L"4x"}, &si)) { Edit(); sg.speed = speeds[si]; Changed(); }
        py += 44;
        u.Text({px, py, pw, 34}, L"Sound changes pitch with speed, like a tape.", kSmall, u.th.faint, kLeft, false, true); py += 38;
        label(L"ORDER");
        if (u.Button(Ui::Id(L"ed-left"), {px, py, pw / 2 - 4, 34}, L"Move earlier", icon::Back, false, g_sel > 0)) { Edit(); std::swap(g_p.segs[g_sel], g_p.segs[g_sel - 1]); g_sel--; Changed(); }
        if (u.Button(Ui::Id(L"ed-right"), {px + pw / 2 + 4, py, pw / 2 - 4, 34}, L"Move later", icon::Forward, false, g_sel + 1 < (int)g_p.segs.size())) { Edit(); std::swap(g_p.segs[g_sel], g_p.segs[g_sel + 1]); g_sel++; Changed(); }
        py += 46;
        label(L"FRAME  (crop and shape)");
        static const wchar_t* asp[] = {L"Original", L"16:9", L"9:16 (vertical)", L"1:1 (square)", L"4:3", L"21:9"};
        int ai = g_p.aspect;
        if (u.Dropdown(Ui::Id(L"ed-aspect"), {px, py, pw, 36}, {asp[0], asp[1], asp[2], asp[3], asp[4], asp[5]}, &ai)) { Edit(); g_p.aspect = ai; Changed(); }
        py += 46;
        u.Text({px, py, pw, 18}, L"Crop left / right / top / bottom", kSmall, u.th.sub); py += 22;
        slider(L"ed-cl", &g_p.crop_l, 0, 0.45f, L"%.0f%%", 100);
        slider(L"ed-cr", &g_p.crop_r, 0, 0.45f, L"%.0f%%", 100);
        slider(L"ed-ct", &g_p.crop_t, 0, 0.45f, L"%.0f%%", 100);
        slider(L"ed-cb", &g_p.crop_b, 0, 0.45f, L"%.0f%%", 100);
        if (u.Button(Ui::Id(L"ed-cropreset"), {px, py, pw, 34}, L"Reset frame")) { Edit(); g_p.crop_l = g_p.crop_r = g_p.crop_t = g_p.crop_b = 0; g_p.aspect = 0; Changed(); }
        py += 44;
    } else if (g_tab == 1) {  // ---- text ----
        if (u.Button(Ui::Id(L"ed-addtext"), {px, py, pw, 36}, L"Add text at the playhead", icon::Add, true)) {
            Edit(); TextItem tx; tx.start = t; tx.end = std::min(dur, t + 3); g_p.texts.push_back(tx); g_text = (int)g_p.texts.size() - 1; Changed();
        }
        py += 48;
        if (g_text >= 0 && g_text < (int)g_p.texts.size()) {
            auto& tx = g_p.texts[g_text];
            label(L"TEXT");
            std::wstring s = tx.text;
            if (u.TextInput(Ui::Id(L"ed-txt"), {px, py, pw, 38}, &s, L"Type your text")) { tx.text = s; Changed(); }
            py += 48;
            label(L"SIZE");
            slider(L"ed-tsize", &tx.size, 0.02f, 0.2f, L"%.0f", 100);
            label(L"COLOR");
            static const uint32_t cols[] = {0xFFFFFF, 0xFFD43B, 0xFF6B6B, 0x63E6BE, 0x74C0FC, 0xB197FC, 0x000000};
            for (int i = 0; i < 7; i++) {
                Rect sw{px + i * 40, py, 32, 32};
                bool hv = u.Hover(sw); if (hv) u.hand = true;
                u.Circle(sw.x + 16, sw.y + 16, 13, ui::Hex(cols[i]));
                if (tx.color == cols[i]) u.Circle(sw.x + 16, sw.y + 16, 16, u.th.accent, false, 2);
                if (hv && u.pressed) { Edit(); tx.color = cols[i]; Changed(); }
            }
            py += 44;
            bool box = tx.box;
            if (u.Checkbox(Ui::Id(L"ed-tbox"), {px, py, pw, 30}, &box, L"Dark box behind the text")) { Edit(); tx.box = box; Changed(); }
            py += 40;
            label(L"POSITION  (or drag it on the video)");
            float bw = (pw - 16) / 3;
            const wchar_t* pos[] = {L"Top", L"Middle", L"Bottom"}; float ys[] = {0.12f, 0.5f, 0.86f};
            for (int i = 0; i < 3; i++) if (u.Button(Ui::Id(pos[i], 81), {px + i * (bw + 8), py, bw, 34}, pos[i])) { Edit(); tx.y = ys[i]; tx.x = 0.5f; Changed(); }
            py += 44;
            label(L"TIMING  (" + FrameTime(tx.start) + L" - " + FrameTime(tx.end) + L")");
            if (u.Button(Ui::Id(L"ed-tin"), {px, py, pw / 2 - 4, 34}, L"Start at playhead")) { Edit(); tx.start = std::min(t, tx.end - 0.2); Changed(); }
            if (u.Button(Ui::Id(L"ed-tout"), {px + pw / 2 + 4, py, pw / 2 - 4, 34}, L"End at playhead")) { Edit(); tx.end = std::max(t, tx.start + 0.2); Changed(); }
            py += 44;
            if (u.Button(Ui::Id(L"ed-tdel"), {px, py, pw, 34}, L"Remove this text", icon::Delete)) { Edit(); g_p.texts.erase(g_p.texts.begin() + g_text); g_text = -1; Changed(); }
            py += 44;
        } else { u.Text({px, py, pw, 60}, L"Add a text, or click one on the timeline to change it.", kSmall, u.th.sub, kLeft, false, true); py += 60; }
    } else if (g_tab == 2) {  // ---- audio ----
        int tracks = 0; for (auto& sg : g_p.segs) tracks = std::max(tracks, Info(sg.src).audio_tracks);
        const wchar_t* names[] = {L"Track 1 (system audio)", L"Track 2 (microphone)", L"Track 3", L"Track 4"};
        for (int k = 0; k < std::min(4, tracks); k++) {
            label(names[k]);
            bool on = !g_p.mute[k];
            if (u.Toggle(Ui::Id(names[k], 90), {px, py, 50, 28}, &on)) { Edit(); g_p.mute[k] = !on; Changed(); }
            float v = g_p.vol[k];
            if (u.pressed && u.Hover({px + 60, py, pw - 120, 28})) Edit();
            if (u.Slider(Ui::Id(names[k], 91), {px + 60, py, pw - 124, 28}, &v, 0, 2)) { g_p.vol[k] = v; g_player.SetProject(g_p); g_dirty = true; }
            u.Text({px + pw - 56, py, 56, 28}, std::to_wstring((int)std::lround(g_p.vol[k] * 100)) + L"%", kSmallBold, u.th.text, kRight);
            py += 40;
        }
        if (tracks == 0) { u.Text({px, py, pw, 20}, L"These clips have no sound.", kSmall, u.th.sub); py += 28; }
        label(L"FADE IN / FADE OUT  (sound and picture)");
        slider(L"ed-fin", &g_p.fade_in, 0, 5, L"%.1f s");
        slider(L"ed-fout", &g_p.fade_out, 0, 5, L"%.1f s");
        label(L"BACKGROUND MUSIC");
        if (g_p.music.empty()) {
            if (u.Button(Ui::Id(L"ed-music"), {px, py, pw, 36}, L"Choose a song...", icon::Music)) {
                auto f = PickFiles(nullptr, false, L"Audio", L"*.mp3;*.m4a;*.aac;*.wav;*.wma;*.flac");
                if (!f.empty()) { Edit(); g_p.music = f[0]; Changed(); }
            }
            py += 46;
        } else {
            u.Text({px, py, pw, 20}, g_p.music.substr(g_p.music.find_last_of(L'\\') + 1), kSmall, u.th.text); py += 26;
            u.Text({px, py, pw, 18}, L"Volume", kSmall, u.th.sub); py += 20;
            slider(L"ed-mvol", &g_p.music_vol, 0, 1.5f, L"%.0f%%", 100);
            u.Text({px, py, pw, 18}, L"Start the song at", kSmall, u.th.sub); py += 20;
            float off = (float)g_p.music_offset;
            if (u.pressed && u.Hover({px, py, pw - 64, 28})) Edit();
            if (u.Slider(Ui::Id(L"ed-moff"), {px, py, pw - 64, 28}, &off, 0, 300, 0.5f)) { g_p.music_offset = off; g_player.SetProject(g_p); g_dirty = true; }
            u.Text({px + pw - 60, py, 60, 28}, FormatDuration(g_p.music_offset), kSmallBold, u.th.text, kRight);
            py += 36;
            if (u.Button(Ui::Id(L"ed-mrem"), {px, py, pw, 34}, L"Remove music", icon::Delete)) { Edit(); g_p.music.clear(); Changed(); }
            py += 44;
        }
    } else if (g_tab == 3) {  // ---- look ----
        label(L"COLOR");
        u.Text({px, py, pw, 18}, L"Brightness", kSmall, u.th.sub); py += 20; slider(L"ed-br", &g_p.brightness, -1, 1, L"%+.0f", 100);
        u.Text({px, py, pw, 18}, L"Contrast", kSmall, u.th.sub); py += 20; slider(L"ed-co", &g_p.contrast, -1, 1, L"%+.0f", 100);
        u.Text({px, py, pw, 18}, L"Saturation", kSmall, u.th.sub); py += 20; slider(L"ed-sa", &g_p.saturation, -1, 1, L"%+.0f", 100);
        label(L"FILTER");
        int fi = g_p.filter;
        if (u.Dropdown(Ui::Id(L"ed-filter"), {px, py, pw, 36}, {L"None", L"Black & white", L"Sepia", L"Vivid", L"Cinematic"}, &fi)) { Edit(); g_p.filter = fi; Changed(); }
        py += 46;
        if (u.Button(Ui::Id(L"ed-lookreset"), {px, py, pw, 34}, L"Reset color")) { Edit(); g_p.brightness = g_p.contrast = g_p.saturation = 0; g_p.filter = 0; Changed(); }
        py += 46;
        label(L"TRANSITIONS BETWEEN PARTS");
        int tr = g_p.transition;
        if (u.Segmented(Ui::Id(L"ed-trans"), {px, py, pw, 36}, {L"Cut", L"Fade", L"Crossfade"}, &tr)) { Edit(); g_p.transition = tr; Changed(); }
        py += 46;
        if (g_p.transition) slider(L"ed-tdur", &g_p.trans_dur, 0.2f, 2, L"%.1f s");
    } else {  // ---- export ----
        const SourceInfo& si = Info(g_p.segs[0].src);
        D2D1_RECT_F sr; g_p.SourceRect(std::max(1, si.width), std::max(1, si.height), &sr);
        int cw = (int)(sr.right - sr.left) & ~1, ch = (int)(sr.bottom - sr.top) & ~1;
        label(L"SIZE");
        std::vector<std::wstring> res = {L"Same as the frame (" + std::to_wstring(cw) + L" x " + std::to_wstring(ch) + L")", L"720p", L"1080p", L"1440p", L"4K"};
        u.Dropdown(Ui::Id(L"ed-xres"), {px, py, pw, 36}, res, &g_xres); py += 46;
        label(L"FRAME RATE");
        u.Segmented(Ui::Id(L"ed-xfps"), {px, py, pw, 36}, {L"Source", L"30", L"60"}, &g_xfps); py += 46;
        label(L"QUALITY");
        u.Segmented(Ui::Id(L"ed-xq"), {px, py, pw, 36}, {L"Small", L"Good", L"Best"}, &g_xq); py += 46;
        label(L"FORMAT");
        u.Segmented(Ui::Id(L"ed-xc"), {px, py, pw, 36}, {L"H.264", L"HEVC"}, &g_xcodec); py += 46;
        u.Checkbox(Ui::Id(L"ed-xmix"), {px, py, pw, 30}, &g_xmix, L"Mix all sound into one track");
        py += 30;
        u.Text({px, py, pw, 34}, L"Discord, phones and websites play only the first track, so mixing is best for sharing.", kSmall, u.th.faint, kLeft, false, true);
        py += 40;
        label(L"WHAT TO EXPORT");
        u.Segmented(Ui::Id(L"ed-xr"), {px, py, pw, 36}, {L"Everything", L"Selected part"}, &g_xrange); py += 46;
        bool busy = g_job && !g_job->done;
        if (u.Button(Ui::Id(L"ed-xgo"), {px, py, pw, 40}, busy ? L"Exporting..." : L"Export video", icon::Export, true, !busy)) {
            std::wstring base = g_key.substr(0, g_key.find_last_of(L'.'));
            std::wstring out = PickSaveFile(nullptr, base + L" (edit).mp4", L"MP4 video", L"*.mp4");
            if (!out.empty()) {
                ExportSettings xs;
                int hs[] = {0, 720, 1080, 1440, 2160};
                if (g_xres > 0) { xs.height = hs[g_xres]; xs.width = (int)(xs.height * (float)cw / ch) & ~1; if (g_p.aspect == 2) { xs.width = hs[g_xres] & ~1; xs.height = (int)(xs.width * (float)ch / cw) & ~1; } }
                xs.fps = g_xfps == 1 ? 30 : g_xfps == 2 ? 60 : 0;
                int ow2 = xs.width ? xs.width : cw, oh2 = xs.height ? xs.height : ch, of = xs.fps ? xs.fps : std::max(24, (int)std::lround(si.fps));
                double bpp = g_xq == 0 ? 0.07 : g_xq == 1 ? 0.13 : 0.22;
                xs.kbps = std::clamp((int)(ow2 * (double)oh2 * of * bpp / 1000 * (g_xcodec ? 0.6 : 1.0)), 1500, 150000);
                xs.codec = g_xcodec ? L"hevc" : L"h264";
                xs.mix_audio = g_xmix;
                if (g_xrange == 1) { xs.from = g_p.SegStart(g_sel); xs.to = xs.from + g_p.SegDur(g_sel); }
                xs.path = out;
                g_job = StartExport(g_p, xs);
            }
        }
        py += 52;
        if (g_job) {
            u.Text({px, py, pw, 20}, g_job->name, kSmallBold, u.th.text); py += 24;
            if (!g_job->done) {
                u.RequestFrame(200);
                u.Progress({px, py + 6, pw - 90, 8}, g_job->progress);
                u.Text({px + pw - 84, py, 40, 20}, std::to_wstring((int)(g_job->progress * 100)) + L"%", kSmall, u.th.sub, kRight);
                if (u.IconButton(Ui::Id(L"ed-xcancel"), {px + pw - 36, py - 6, 32, 32}, icon::Close, L"Cancel")) g_job->cancel = true;
                py += 32;
            } else if (g_job->failed) { u.Text({px, py, pw, 20}, g_job->error, kSmall, u.th.danger); py += 28; }
            else {
                u.Text({px, py, pw, 20}, L"Done.", kSmall, u.th.ok); py += 26;
                if (u.Button(Ui::Id(L"ed-xshow"), {px, py, pw / 2 - 4, 34}, L"Show file", icon::Folder)) ShowInFolder(g_job->path);
                if (u.Button(Ui::Id(L"ed-xcopy"), {px + pw / 2 + 4, py, pw / 2 - 4, 34}, L"Copy file", icon::Copy)) { CopyFilesToClipboard(u.Hwnd(), {g_job->path}); u.Toast(L"Copied: paste it into Discord or a folder"); }
                py += 44;
            }
        }
    }
    EndScroll(u, Ui::Id(L"ed-panel"), py + 20);

    if (g_save_ask) {   // Save edits: keep the original next to the edit, or replace it
        u.layer = 1;
        u.Fill(c.r, Hex(0, 0.5f));
        Rect r{c.r.x + (c.r.w - 500) / 2, c.r.y + (c.r.h - 210) / 2, 500, 210};
        Card(u, r);
        u.Text({r.x + 24, r.y + 20, r.w - 48, 30}, L"Save your edits", kHeading, u.th.text);
        u.Text({r.x + 24, r.y + 60, r.w - 48, 64}, L"Save edited replaces the original clip (it goes to the Recycle Bin, so you can still get it back). Save as copy keeps both.", kBody, u.th.sub, kLeft, false, true);
        int pick = 0;
        bool cancel = u.KeyPressed(VK_ESCAPE) || (u.pressed && !r.Has(u.mx, u.my) && !g_save_fresh);   // not the click that opened it
        g_save_fresh = false;
        if (u.Button(Ui::Id(L"sv-cancel"), {r.x + 24, r.B() - 60, 100, 38}, L"Cancel")) cancel = true;
        if (u.Button(Ui::Id(L"sv-copy"), {r.R() - 24 - 170 - 10 - 150, r.B() - 60, 150, 38}, L"Save as copy", icon::Copy)) pick = 1;
        if (u.Button(Ui::Id(L"sv-edit"), {r.R() - 24 - 170, r.B() - 60, 170, 38}, L"Save edited", icon::Save, true)) pick = 2;
        if (pick || cancel) { g_save_ask = false; u.top_layer = 0; }
        if (pick) {
            std::wstring base = g_p.segs[0].src.substr(0, g_p.segs[0].src.find_last_of(L'.'));
            ExportSettings xs;
            xs.path = base + L" edit.mp4";
            for (int n = 2; GetFileAttributesW(xs.path.c_str()) != INVALID_FILE_ATTRIBUTES; n++) xs.path = base + L" edit " + std::to_wstring(n) + L".mp4";
            g_job = StartExport(g_p, xs);   // source size and frame rate, automatic quality, one mixed sound track
            g_saving = true; g_compress = 0; g_replace = pick == 2;
        }
        u.layer = 0;
    }
}
}  // namespace page
