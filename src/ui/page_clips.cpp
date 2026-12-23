// Clips: the local library. Grid or list, search, filters, sort, favorites, tags, folders, multi-select, drag out
// (to Discord/chats/folders), copy to clipboard, export, rename, delete (Recycle Bin).
#include "pages.h"
#include "../library.h"
#include "../editor.h"
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <set>

namespace page {
namespace {
std::wstring g_q;
int g_filter = 0, g_game = 0, g_sort = 0;
std::wstring g_folder;   // the folder shown, by name (a new folder moves the others in the list); "" = all
std::set<std::wstring> g_selset;
int g_last_click = -1;
std::vector<ClipInfo> g_view;
int g_view_ver = -1;
std::wstring g_view_key;
float g_press_x = 0, g_press_y = 0;
std::wstring g_press_path;
// dialogs
enum Dlg { kNoDlg, kRename, kNewFolder } g_dlg = kNoDlg;
// Inline rename: the clip's name turns into a text box (pencil, right-click > Rename, F2). Enter or clicking away saves,
// Esc cancels. (No popup.)
std::wstring g_ren_path, g_ren_text;
void StartRename(Ui& u, const ClipInfo& c) { g_ren_path = c.path; g_ren_text = c.Name(); u.FocusEnd(Ui::Id(L"ren-in")); }
std::wstring g_dlg_text, g_dlg_path;
std::vector<std::wstring> g_dlg_paths;
bool g_dlg_safe = false;

std::wstring Low(std::wstring s) { for (auto& c : s) c = towlower(c); return s; }

void Rebuild(const std::vector<std::wstring>& games) {
    auto all = Library::Get().All();
    std::wstring lq = Low(g_q), root = Library::Get().clips_root;
    g_view.clear();
    for (auto& c : all) {
        if (g_filter == 1 && c.shot) continue;
        if (g_filter == 2 && !c.shot) continue;
        if (g_filter == 3 && !c.fav) continue;
        if (g_filter == 4 && c.dup_of.empty()) continue;
        if (g_game > 0 && (g_game - 1 >= (int)games.size() || c.game != games[g_game - 1])) continue;
        if (!g_folder.empty() && c.Folder(root) != g_folder) continue;
        if (!lq.empty() && Low(c.Name()).find(lq) == std::wstring::npos && Low(c.game).find(lq) == std::wstring::npos && Low(c.tags).find(lq) == std::wstring::npos) continue;
        g_view.push_back(c);
    }
    auto by = [](int s) {
        return [s](const ClipInfo& a, const ClipInfo& b) {
            switch (s) {
            case 1: return a.mtime < b.mtime;
            case 2: return _wcsicmp(a.Name().c_str(), b.Name().c_str()) < 0;
            case 3: return a.size > b.size;
            case 4: return a.duration > b.duration;
            case 5: return _wcsicmp(a.game.c_str(), b.game.c_str()) < 0 || (a.game == b.game && a.mtime > b.mtime);
            default: return a.mtime > b.mtime;
            }
        };
    };
    std::stable_sort(g_view.begin(), g_view.end(), by(g_sort));
}

std::vector<std::wstring> Selected() { return {g_selset.begin(), g_selset.end()}; }

void ExportCopy(Ui& u, const std::vector<std::wstring>& files) {
    std::wstring dir = PickFolder(nullptr, L"Copy the clip(s) to...", L"");
    if (dir.empty()) return;
    std::thread([files, dir] {
        int n = 0;
        for (auto& f : files) { std::wstring dst = dir + L"\\" + f.substr(f.find_last_of(L'\\') + 1); if (CopyFileExW(f.c_str(), dst.c_str(), nullptr, nullptr, nullptr, COPY_FILE_FAIL_IF_EXISTS)) n++; }
        if (AppReady()) TheApp().RunOnMain([n] { TheApp().Notify(L"Export finished", std::to_wstring(n) + L" file(s) copied."); });
    }).detach();
    u.Toast(L"Copying " + std::to_wstring(files.size()) + L" file(s)...");
}

void ConfirmDelete(Ui& u, const std::vector<std::wstring>& files) {
    if (files.empty()) return;
    std::wstring what = files.size() == 1 ? L"\"" + files[0].substr(files[0].find_last_of(L'\\') + 1) + L"\"" : std::to_wstring(files.size()) + L" files";
    u.ShowModal({L"Delete " + what + L"?", L"They go to the Recycle Bin, so you can still restore them from there.", L"Delete", L"Cancel", true,
                 [files] { int n = Library::Get().Recycle(files); g_selset.clear(); if (AppReady()) TheApp().Notify(L"Deleted", std::to_wstring(n) + L" file(s) moved to the Recycle Bin."); }});
}

// "New folder" dialog; the clips (if any) go into it.
void NewFolder(Ui& u, const std::vector<std::wstring>& files) {
    g_dlg = kNewFolder; g_dlg_paths = files; g_dlg_text.clear(); g_dlg_safe = false;
    u.top_layer = 1; u.FocusEnd(Ui::Id(L"dlg-text"));
}

void MoveInto(Ui& u, const std::vector<std::wstring>& files, const std::wstring& folder) {
    int n = Library::Get().MoveTo(files, folder), all = (int)files.size();
    g_selset.clear();
    std::wstring to = folder.empty() ? L"out of its folder" : L"to " + folder;
    if (n == all) u.Toast((n == 1 ? L"Moved " : L"Moved " + std::to_wstring(n) + L" files ") + to);
    else u.Toast(L"Moved " + std::to_wstring(n) + L" of " + std::to_wstring(all) + L" " + to + L". The rest are open somewhere, or already there.", n == 0);
}

// Pick a folder for these clips, at the mouse. ponytail: the menu doesn't scroll, so past ~25 folders the last ones are off screen
void MoveMenu(Ui& u, const std::vector<std::wstring>& files) {
    auto& L = Library::Get();
    auto folders = L.Folders();
    std::vector<MenuItem> items;
    for (size_t i = 0; i < folders.size(); i++) items.push_back({100 + (int)i, folders[i], L.FolderSafe(folders[i]) ? icon::Shield : icon::Folder});
    if (!items.empty()) items.push_back({0, L"", 0, L"", true});
    items.push_back({1, L"New folder...", icon::Add});
    if (std::any_of(files.begin(), files.end(), [&](auto& f) { ClipInfo c; return L.Get(f, &c) && !c.Folder(L.clips_root).empty(); })) items.push_back({2, L"Out of its folder", icon::Back});
    POINT pt; GetCursorPos(&pt);
    int pick = PopupMenu(items, pt);
    if (pick == 1) NewFolder(u, files);
    else if (pick) MoveInto(u, files, pick == 2 ? L"" : folders[pick - 100]);
}

}  // namespace

// Right-click menu for a clip (Clips page and Home's recent clips): black, rounded (src/menu.cpp).
void ClipMenu(Ui& u, const ClipInfo& c) {
    std::vector<std::wstring> sel = g_selset.count(c.path) ? Selected() : std::vector<std::wstring>{c.path};
    bool multi = sel.size() > 1;
    std::vector<MenuItem> items;
    if (!multi) items.push_back({11, L"Rename", icon::Rename});
    items.push_back({13, multi ? L"Delete " + std::to_wstring(sel.size()) + L" files" : L"Delete", icon::Delete, L"Del", false, true});
    if (!multi) items.push_back({c.shot ? 2 : 1, c.shot ? L"Open" : L"Edit", icon::Edit});
    items.push_back({5, L"Move to folder...", icon::MoveTo});
    items.push_back({3, L"Show in folder", icon::Folder});
    items.push_back({4, multi ? L"Copy files" : L"Copy", icon::Copy, L"Ctrl+C"});
    POINT pt; GetCursorPos(&pt);
    switch (PopupMenu(items, pt)) {
    case 1: EditorOpen(c.path); Go(kEditor); break;
    case 2: OpenWithShell(c.path); break;
    case 3: ShowInFolder(c.path); break;
    case 4: if (CopyFilesToClipboard(u.Hwnd(), sel)) u.Toast(L"Copied. Paste it into Discord, a chat or a folder."); break;
    case 5: MoveMenu(u, sel); break;
    case 11: StartRename(u, c); break;
    case 13: ConfirmDelete(u, sel); break;
    }
}

// A clip's name with a pencil after it; while renaming, a text box in its place.
void ClipName(Ui& u, Rect r, const ClipInfo& cl, Font f, bool hover) {
    uint64_t id = Ui::Id(L"ren-in");
    if (!g_ren_path.empty() && _wcsicmp(g_ren_path.c_str(), cl.path.c_str()) == 0) {
        if (u.KeyPressed(VK_ESCAPE)) { g_ren_path.clear(); u.focus = 0; return; }
        if (u.TextInput(id, {r.x - 6, r.y - 5, r.w + 12, r.h + 10}, &g_ren_text, L"Name", true)) {   // Enter or clicked away
            if (g_ren_text != cl.Name()) {
                std::wstring np = Library::Get().Rename(cl.path, g_ren_text);
                if (np.empty()) { u.Toast(L"That name can't be used (it's empty, taken, or has \\ / : * ? \" < > |)", true); u.FocusEnd(id); return; }
                if (g_selset.erase(cl.path)) g_selset.insert(np);
            }
            g_ren_path.clear();
        }
        return;
    }
    std::wstring name = cl.Name();
    float tw = std::min(u.TextWidth(name, f), std::max(0.f, r.w - 28));
    u.Text({r.x, r.y, tw + 2, r.h}, name, f, u.th.text);
    Rect pen{r.x + tw + 6, r.y + (r.h - 22) / 2, 22, 22};
    bool ph = u.Hover(pen);
    if (ph) { u.hand = true; u.Tooltip(L"Rename"); u.Fill(pen, u.th.hover, 6); }
    u.Icon(pen, icon::Edit, ph ? u.th.text : hover ? u.th.sub : u.th.faint, kIconSmall);   // a pencil
    if (ph && u.pressed) StartRename(u, cl);
}

void ClipDialogs(Ui& u, Rect area) {
    if (g_dlg == kNoDlg) return;
    u.layer = 1;
    u.Fill(area, Hex(0, 0.5f));
    float w = 460, h = g_dlg == kNewFolder ? 240.f : 200.f;
    Rect r{area.x + (area.w - w) / 2, area.y + (area.h - h) / 2, w, h};
    Card(u, r);
    u.Text({r.x + 24, r.y + 18, r.w - 48, 30}, g_dlg == kRename ? L"Rename" : L"New folder", kHeading, u.th.text);
    bool ok = false, cancel = u.KeyPressed(VK_ESCAPE);
    if (u.focus == 0) u.focus = Ui::Id(L"dlg-text");
    u.TextInput(Ui::Id(L"dlg-text"), {r.x + 24, r.y + 64, r.w - 48, 40}, &g_dlg_text, g_dlg == kNewFolder ? L"Folder name" : L"New name");
    if (g_dlg == kNewFolder) u.Checkbox(Ui::Id(L"dlg-safe"), {r.x + 24, r.y + 120, r.w - 48, 30}, &g_dlg_safe, L"Auto-delete safe: never auto-delete clips in here");
    if (u.KeyPressed(VK_RETURN)) ok = true;
    if (u.Button(Ui::Id(L"dlg-ok"), {r.R() - 24 - 120, r.B() - 58, 120, 36}, L"Save", 0, true)) ok = true;
    if (u.Button(Ui::Id(L"dlg-cancel"), {r.R() - 24 - 230, r.B() - 58, 100, 36}, L"Cancel")) cancel = true;
    if (ok) {
        if (g_dlg == kRename) {
            std::wstring np = Library::Get().Rename(g_dlg_path, g_dlg_text);
            if (np.empty()) u.Toast(L"That name can't be used (it's empty, taken, or has \\ / : * ? \" < > |)", true);
            else { if (g_selset.erase(g_dlg_path)) g_selset.insert(np); g_dlg = kNoDlg; }
        } else if (g_dlg == kNewFolder) {
            if (!Library::Get().CreateFolder(g_dlg_text)) u.Toast(L"That folder name can't be used", true);
            else if (g_dlg_safe && !Library::Get().SetFolderSafe(g_dlg_text, true)) u.Toast(L"The folder is there, but it couldn't be made auto-delete safe", true);
            else {
                g_dlg = kNoDlg;
                if (!g_dlg_paths.empty()) MoveInto(u, g_dlg_paths, g_dlg_text);
                else u.Toast(L"Folder made. Right-click a clip and pick Move to folder to fill it.");
            }
        }
    }
    if (cancel) g_dlg = kNoDlg;
    if (g_dlg == kNoDlg) { u.top_layer = 0; u.focus = 0; }
    u.layer = 0;
}

void ClipsRelease() { g_view.clear(); g_view_ver = -1; PreviewClose(); }

void Clips(Ctx& c) {
    Ui& u = c.u; App& a = c.a;
    float x = c.r.x + 28, y = c.r.y + 24, w = c.r.w - 56;
    // games and folders for the filters
    auto all = Library::Get().All();
    std::vector<std::wstring> games;
    for (auto& cl : all) if (!cl.game.empty() && std::find(games.begin(), games.end(), cl.game) == games.end()) games.push_back(cl.game);
    std::sort(games.begin(), games.end());
    auto folders = Library::Get().Folders();
    if (std::find(folders.begin(), folders.end(), g_folder) == folders.end()) g_folder.clear();   // deleted or renamed in Explorer
    std::wstring key = g_q + L"|" + std::to_wstring(g_filter) + L"|" + std::to_wstring(g_game) + L"|" + g_folder + L"|" + std::to_wstring(g_sort);
    if (g_view_ver != Library::Get().version || key != g_view_key) { Rebuild(games); g_view_ver = Library::Get().version; g_view_key = key; }

    Header(u, {x, y, 300, 40}, L"Clips", L"");
    u.Text({x + 100, y + 6, 400, 30}, std::to_wstring(g_view.size()) + (g_view.size() == 1 ? L" item · " : L" items · ") + FormatBytes(Library::Get().TotalBytes()), kBody, u.th.sub);
    if (u.Button(Ui::Id(L"c-import"), {x + w - 130, y, 130, 36}, L"Import...", icon::Add)) {
        auto f = PickFiles(nullptr, true, L"Videos and pictures", L"*.mp4;*.mov;*.m4v;*.png;*.jpg;*.jpeg");
        int n = Library::Get().Import(f);
        u.Toast(n ? std::to_wstring(n) + L" file(s) added (they stay where they are)" : L"Nothing new to add", n == 0);
    }
    if (u.IconButton(Ui::Id(L"c-folder"), {x + w - 176, y, 36, 36}, icon::Folder, L"Open the clips folder")) ShellExecuteW(nullptr, L"open", a.s.out_dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (u.IconButton(Ui::Id(L"c-refresh"), {x + w - 216, y, 36, 36}, icon::Refresh, L"Look for new files")) Library::Get().Rescan();
    int layout = c.d.library_layout;
    if (u.IconButton(Ui::Id(L"c-grid"), {x + w - 300, y, 36, 36}, icon::Grid, L"Grid", layout == 0)) { c.d.library_layout = 0; Commit(c); }
    if (u.IconButton(Ui::Id(L"c-list"), {x + w - 260, y, 36, 36}, icon::List, L"List", layout == 1)) { c.d.library_layout = 1; Commit(c); }
    y += 52;
    // filter bar
    // filter bar: one row when wide, two when narrow
    std::vector<std::wstring> fnames = {L"All folders"};
    int fsel = 0;
    for (auto& f : folders) { if (f == g_folder) fsel = (int)fnames.size(); fnames.push_back(f + (Library::Get().FolderSafe(f) ? L" (safe)" : L"")); }
    fnames.push_back(L"New folder...");
    bool wide = w >= 1200;
    u.TextInput(Ui::Id(L"c-search"), {x, y, 250, 38}, &g_q, L"Search names, games, tags");
    u.Segmented(Ui::Id(L"c-filter"), {x + 262, y, std::min(470.f, w - 262), 38}, {L"All", L"Clips", L"Shots", L"Favorites", L"Duplicates"}, &g_filter);
    float fx = wide ? x + 744 : x, fy = wide ? y : y + 48;
    if (u.Dropdown(Ui::Id(L"c-fold"), {fx, fy, 150, 38}, fnames, &fsel)) {
        if (fsel > (int)folders.size()) NewFolder(u, {});
        else g_folder = fsel > 0 ? folders[fsel - 1] : L"";
        u.RequestFrame(0);
    }
    if (!g_folder.empty()) {
        std::wstring name = g_folder;
        bool safe = Library::Get().FolderSafe(name);
        auto set = [&u, name](bool on) { if (!Library::Get().SetFolderSafe(name, on)) u.Toast(L"Couldn't change that folder", true); else u.Toast(on ? name + L" is auto-delete safe" : name + L" is no longer auto-delete safe"); };
        if (u.IconButton(Ui::Id(L"c-safe"), {fx + 330, fy, 38, 38}, icon::Shield, safe ? L"Auto-delete safe: clips in this folder are never auto-deleted" : L"Make this folder auto-delete safe", safe)) {
            if (safe && a.s.cleanup) u.ShowModal({L"Stop protecting " + name + L"?", L"Its clips can then be deleted by your auto-delete rules, permanently.", L"Stop", L"Cancel", true, [set] { set(false); }});
            else set(!safe);
        }
    }
    u.Dropdown(Ui::Id(L"c-sort"), {fx + 160, fy, 160, 38}, {L"Newest first", L"Oldest first", L"Name", L"Biggest", L"Longest", L"Game"}, &g_sort);
    y += wide ? 52 : 100;
    // filter by game: one chip per game (with its icon), wrapping onto more rows when needed
    if (!games.empty()) {
        float cx = x;
        for (int i = 0; i <= (int)games.size(); i++) {
            std::wstring name = i == 0 ? L"All games" : games[i - 1];
            ID2D1Bitmap* ic = nullptr;
            if (i > 0) for (auto& g : a.s.profiles) if (g.name == name && !g.path.empty()) ic = ExeIcon(u, g.path);
            float cw = u.TextWidth(name, kSmallBold) + (ic ? 50 : 28);
            if (cx + cw > x + w && cx > x) { cx = x; y += 40; }
            Rect chip{cx, y, cw, 32};
            bool on = g_game == i, hv = u.Hover(chip);
            if (hv) u.hand = true;
            u.Fill(chip, on ? Alpha(u.th.accent, 0.28f) : hv ? u.th.hover : u.th.card, 16);
            if (on) u.Stroke(chip, Alpha(u.th.accent, 0.8f), 16);
            if (ic) u.Image({chip.x + 10, chip.y + 7, 18, 18}, ic, 1, false, 4);
            u.Text({chip.x + (ic ? 36 : 14), chip.y, cw - (ic ? 46 : 28), 32}, name, kSmallBold, on ? u.th.text : u.th.sub);
            if (hv && u.pressed) g_game = i;
            cx += cw + 8;
        }
        y += 46;
    }
    // bulk bar
    if (g_selset.size() > 1) {
        Rect bar{x, y, w, 46};
        u.Fill(bar, Alpha(u.th.accent, 0.14f), 10);
        u.Text({bar.x + 16, bar.y, 200, bar.h}, std::to_wstring(g_selset.size()) + L" selected", kBodyBold, u.th.text);
        float bx = bar.x + 160;
        auto sel = Selected();
        if (u.Button(Ui::Id(L"b-fav"), {bx, bar.y + 6, 120, 34}, L"Favorite", icon::Star)) for (auto& p : sel) Library::Get().SetFav(p, true);
        if (u.Button(Ui::Id(L"b-copy"), {bx + 128, bar.y + 6, 110, 34}, L"Copy", icon::Copy)) { CopyFilesToClipboard(u.Hwnd(), sel); u.Toast(L"Copied"); }
        if (u.Button(Ui::Id(L"b-exp"), {bx + 246, bar.y + 6, 120, 34}, L"Export...", icon::Export)) ExportCopy(u, sel);
        if (u.Button(Ui::Id(L"b-move"), {bx + 374, bar.y + 6, 140, 34}, L"Move to...", icon::MoveTo)) MoveMenu(u, sel);
        if (u.Button(Ui::Id(L"b-del"), {bx + 522, bar.y + 6, 110, 34}, L"Delete", icon::Delete)) ConfirmDelete(u, sel);
        if (u.Button(Ui::Id(L"b-clear"), {bar.R() - 110, bar.y + 6, 100, 34}, L"Clear")) g_selset.clear();
        y += 56;
    }
    // keyboard
    if (u.focus == 0 && g_dlg == kNoDlg && !u.ModalOpen()) {
        if (u.ctrl && u.KeyPressed('A')) for (auto& cl : g_view) g_selset.insert(cl.path);
        if (u.KeyPressed(VK_DELETE) && !g_selset.empty()) ConfirmDelete(u, Selected());
        if (u.ctrl && u.KeyPressed('C') && !g_selset.empty()) { CopyFilesToClipboard(u.Hwnd(), Selected()); u.Toast(L"Copied"); }
        if (u.KeyPressed(VK_F2) && g_selset.size() == 1 && g_ren_path.empty()) { ClipInfo ci; if (Library::Get().Get(*g_selset.begin(), &ci)) StartRename(u, ci); }
        if (u.KeyPressed(VK_ESCAPE)) g_selset.clear();
    }

    Rect area{c.r.x, y, c.r.w, c.r.B() - y};
    if (g_view.empty()) {
        Rect e = Card(u, {x, y + 20, w, 180});
        u.Icon({e.x, e.y + 28, e.w, 40}, icon::Video, u.th.faint, kIconBig);
        std::wstring msg = all.empty() ? L"No clips yet. While playing, press " + a.s.Hotkey(L"save") + L" to save the last " + std::to_wstring(a.s.seconds) +
                                             L" seconds, or drop video files here to add them."
                         : !g_folder.empty() ? L"Nothing to show in this folder. To add a clip, right-click it and pick Move to folder."
                                       : L"Nothing matches these filters.";
        u.Text({e.x + 20, e.y + 84, e.w - 40, 70}, msg, kBody, u.th.sub, kCenter, false, true);
        ClipDialogs(u, c.r);
        return;
    }
    Rect content = BeginScroll(u, Ui::Id(L"c-scroll"), area);
    float top = y, bottom = y;
    auto click = [&](int i, const ClipInfo& cl, bool hv, Rect r) {
        if (!hv) return;
        if (u.pressed) {
            g_press_x = u.mx; g_press_y = u.my; g_press_path = cl.path;
            if (u.dbl) { if (cl.shot) OpenWithShell(cl.path); else { EditorOpen(cl.path); Go(kEditor); } return; }
            if (u.ctrl) { if (!g_selset.erase(cl.path)) g_selset.insert(cl.path); }
            else if (u.shift && g_last_click >= 0) { int a0 = std::min(g_last_click, i), a1 = std::max(g_last_click, i); for (int k = a0; k <= a1 && k < (int)g_view.size(); k++) g_selset.insert(g_view[k].path); }
            else if (!g_selset.count(cl.path) || g_selset.size() == 1) { g_selset.clear(); g_selset.insert(cl.path); }
            g_last_click = i;
        }
        if (u.released && g_press_path == cl.path && !u.ctrl && !u.shift && g_dlg == kNoDlg && g_ren_path.empty()) PreviewOpen(cl.path);   // a click (not a drag): preview
        if (u.rpressed) { if (!g_selset.count(cl.path)) { g_selset.clear(); g_selset.insert(cl.path); } ClipMenu(u, cl); }
        (void)r;
    };
    if (c.d.library_layout == 0) {
        float gap = 16, min_w = 236;
        int cols = std::max(1, (int)((w + gap) / (min_w + gap)));
        float tw = (w - gap * (cols - 1)) / cols, th = tw * 9 / 16, ch = th + 62;
        float view_top = top + 0, view_bot = c.r.B();
        for (size_t i = 0; i < g_view.size(); i++) {
            auto& cl = g_view[i];
            Rect card{x + (i % cols) * (tw + gap), top + (i / cols) * (ch + gap), tw, ch};
            bottom = card.B();
            // cull cards that are scrolled out of view (cheap: compares in content coordinates via Hover clip)
            (void)view_top; (void)view_bot;
            bool sel = g_selset.count(cl.path) > 0, hv = u.Hover(card);
            if (hv) u.hand = true;
            float k = u.Anim(Ui::Id(cl.path.c_str(), 3), hv ? 1.f : 0.f);
            Card(u, card, hv);
            if (sel) u.Stroke(card, u.th.accent, 12, 2);
            Rect t{card.x + 6, card.y + 6, card.w - 12, th - 6};
            u.Fill(t, u.th.card2, 8);
            if (ID2D1Bitmap* b = Thumb(u, cl.path)) {   // hover: the picture leans in a little
                float kz = u.Anim(Ui::Id(cl.path.c_str(), 19), hv ? 1.f : 0.f), gx = t.w * 0.035f * kz, gy = t.h * 0.035f * kz;
                u.PushClip(t); u.Image({t.x - gx, t.y - gy, t.w + 2 * gx, t.h + 2 * gy}, b, 1, true, 8); u.PopClip();
            } else u.Icon(t, cl.shot ? icon::Image : icon::Video, u.th.faint, kIconBig);
            if (!cl.shot && cl.duration > 0) Pill(u, {t.R() - 56, t.B() - 26, 50, 20}, FormatDuration(cl.duration), Hex(0xFFFFFF));
            if (cl.shot) Pill(u, {t.x + 6, t.B() - 26, 86, 20}, L"Screenshot", Hex(0xFFFFFF));
            if (!cl.dup_of.empty()) Pill(u, {t.x + 6, t.y + 6, 80, 20}, L"Duplicate", u.th.warn);
            // favorite star (always visible when on, on hover otherwise)
            Rect star{t.R() - 34, t.y + 4, 30, 30};
            if (cl.fav || k > 0) {
                bool sh = u.Hover(star);
                u.Fill(star, Alpha(Hex(0), 0.45f * std::max(k, cl.fav ? 1.f : 0.f)), 15);
                u.Icon(star, cl.fav ? icon::StarFill : icon::Star, cl.fav ? u.th.warn : Alpha(Hex(0xFFFFFF), k), kIconSmall);
                if (sh && u.pressed) { Library::Get().SetFav(cl.path, !cl.fav); u.pressed = false; }
            }
            if (k > 0 && !cl.shot) {
                Rect play{t.x + t.w / 2 - 24, t.y + t.h / 2 - 24, 48, 48};
                u.Fill(play, Alpha(Hex(0), 0.5f * k), 24);
                u.Icon(play, icon::Edit, Alpha(Hex(0xFFFFFF), k));
            }
            ClipName(u, {card.x + 12, t.B() + 8, card.w - 24, 20}, cl, kSmallBold, u.Hover(card));
            std::wstring meta = (cl.game.empty() ? L"" : cl.game + L" · ") + DateText(cl.mtime);
            u.Text({card.x + 12, t.B() + 28, card.w - 24, 18}, meta, kSmall, u.th.sub);
            std::wstring meta2 = FormatBytes(cl.size);
            if (cl.height) meta2 += L" · " + std::to_wstring(cl.height) + L"p";
            if (cl.fps > 0) meta2 += L" " + std::to_wstring((int)(cl.fps + 0.5f)) + L"fps";
            if (!cl.tags.empty()) meta2 += L" · " + cl.tags;
            u.Text({card.x + 12, t.B() + 44, card.w - 24, 18}, meta2, kSmall, u.th.faint);
            click((int)i, cl, hv, card);
        }
    } else {
        float rh = 60;
        u.Text({x + 100, top, 300, 24}, L"Name", kSmallBold, u.th.faint);
        float cols_x[] = {x + w * 0.42f, x + w * 0.58f, x + w * 0.72f, x + w * 0.80f, x + w * 0.90f};
        const wchar_t* hd[] = {L"Game", L"Date", L"Length", L"Quality", L"Size"};
        for (int k = 0; k < 5; k++) u.Text({cols_x[k], top, 140, 24}, hd[k], kSmallBold, u.th.faint);
        float ry = top + 28;
        for (size_t i = 0; i < g_view.size(); i++) {
            auto& cl = g_view[i];
            Rect r{x, ry, w, rh - 4};
            bool sel = g_selset.count(cl.path) > 0, hv = u.Hover(r);
            if (hv) u.hand = true;
            u.Fill(r, sel ? Alpha(u.th.accent, 0.18f) : hv ? u.th.hover : u.th.card, 8);
            Rect t{r.x + 6, r.y + 5, 80, 46};
            u.Fill(t, u.th.card2, 6);
            if (ID2D1Bitmap* b = Thumb(u, cl.path)) u.Image(t, b, 1, true, 6);
            ClipName(u, {x + 100, r.y, w * 0.42f - 130, r.h}, cl, kBody, u.Hover(r));
            if (cl.fav) u.Icon({x + w * 0.42f - 28, r.y, 22, r.h}, icon::StarFill, u.th.warn, kIconSmall);
            u.Text({cols_x[0], r.y, w * 0.15f, r.h}, cl.game.empty() ? L"-" : cl.game, kSmall, u.th.sub);
            u.Text({cols_x[1], r.y, w * 0.14f, r.h}, DateText(cl.mtime), kSmall, u.th.sub);
            u.Text({cols_x[2], r.y, w * 0.08f, r.h}, cl.shot ? L"-" : FormatDuration(cl.duration), kSmall, u.th.sub);
            u.Text({cols_x[3], r.y, w * 0.10f, r.h}, cl.height ? std::to_wstring(cl.height) + L"p" + (cl.fps > 0 ? L" " + std::to_wstring((int)(cl.fps + 0.5f)) : L"") : L"-", kSmall, u.th.sub);
            u.Text({cols_x[4], r.y, w * 0.10f, r.h}, FormatBytes(cl.size), kSmall, u.th.sub);
            click((int)i, cl, hv, r);
            ry += rh;
        }
        bottom = ry;
    }
    EndScroll(u, Ui::Id(L"c-scroll"), bottom + 30);
    (void)content;
    // drag out: press on a clip and move > 6 px
    if (u.down && !g_press_path.empty() && (std::fabs(u.mx - g_press_x) > 6 || std::fabs(u.my - g_press_y) > 6) && g_dlg == kNoDlg) {
        std::vector<std::wstring> files = g_selset.count(g_press_path) ? Selected() : std::vector<std::wstring>{g_press_path};
        g_press_path.clear();
        DragFilesOut(files);
    }
    if (!u.down) g_press_path.clear();
    // export jobs (smaller copies)
    for (auto& j : ExportJobs()) if (!j->done) { u.RequestFrame(300); break; }
    ClipDialogs(u, c.r);
}
// ---------------------------------------------------------------- clip preview (click a clip)
namespace {
Player g_pv;
std::wstring g_pv_path;
ClipInfo g_pv_info;
ComPtr<ID2D1Bitmap1> g_pv_bmp;
}  // namespace

bool PreviewIsOpen() { return !g_pv_path.empty(); }
void PreviewClose() {
    bool had = !g_pv_path.empty();
    g_pv.Close(); g_pv_bmp.Reset(); g_pv_path.clear();
    if (had) SetProcessWorkingSetSizeEx(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1, 0);   // the player's frames go back to Windows
}

void PreviewOpen(const std::wstring& path) {
    PreviewClose();
    ClipInfo c{};
    if (!Library::Get().Get(path, &c)) {   // not in the library (yet): name and date from the file itself
        c.path = path; IsMediaFile(path, &c.shot);
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) c.mtime = ((int64_t)fa.ftLastWriteTime.dwHighDateTime << 32) | fa.ftLastWriteTime.dwLowDateTime;
    }
    if (!c.shot && c.duration <= 0) { SourceInfo si; if (ProbeSource(path, &si)) c.duration = si.duration; }
    if (!c.shot && c.duration <= 0) { OpenWithShell(path); return; }   // unreadable here: let Windows try
    Library::Get().SetOpened(path);
    g_pv_info = c; g_pv_path = path;
    if (c.shot) return;
    Project p;
    p.segs.push_back({path, 0, c.duration, 1});
    g_pv.on_frame = [] { if (AppReady()) TheApp().RunOnMain([] { MainWindowRefresh(); }); };
    g_pv.SetProject(p);
    g_pv.Play();
}

void PreviewDraw(Ui& u) {
    const ClipInfo& c = g_pv_info;
    u.Fill({0, 0, u.Width(), u.Height()}, Hex(0, 0.78f));
    float pw = std::min(u.Width() - 140, 1180.f), vh = pw * 9 / 16;
    if (vh + 190 > u.Height()) { vh = u.Height() - 190; pw = vh * 16 / 9; }
    Rect panel{(u.Width() - pw) / 2, (u.Height() - vh - 104) / 2, pw, vh + 104};
    u.Fill(panel, u.th.card, 16);
    Rect video{panel.x, panel.y, pw, vh};
    u.Fill(video, Hex(0), 16);
    if (c.shot) { if (!g_pv_bmp) g_pv_bmp = u.LoadBitmap(g_pv_path, 3840); }
    else {
        std::vector<uint8_t> a, b; int aw, ah, bw, bh;
        if (g_pv.Take(&a, &aw, &ah, &b, &bw, &bh) && !a.empty() && aw > 0) {
            if (g_pv_bmp) { D2D1_SIZE_U s = g_pv_bmp->GetPixelSize(); if ((int)s.width != aw || (int)s.height != ah) g_pv_bmp.Reset(); }
            if (!g_pv_bmp) g_pv_bmp = u.BitmapFromPixels(a.data(), aw, ah, aw * 4);
            else g_pv_bmp->CopyFromMemory(nullptr, a.data(), aw * 4);
        }
    }
    if (g_pv_bmp) u.Image(video, g_pv_bmp.Get(), 1, false, 16);
    float cy = video.B() + 14, x = panel.x + 20, right = panel.R() - 20;
    // actions, right side
    if (u.IconButton(Ui::Id(L"pv-close"), {right - 38, cy, 38, 38}, icon::Close, L"Close (Esc)") || u.KeyPressed(VK_ESCAPE)) { PreviewClose(); return; }
    if (u.Button(Ui::Id(L"pv-folder"), {right - 196, cy, 150, 38}, L"Show in folder", icon::Folder)) ShowInFolder(g_pv_path);
    float bx = right - 196;
    if (!c.shot && u.Button(Ui::Id(L"pv-edit"), {bx - 110, cy, 100, 38}, L"Edit", icon::Edit, true)) {
        std::wstring p = g_pv_path; PreviewClose(); EditorOpen(p); Go(kEditor); return;
    }
    if (!c.shot) bx -= 110;
    // play/pause + position
    if (!c.shot) {
        double dur = c.duration, t = std::min(g_pv.Time(), dur);
        bool playing = g_pv.Playing();
        if (u.IconButton(Ui::Id(L"pv-play"), {x, cy, 38, 38}, playing ? icon::Pause : icon::Play, playing ? L"Pause (Space)" : L"Play (Space)") || u.KeyPressed(VK_SPACE)) {
            if (playing) g_pv.Pause(); else { if (t >= dur - 0.05) g_pv.Seek(0); g_pv.Play(); }
        }
        std::wstring tt = FormatDuration(t) + L" / " + FormatDuration(dur);
        float sw = std::max(80.f, bx - x - 54 - 110);
        float v = (float)t;
        if (u.Slider(Ui::Id(L"pv-seek"), {x + 48, cy, sw, 38}, &v, 0, (float)dur)) g_pv.Seek(v);
        u.Text({x + 56 + sw, cy, 100, 38}, tt, kSmall, u.th.sub);
        if (playing) u.RequestFrame(33);
    }
    u.Text({x, cy + 46, pw - 40, 22}, c.Name(), kBodyBold, u.th.text);
    u.Text({x, cy + 68, pw - 40, 20}, (c.game.empty() ? L"" : c.game + L" · ") + DateText(c.mtime), kSmall, u.th.sub);
    if (u.pressed && !panel.Has(u.mx, u.my)) PreviewClose();   // click outside: close
}

}  // namespace page
