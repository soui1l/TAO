// TAO's UI toolkit: immediate-mode widgets drawn with Direct2D/DirectWrite (both ship with Windows).
// The window is redrawn only when something changes (input, an animation, a video frame), so an idle window costs
// no CPU, and closing it frees every GPU/text resource. No Qt/Electron/browser: one exe, no extra DLLs.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d2d1_3.h>
#include <dwrite_3.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace ui {
using Microsoft::WRL::ComPtr;
int64_t NowMs();

struct Color { float r = 0, g = 0, b = 0, a = 1; };
constexpr Color Hex(uint32_t rgb, float a = 1) { return {((rgb >> 16) & 255) / 255.f, ((rgb >> 8) & 255) / 255.f, (rgb & 255) / 255.f, a}; }
Color Mix(Color a, Color b, float t);
inline Color Alpha(Color c, float a) { c.a *= a; return c; }

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    bool Has(float px, float py) const { return px >= x && py >= y && px < x + w && py < y + h; }
    Rect Inset(float d) const { return {x + d, y + d, w - 2 * d, h - 2 * d}; }
    Rect Inset(float dx, float dy) const { return {x + dx, y + dy, w - 2 * dx, h - 2 * dy}; }
    float R() const { return x + w; }
    float B() const { return y + h; }
    Rect Left(float ww) const { return {x, y, ww, h}; }
    Rect Right(float ww) const { return {x + w - ww, y, ww, h}; }
    Rect Top(float hh) const { return {x, y, w, hh}; }
};

enum Font { kBody, kBodyBold, kSmall, kSmallBold, kTitle, kHeading, kBig, kIcon, kIconSmall, kIconBig, kMono, kLabel, kDisplay, kFontCount };   // kLabel: small mono caps with tracking; kDisplay: the big Home headline
enum Align { kLeft, kCenter, kRight };

// Segoe Fluent Icons / Segoe MDL2 Assets code points (fonts built into Windows 10/11).
namespace icon {
constexpr wchar_t Home = 0xE80F, Video = 0xE714, Edit = 0xE70F, Game = 0xE7FC, Record = 0xE7C8, Audio = 0xE767, Settings = 0xE713,
                  Perf = 0xE9D9, Folder = 0xE8B7, Star = 0xE734, StarFill = 0xE735, Delete = 0xE74D, Share = 0xE72D, Copy = 0xE8C8,
                  Play = 0xE768, Pause = 0xE769, Stop = 0xE71A, Cut = 0xE8C6, Back = 0xE72B, Forward = 0xE72A, Add = 0xE710,
                  Search = 0xE721, Camera = 0xE722, Mic = 0xE720, MicOff = 0xEC54, Volume = 0xE767, Mute = 0xE74F, Check = 0xE73E,
                  Close = 0xE711, Save = 0xE74E, Export = 0xEDE1, Tag = 0xE8EC, Rename = 0xE8AC, Grid = 0xF0E2, List = 0xE8FD,
                  Sort = 0xE8CB, Filter = 0xE71C, Refresh = 0xE72C, Info = 0xE946, Warning = 0xE7BA, Keyboard = 0xE765,
                  Network = 0xE968, Image = 0xEB9F, Text = 0xE8D2, Crop = 0xE7A8, Speed = 0xEC4A, Split = 0xE8C6, Music = 0xEC4F,
                  Undo = 0xE7A7, Redo = 0xE7A6, ZoomIn = 0xE8A3, ZoomOut = 0xE71F, Bookmark = 0xE8A4, Shield = 0xEA18,
                  Download = 0xE896, Up = 0xE70E, Down = 0xE70D, More = 0xE712, Link = 0xE71B, Eye = 0xE7B3, Clock = 0xE823,
                  Storage = 0xEDA2, Monitor = 0xE7F4, Window = 0xE737, Lock = 0xE72E, Merge = 0xEA3C, Color = 0xE790, MoveTo = 0xE8DE,
                  Transition = 0xE8AB, Chat = 0xE8BD, Prev = 0xE892, Next = 0xE893, FrameBack = 0xE76B, FrameFwd = 0xE76C, Open = 0xE8E5;
}

struct Theme {   // "ink": near-black, warm off-white type, one sharp accent; hairlines instead of heavy boxes
    Color bg = Hex(0x0A0B0D), side = Hex(0x0A0B0D), card = Hex(0x111318), card2 = Hex(0x171A20), hover = Hex(0x1E222A),
          line = Hex(0x262A33), text = Hex(0xECEAE4), sub = Hex(0x949AA4), faint = Hex(0x6A707A), accent = Hex(0x4C7DFF),
          accent2 = Hex(0x8FB0FF), danger = Hex(0xFF5A4E), ok = Hex(0x6BD49A), warn = Hex(0xF2B84B);
    float round = 0.45f;   // corner radius scale (Appearance > Corners): 0.45 sharp, 1 soft
    int motion = 2;        // 0 off, 1 calm, 2 full
};
Theme ThemeFor(int tone);   // 0 ink, 1 graphite, 2 midnight
float Ease(float t);
Theme AsciiTheme(int which);   // the colours of an ASCII theme: 0 flowers, 1 koi, 2 eye        // 0..1 -> eased 0..1 (cubic out)

