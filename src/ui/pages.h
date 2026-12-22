// Pages of the TAO window and the helpers they share. Every page is a function drawn each frame (immediate mode);
// page state lives in file-static structs inside each page's .cpp and is dropped when the window closes.
#pragma once
#include "ui.h"
#include "../app.h"
#include "../library.h"
#include <map>

namespace page {
using namespace ui;

enum Page { kHome, kClips, kEditor, kGames, kSettings, kPerf, kPageCount };
constexpr int kSettingsTabs = 11;  // Recording, Audio, General, Hotkeys, Clips & storage, Overlay, Privacy, Appearance, Backup, Discord, About
struct NavItem { Page p; const wchar_t* name; wchar_t glyph; const wchar_t* key; };
const NavItem* Nav();             // kPageCount entries

struct Ctx {
    Ui& u;
    App& a;
    Rect r;                       // the page's area (right of the sidebar)
    Settings& d;                  // working copy of the settings this page edits
};

// navigation between pages (window.cpp)
void Go(Page p);
Page Current();

// --- shared drawing helpers (window.cpp) ---
void Header(Ui& u, Rect r, const std::wstring& title, const std::wstring& sub);
Rect Card(Ui& u, Rect r, bool hover = false);
float Section(Ui& u, float x, float y, float w, const std::wstring& title, const std::wstring& sub = L"");  // returns y below
// A labelled setting row inside a card: label + explanation on the left, the control's rect on the right.
Rect Row(Ui& u, float x, float& y, float w, const std::wstring& label, const std::wstring& help, float ctrl_w = 240, float h = 0);
void Divider(Ui& u, float x, float y, float w);
Rect BeginScroll(Ui& u, uint64_t id, Rect area);     // returns the content rect (y already scrolled)
void EndScroll(Ui& u, uint64_t id, float content_bottom);
void ScrollTo(uint64_t id, float y);
void Pill(Ui& u, Rect r, const std::wstring& text, Color c);
void Spark(Ui& u, Rect r, const std::vector<float>& v, Color c, float max_v = 0);
ID2D1Bitmap* Thumb(Ui& u, const std::wstring& clip_path);
ID2D1Bitmap* ImageFile(Ui& u, const std::wstring& path);  // a picture file (cached until the window closes)  // cached thumbnail (nullptr until it exists)
void ColorPickerOpen(Ui& u, std::wstring* hex);   // colour popover at the mouse (src/ui/colorpick.cpp)
bool ColorPicker(Ui& u);                                    // draw it after the page; true when the colour changed this frame
void ColorPickerClose(Ui& u);
void ClipName(Ui& u, Rect r, const ClipInfo& cl, Font f, bool hover);   // name + pencil; inline rename (src/ui/page_clips.cpp)
ID2D1Bitmap* CatPhoto(Ui& u, int res);                    // 5: cat peeking over the clips card, 6: cat hanging from the top
void DropBitmaps();                                       // window closing / device reset

// Settings edits: changes that need the recorder restarted are held until the user presses Apply.
bool NeedsRestart(const Settings& a, const Settings& b);
void Commit(Ctx& c);              // apply the working copy now (if it needs no restart) or mark it pending

// hotkey capture (window.cpp): the next key combo / mouse button pressed in the window
void BeginKeyCapture(const std::wstring& action);
bool KeyCaptureActive(const std::wstring& action);
bool TakeCapturedKey(const std::wstring& action, std::wstring* combo);

// shell helpers
void ShowInFolder(const std::wstring& path);
void OpenWithShell(const std::wstring& path);
std::wstring PickFolder(HWND owner, const std::wstring& title, const std::wstring& start);
std::vector<std::wstring> PickFiles(HWND owner, bool multi, const wchar_t* filter_name, const wchar_t* filter_spec);
std::wstring PickSaveFile(HWND owner, const std::wstring& suggested, const wchar_t* filter_name, const wchar_t* filter_spec);
void DragFilesOut(const std::vector<std::wstring>& paths);
std::wstring DateText(int64_t filetime);

// pages
void Home(Ctx& c);
void Clips(Ctx& c);
void Editor(Ctx& c);
void Games(Ctx& c);
void Recording(Ctx& c);
void Audio(Ctx& c);
void SettingsPage(Ctx& c);
void SettingsTab(int tab);                    // which settings tab is open
void Perf(Ctx& c);
void EditorOpen(const std::wstring& clip);   // load a clip into the editor
void EditorRelease();                         // window closing: stop playback, free decoder
void ClipsRelease();
void ClipMenu(Ui& u, const ClipInfo& c);      // right-click menu for a clip (Clips page, Home)
void ClipDialogs(Ui& u, Rect area);           // rename / tags / folder / share dialogs that menu opens
void PreviewOpen(const std::wstring& path);   // click a clip: play it in a window over the page
void PreviewClose();
bool PreviewIsOpen();
void PreviewDraw(Ui& u);
void GamesRelease();
ID2D1Bitmap* ExeIcon(Ui& u, const std::wstring& path);   // a program's icon (Games page, sidebar)
void PerfRelease();
bool Alive(Ui& u);                          // animate ambient things: the window is in front and Motion is not Off
int64_t PageEnteredMs();                     // when the current page came on screen (entrance animations)
bool ExportRunning();
void TitleText(Ui& u, Rect r, const std::wstring& text, Font f, Color c, uint64_t key, int64_t t0 = 0, float k = 1);   // a title in the ASCII theme's style (window.cpp); k < 1: still decoding
// the ASCII themes' art (themeart.cpp)
void RoseVine(Ui& u, const std::vector<float>& cx, float x0, float cap, float base, float gh, float grow, float bloom, uint32_t seed, float alpha, bool front);
float RoseVineRight(float gh);
void ThemeIcon(Ui& u, int theme, float x, float y, int which, wchar_t glyph, Color c, float t, bool on);
void ThemeArtRelease();
void CopyText(HWND owner, const std::wstring& s);   // text on the clipboard (src/ui/colorpick.cpp)
void SettingsOwnerPreview(bool on);           // test mode: show the owner-only settings rows
void EditorSetTab(int tab);                   // test mode                           // stop querying GPU counters
}  // namespace page
