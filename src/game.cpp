// Game capture plumbing on the TAO side: which game is in front, is it safe to hook, load tao_hook.dll into it.
#include "common.h"
#include <cwctype>
#include <tlhelp32.h>

static bool HasVisibleWindow(DWORD pid) {
    struct Q { DWORD pid; bool found; } q{pid, false};
    EnumWindows([](HWND w, LPARAM l) -> BOOL {
        auto* q = (Q*)l; DWORD p = 0; GetWindowThreadProcessId(w, &p);
        if (p == q->pid && IsWindowVisible(w) && !IsIconic(w)) { q->found = true; return FALSE; }
        return TRUE;
    }, (LPARAM)&q);
    return q.found;
}

// A running process from the user's opt-in list that has a window up (in front or not: you may be using another
// display). Process list once a second costs ~1 ms of CPU, only while the list is non-empty.
DWORD FindGame(const std::vector<std::wstring>& games, std::wstring* name, std::wstring* path) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe{}; pe.dwSize = sizeof pe;
    DWORD pid = 0;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !pid; ok = Process32NextW(snap, &pe))
        for (auto& g : games)
            if (_wcsicmp(g.c_str(), pe.szExeFile) == 0 && HasVisibleWindow(pe.th32ProcessID)) { pid = pe.th32ProcessID; break; }
    CloseHandle(snap);
    if (!pid) return 0;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return 0;
    wchar_t buf[MAX_PATH]; DWORD n = MAX_PATH;
    BOOL ok = QueryFullProcessImageNameW(p, 0, buf, &n);
    CloseHandle(p);
    if (!ok) return 0;
    *path = buf; *name = path->substr(path->find_last_of(L'\\') + 1);
    return pid;
}

// Loading a DLL into a game protected by anti-cheat can get the account banned. Refuse known games, and any game that
// ships anti-cheat files beside it. A false positive only means "record the screen instead", so err on that side.
const wchar_t* AntiCheat(const std::wstring& name, const std::wstring& path) {
    static const wchar_t* exes[] = {
        L"VALORANT-Win64-Shipping.exe", L"League of Legends.exe", L"RobloxPlayerBeta.exe", L"Overwatch.exe",
        L"FortniteClient-Win64-Shipping.exe", L"r5apex.exe", L"r5apex_dx12.exe", L"cs2.exe", L"csgo.exe", L"dota2.exe",
        L"DeadByDaylight-Win64-Shipping.exe", L"RainbowSix.exe", L"RainbowSix_Vulkan.exe", L"TslGame.exe",
        L"EscapeFromTarkov.exe", L"GTA5.exe", L"GTA5_Enhanced.exe", L"RustClient.exe", L"GenshinImpact.exe", L"YuanShen.exe",
        L"StarRail.exe", L"ZenlessZoneZero.exe", L"cod.exe", L"Marvel-Win64-Shipping.exe", L"destiny2.exe",
        L"Warframe.x64.exe", L"eldenring.exe", L"nightreign.exe", L"start_protected_game.exe", L"bf2042.exe", L"bf6.exe",
        L"RocketLeague.exe", L"FallGuys_client_game.exe", L"Brawlhalla.exe", L"VRChat.exe", L"TheFinals.exe",
        L"Deadlock.exe", L"project8.exe", L"MultiVersus.exe", L"HuntGame.exe", L"Spectre.exe", L"delta_force.exe"};
    for (auto e : exes) if (_wcsicmp(e, name.c_str()) == 0) return L"it is a known anti-cheat game";
    static const wchar_t* marks[] = {L"anticheat", L"anti-cheat", L"battleye", L"_be.exe", L"equ8", L"xigncode", L"gameguard", L"nprotect", L"mhyprot"};
    // Exe folder and 3 parents: Unreal games keep the exe in <root>\<Game>\Binaries\Win64 and EasyAntiCheat in <root>.
    std::wstring dir = path.substr(0, path.find_last_of(L'\\'));
    for (int lvl = 0; lvl < 4 && dir.size() > 3; lvl++) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                std::wstring f = fd.cFileName;
                for (auto& c : f) c = towlower(c);
                for (auto m : marks) if (f.find(m) != std::wstring::npos) { FindClose(h); return L"anti-cheat files are installed with it"; }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        size_t s = dir.find_last_of(L'\\');
        if (s == std::wstring::npos) break;
        dir.resize(s);
    }
    return nullptr;
}

// tao_hook.dll is embedded in TAO.exe (RCDATA 2) so TAO stays one file; written next to the exe on first use.
// The name carries a hash: a game still holding an older copy never blocks an updated TAO.
static std::wstring HookDll() {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(2), MAKEINTRESOURCEW(10) /*RT_RCDATA*/);
    HGLOBAL g = r ? LoadResource(nullptr, r) : nullptr;
    auto* data = g ? (const BYTE*)LockResource(g) : nullptr;
    DWORD size = r ? SizeofResource(nullptr, r) : 0;
    if (!data || !size) return L"";
    uint32_t h = 2166136261u;
    for (DWORD i = 0; i < size; i++) h = (h ^ data[i]) * 16777619u;
    wchar_t path[MAX_PATH]; swprintf(path, MAX_PATH, L"%ls\\tone-deaf-hook_%08x.dll", ExeDir().c_str(), h);
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) return path;
    std::wstring tmp = std::wstring(path) + L".tmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD wrote = 0;
    bool ok = f != INVALID_HANDLE_VALUE && WriteFile(f, data, size, &wrote, nullptr) && wrote == size;
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    if (!ok || !MoveFileExW(tmp.c_str(), path, MOVEFILE_REPLACE_EXISTING)) { DeleteFileW(tmp.c_str()); Log("game capture: cannot write %ls", path); return L""; }
    return path;
}

// LoadLibraryW(tao_hook.dll) inside the game, via a remote thread (the same method OBS game capture uses).
bool InjectHook(DWORD pid) {
    std::wstring dll = HookDll();
    if (dll.empty()) return false;
    HANDLE p = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_QUERY_INFORMATION, FALSE, pid);
    if (!p) { Log("game capture: cannot open pid %lu (error %lu; game running as administrator?)", pid, GetLastError()); return false; }
    BOOL wow = FALSE; IsWow64Process(p, &wow);
    if (wow) { Log("game capture: pid %lu is a 32-bit game, not supported", pid); CloseHandle(p); return false; }
    size_t bytes = (dll.size() + 1) * sizeof(wchar_t);
    void* mem = VirtualAllocEx(p, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    auto load = (LPTHREAD_START_ROUTINE)(void*)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");
    HANDLE t = mem && WriteProcessMemory(p, mem, dll.c_str(), bytes, nullptr) ? CreateRemoteThread(p, nullptr, 0, load, mem, 0, nullptr) : nullptr;
    DWORD code = 0, wait = WAIT_FAILED;
    if (t) { wait = WaitForSingleObject(t, 10000); GetExitCodeThread(t, &code); CloseHandle(t); }
    if (mem && (!t || wait == WAIT_OBJECT_0)) VirtualFreeEx(p, mem, 0, MEM_RELEASE);  // still in use if the thread hung: leak 1 page
    CloseHandle(p);
    Log("game capture: hook %s pid %lu", code ? "loaded into" : "failed to load into", pid);
    return code != 0;
}