class Ui {
public:
    // ---- lifetime (called by the window) ----
    bool Init(HWND hwnd);            // creates the D3D11 device, swap chain, D2D context, fonts
    void Resize();                   // after WM_SIZE / DPI change
    void Shutdown();
    bool BeginFrame();               // false if the window is minimized
    void EndFrame();                 // draws popups/tooltips/toasts, presents
    bool capture_next = false;       // test mode: copy the next frame to captured (before it is presented)
    std::vector<uint8_t> captured;   // BGRA
    UINT captured_w = 0, captured_h = 0;
    float test_dpi = 0;              // test mode: draw as on a display with this DPI (then Resize)
    ID3D11Device* Device() { return d3d_.Get(); }
    ID2D1DeviceContext* Dc() { return dc_.Get(); }
    IWICImagingFactory* Wic() { return wic_.Get(); }
    IDWriteFactory* Dw() { return dw_.Get(); }
    float Width() const { return w_; }
    float Height() const { return h_; }
    float Dpi() const { return dpi_; }
    HWND Hwnd() const { return hwnd_; }

    // ---- input, in DIPs; set by the window's message handler ----
    float mx = -1, my = -1, wheel = 0;
    bool down = false, pressed = false, released = false, rpressed = false, dbl = false, ctrl = false, shift = false;
    std::wstring chars;           // typed text this frame
    std::vector<UINT> keys;       // WM_KEYDOWN virtual keys this frame
    bool KeyPressed(UINT vk) const;
    void ClearInput();            // after each frame

    // ---- frame state ----
    void RequestFrame(int ms = 16) { next_frame_ms_ = next_frame_ms_ < 0 ? ms : (ms < next_frame_ms_ ? ms : next_frame_ms_); }
    int NextFrameMs() const { return next_frame_ms_; }   // <0 = nothing animating: sleep until input
    float Dt() const { return dt_; }
    Theme th;

    // ---- ids ----
    static uint64_t Id(const wchar_t* s, uint64_t seed = 0);
    static uint64_t Id(const void* p, uint64_t seed = 0);
    static uint64_t Id(uint64_t a, uint64_t b);

    // ---- drawing ----
    void Fill(Rect r, Color c, float radius = 0);
    void Stroke(Rect r, Color c, float radius = 0, float width = 1);
    void Gradient(Rect r, Color a, Color b, float radius = 0, bool vertical = false);
    void Line(float x1, float y1, float x2, float y2, Color c, float width = 1);
    void Circle(float cx, float cy, float rad, Color c, bool fill = true, float width = 1);
    void Text(Rect r, const std::wstring& s, Font f, Color c, Align h = kLeft, bool vcenter = true, bool wrap = false);
    void Icon(Rect r, wchar_t glyph, Color c, Font f = kIcon) { Text(r, std::wstring(1, glyph), f, c, kCenter); }
    float TextWidth(const std::wstring& s, Font f);
    float TextHeight(const std::wstring& s, Font f, float width);
    std::vector<float> CharX(const std::wstring& s, Font f);   // left edge of each character, then the end
    void SetHeadFont(int style);   // titles/headings/big numbers: 0 condensed (Bahnschrift), 1 grotesk (Segoe UI Variable Display), 2 mono
    // ASCII: a slowly drifting field of characters (redrawn ~8x a second into a cached bitmap, then just blitted), and a
    // "decoding" effect for text (k 0..1: random glyphs resolving left to right)
    void AsciiField(Rect r, float opacity, bool live);
    static std::wstring Scramble(const std::wstring& s, float k, uint32_t seed = 0);
    IDWriteTextFormat* Fmt(Font f) { return fmt_[f].Get(); }
    void Image(Rect r, ID2D1Bitmap* bmp, float opacity = 1, bool cover = true, float radius = 0);
    void Svg(Rect r, const char* svg);   // vector picture (SVG text, scaled to r by its viewBox); the string must outlive the window
    void Polyline(const std::vector<D2D1_POINT_2F>& pts, Color c, float width = 1.5f, bool fill_below = false, float base_y = 0);
    void PushClip(Rect r);
    void PopClip();
    void PushOffset(float dx, float dy);  // translates drawing and mouse (scroll areas)
    void PopOffset();
    ComPtr<ID2D1Bitmap1> LoadBitmap(const std::wstring& path, UINT max_w = 0);     // JPEG/PNG -> GPU bitmap
    ComPtr<ID2D1Bitmap1> LoadBitmapRes(int res_id);                                  // RCDATA PNG
    ComPtr<ID2D1Bitmap1> BitmapFromPixels(const void* bgra, UINT w, UINT h, UINT stride);

