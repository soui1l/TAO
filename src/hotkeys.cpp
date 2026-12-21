// Hotkeys. Keyboard combos use RegisterHotKey (works while a game has focus, costs nothing between presses).
// Mouse buttons and push-to-talk (which needs key *release*) use low-level input hooks, installed only when such a
// binding exists: they run for every input event system-wide, so TAO keeps them off unless asked for.
#include "app.h"
#include <algorithm>

namespace {
struct KeyName { UINT vk; const wchar_t* name; };
const KeyName kNames[] = {
    {VK_SNAPSHOT, L"PrintScreen"}, {VK_INSERT, L"Insert"}, {VK_DELETE, L"Delete"}, {VK_HOME, L"Home"}, {VK_END, L"End"},
    {VK_PRIOR, L"PageUp"}, {VK_NEXT, L"PageDown"}, {VK_PAUSE, L"Pause"}, {VK_SCROLL, L"ScrollLock"}, {VK_SPACE, L"Space"},
    {VK_TAB, L"Tab"}, {VK_UP, L"Up"}, {VK_DOWN, L"Down"}, {VK_LEFT, L"Left"}, {VK_RIGHT, L"Right"}, {VK_CAPITAL, L"CapsLock"},
    {VK_XBUTTON1, L"Mouse4"}, {VK_XBUTTON2, L"Mouse5"}, {VK_MBUTTON, L"MiddleMouse"}, {VK_MULTIPLY, L"Num*"}, {VK_ADD, L"Num+"},
    {VK_SUBTRACT, L"Num-"}, {VK_DIVIDE, L"Num/"}, {VK_DECIMAL, L"Num."}, {VK_OEM_3, L"`"}, {VK_OEM_MINUS, L"-"}, {VK_OEM_PLUS, L"="},
    {VK_OEM_4, L"["}, {VK_OEM_6, L"]"}, {VK_OEM_1, L";"}, {VK_OEM_7, L"'"}, {VK_OEM_COMMA, L","}, {VK_OEM_PERIOD, L"."},
    {VK_OEM_2, L"/"}, {VK_OEM_5, L"\\"},
};
bool IsMouse(UINT vk) { return vk == VK_XBUTTON1 || vk == VK_XBUTTON2 || vk == VK_MBUTTON; }

struct Hold { UINT mods, vk; int action; bool down; };
std::vector<Hold> g_kb, g_mouse;       // bindings served by the low-level hooks
HHOOK g_kb_hook = nullptr, g_mouse_hook = nullptr;
HWND g_target = nullptr;
std::vector<int> g_registered;

UINT CurrentMods() {
    UINT m = 0;
    if (GetAsyncKeyState(VK_CONTROL) & 0x8000) m |= MOD_CONTROL;
    if (GetAsyncKeyState(VK_MENU) & 0x8000) m |= MOD_ALT;
    if (GetAsyncKeyState(VK_SHIFT) & 0x8000) m |= MOD_SHIFT;
    if ((GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000) m |= MOD_WIN;
    return m;
}

LRESULT CALLBACK KbProc(int code, WPARAM w, LPARAM l) {
    if (code == HC_ACTION) {
        auto* k = (KBDLLHOOKSTRUCT*)l;
        bool dn = w == WM_KEYDOWN || w == WM_SYSKEYDOWN, up = w == WM_KEYUP || w == WM_SYSKEYUP;
        for (auto& h : g_kb)
            if (h.vk == k->vkCode) {
                if (dn && !h.down) { h.down = true; PostMessageW(g_target, kActionMsg, h.action, 1); }   // auto-repeat ignored
                else if (up && h.down) { h.down = false; PostMessageW(g_target, kActionMsg, h.action, 0); }
            }
    }
    return CallNextHookEx(nullptr, code, w, l);
}

LRESULT CALLBACK MouseProc(int code, WPARAM w, LPARAM l) {
    if (code == HC_ACTION && (w == WM_XBUTTONDOWN || w == WM_XBUTTONUP || w == WM_MBUTTONDOWN || w == WM_MBUTTONUP)) {
        auto* m = (MSLLHOOKSTRUCT*)l;
        UINT vk = (w == WM_MBUTTONDOWN || w == WM_MBUTTONUP) ? VK_MBUTTON : (HIWORD(m->mouseData) == XBUTTON1 ? VK_XBUTTON1 : VK_XBUTTON2);
        bool dn = w == WM_XBUTTONDOWN || w == WM_MBUTTONDOWN;
        for (auto& h : g_mouse)
            if (h.vk == vk) {
                if (dn && (h.mods == 0 || (CurrentMods() & h.mods) == h.mods)) { h.down = true; PostMessageW(g_target, kActionMsg, h.action, 1); }
                else if (!dn && h.down) { h.down = false; PostMessageW(g_target, kActionMsg, h.action, 0); }
            }
    }
    return CallNextHookEx(nullptr, code, w, l);
}
}  // namespace

bool Hotkeys::Parse(std::wstring s, UINT* mods, UINT* vk) {
    *mods = 0; *vk = 0;
    if (s.empty()) return false;
    size_t pos = 0;
    while (pos <= s.size()) {
        std::wstring rest = s.substr(pos);  // a key name that itself contains '+' ("Num+") ends the combo
        for (auto& k : kNames) if (_wcsicmp(k.name, rest.c_str()) == 0) { *vk = k.vk; return true; }
        size_t e = s.find(L'+', pos == s.size() ? pos : pos + 1);  // "Ctrl++" style keys
        if (e == std::wstring::npos) e = s.size();
        std::wstring t = s.substr(pos, e - pos);
        std::wstring u = t; for (auto& c : u) c = towupper(c);
        if (u == L"CTRL" || u == L"CONTROL") *mods |= MOD_CONTROL;
        else if (u == L"ALT") *mods |= MOD_ALT;
        else if (u == L"SHIFT") *mods |= MOD_SHIFT;
        else if (u == L"WIN") *mods |= MOD_WIN;
        else if (u.size() >= 2 && u[0] == L'F' && iswdigit(u[1])) { int n = _wtoi(u.c_str() + 1); if (n < 1 || n > 24) return false; *vk = VK_F1 + n - 1; }
        else if (u.size() >= 4 && u.rfind(L"NUM", 0) == 0 && iswdigit(u[3])) *vk = VK_NUMPAD0 + (u[3] - L'0');
        else if (u.size() == 1 && iswalnum(u[0])) *vk = u[0];
        else {
            bool found = false;
            for (auto& k : kNames) if (_wcsicmp(k.name, t.c_str()) == 0) { *vk = k.vk; found = true; }
            if (!found) return false;
        }
        pos = e + 1;
    }
    return *vk != 0;
}

std::wstring Hotkeys::Format(UINT mods, UINT vk) {
    std::wstring s;
    if (mods & MOD_CONTROL) s += L"Ctrl+";
    if (mods & MOD_ALT) s += L"Alt+";
    if (mods & MOD_SHIFT) s += L"Shift+";
    if (mods & MOD_WIN) s += L"Win+";
    if (vk >= VK_F1 && vk <= VK_F24) return s + L"F" + std::to_wstring(vk - VK_F1 + 1);
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return s + L"Num" + std::to_wstring(vk - VK_NUMPAD0);
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return s + (wchar_t)vk;
    for (auto& k : kNames) if (k.vk == vk) return s + k.name;
    return L"";
}

void Hotkeys::Unregister() {
    for (int id : g_registered) UnregisterHotKey(g_target, id);
    g_registered.clear();
    if (g_kb_hook) { UnhookWindowsHookEx(g_kb_hook); g_kb_hook = nullptr; }
    if (g_mouse_hook) { UnhookWindowsHookEx(g_mouse_hook); g_mouse_hook = nullptr; }
    g_kb.clear(); g_mouse.clear();
}

void Hotkeys::Apply(HWND hwnd, const Settings& s, const std::wstring& game_save) {
    Unregister();
    g_target = hwnd;
    status.clear();
    std::map<std::pair<UINT, UINT>, int> used;
    const auto& acts = Actions();
    for (int i = 0; i < (int)acts.size(); i++) {
        std::wstring key = acts[i].key, combo = (key == L"save" && !game_save.empty()) ? game_save : s.Hotkey(key);
        UINT mods, vk;
        if (combo.empty()) { status[key] = L"off"; continue; }
        if (!Parse(combo, &mods, &vk)) { status[key] = L"Not a key tone deaf understands"; continue; }
        auto k = std::make_pair(mods, vk);
        if (used.count(k)) { status[key] = std::wstring(L"Same key as \"") + acts[used[k]].name + L"\""; continue; }
        used[k] = i;
        bool hold = key == L"ptt";
        if (IsMouse(vk)) { g_mouse.push_back({mods, vk, i, false}); status[key] = L""; }
        else if (hold) { g_kb.push_back({mods, vk, i, false}); status[key] = L""; }
        else if (RegisterHotKey(hwnd, 100 + i, mods | MOD_NOREPEAT, vk)) { g_registered.push_back(100 + i); status[key] = L""; }
        else status[key] = L"Used by another app";
    }
    if (!g_kb.empty()) g_kb_hook = SetWindowsHookExW(WH_KEYBOARD_LL, KbProc, GetModuleHandleW(nullptr), 0);
    if (!g_mouse.empty()) g_mouse_hook = SetWindowsHookExW(WH_MOUSE_LL, MouseProc, GetModuleHandleW(nullptr), 0);
}