    // ---- interaction helpers ----
    bool Hover(Rect r) const;            // mouse inside r and inside the current clip, not covered by a popup/modal
    bool Clicked(Rect r) const { return pressed && Hover(r); }
    float Anim(uint64_t id, float target, float speed = 14);  // smooth approach; requests frames until settled
    uint64_t hot = 0, active = 0, focus = 0;
    bool block_input = false;            // a modal is open: widgets ignore the mouse
    bool hand = false;                   // a clickable thing is under the mouse: hand cursor
    int layer = 0, top_layer = 0;        // page dialogs: widgets drawn below the top layer ignore the mouse

    // ---- widgets (return true when the value changed / the button was clicked) ----
    bool Button(uint64_t id, Rect r, const std::wstring& label, wchar_t glyph = 0, bool primary = false, bool enabled = true);
    bool IconButton(uint64_t id, Rect r, wchar_t glyph, const std::wstring& tip = L"", bool on = false, bool enabled = true);
    bool Toggle(uint64_t id, Rect r, bool* v);
    bool Checkbox(uint64_t id, Rect r, bool* v, const std::wstring& label);
    bool Slider(uint64_t id, Rect r, float* v, float lo, float hi, float step = 0);
    bool Dropdown(uint64_t id, Rect r, const std::vector<std::wstring>& items, int* sel);
    bool TextInput(uint64_t id, Rect r, std::wstring* s, const std::wstring& placeholder = L"", bool commit_on_enter = false);
    bool Segmented(uint64_t id, Rect r, const std::vector<std::wstring>& items, int* sel);
    void Tooltip(const std::wstring& s) { tip_ = s; }
    void Toast(const std::wstring& s, bool error = false);
    void Meter(Rect r, float level, float peak);          // audio level meter, 0..1
    void Progress(Rect r, float v);
    // ---- modal confirm dialog: draw with Modal(); true while open ----
    struct ModalBox { std::wstring title, text, ok = L"OK", cancel = L"Cancel"; bool danger = false; std::function<void()> on_ok; };
    void ShowModal(ModalBox m) { modal_ = std::move(m); modal_open_ = true; modal_t0_ = NowMs(); }
    bool ModalOpen() const { return modal_open_; }
    void FocusEnd(uint64_t id) { focus = id; caret_ = (size_t)-1; }   // focus a text box with the caret after its text

private:
    void DrawPopups();
    void DrawModal();
    IDWriteTextLayout* Layout(const std::wstring& s, Font f, float w, float h, Align a, bool wrap);
    ID2D1SolidColorBrush* Brush(Color c);
    void CreateTarget();
    HWND hwnd_ = nullptr;
    ComPtr<ID3D11Device> d3d_;
    ComPtr<ID3D11DeviceContext> d3dctx_;
    ComPtr<IDXGISwapChain1> swap_;
    ComPtr<ID2D1Factory1> d2f_;
    ComPtr<ID2D1Device> d2dev_;
    ComPtr<ID2D1DeviceContext> dc_;
    ComPtr<ID2D1Bitmap1> target_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<IDWriteFactory> dw_;
    ComPtr<IDWriteTextFormat> fmt_[kFontCount];
    ComPtr<IDWriteInlineObject> ellipsis_[kFontCount];
    ComPtr<IDWriteTextLayout> layout_;
    ComPtr<IWICImagingFactory> wic_;
    ComPtr<ID2D1Bitmap1> field_;       // cached ASCII field
    int64_t field_ms_ = 0;
    int head_style_ = -1;
    int64_t modal_t0_ = 0;
    std::vector<std::pair<const char*, ComPtr<ID2D1SvgDocument>>> svgs_;
    float w_ = 0, h_ = 0, dpi_ = 96, dt_ = 0;
    int64_t last_qpc_ = 0;
    int next_frame_ms_ = -1;
    std::unordered_map<uint64_t, float> anim_;
    std::vector<Rect> clips_;
    std::vector<std::pair<float, float>> offsets_;
    float ox_ = 0, oy_ = 0;               // current total offset
    // popup (dropdown list)
    struct Popup { uint64_t id = 0; Rect r; std::vector<std::wstring> items; int sel = -1, result = -1; bool open = false; int64_t t0 = 0; } popup_;
    std::wstring tip_, shown_tip_;
    float tip_x_ = 0, tip_y_ = 0;
    int64_t tip_since_ = 0;
    struct ToastMsg { std::wstring text; bool error; int64_t until, t0; };
    std::vector<ToastMsg> toasts_;
    ModalBox modal_;
    bool modal_open_ = false;
    // text input state
    size_t caret_ = 0;
    std::wstring edit_;            // a "save on Enter" text box's text while it has focus (callers pass a fresh copy each frame)
    uint64_t edit_id_ = 0;         // which box edit_ belongs to
    std::wstring pend_; uint64_t pend_id_ = 0;   // a box's unsaved text when another box (drawn earlier) took the focus
    int64_t caret_t0_ = 0;
};

std::wstring FormatBytes(uint64_t b);
std::wstring FormatDuration(double seconds);  // 1:05, 1:02:03
}  // namespace ui
