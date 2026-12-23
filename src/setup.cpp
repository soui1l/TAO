// tone-deaf-setup.exe: per-user installer (no admin) with tone-deaf.exe embedded as RCDATA 1.
//   tone-deaf-setup.exe         no questions: install/upgrade to %LOCALAPPDATA%\Programs\tone-deaf (an older
//                               Programs\TAO moves over), Start menu + desktop shortcuts, Apps & features entry, then start it
//   tone-deaf-setup.exe /update the same, run by tone deaf's own update button: gives it time to close by itself first
//   tone-deaf-setup.exe /update "D:\some folder\tone-deaf.exe"  a copy outside the install folder: replaces only that exe
//   uninstall.exe /uninstall    (this same exe, copied into the install folder) removes tone deaf; clips are kept
//   add /S to either for no dialogs
#include <windows.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <string>
#include "version.h"

static const wchar_t* kUninstKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\tone-deaf";
static const wchar_t* kOldUninstKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\TAO";   // before 0.2.1
static const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static std::wstring g_dir;
static std::wstring g_exe = L"tone-deaf.exe";   // a copy updated in place may have another name
static bool g_update; // /update: tone deaf is closing by itself, wait for it
static bool g_quiet;  // /S: no dialogs, TAO not started (scripted installs, tests)

static std::wstring Known(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr; std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) r = p;
    CoTaskMemFree(p);
    return r;
}
static bool Ask(const wchar_t* text) { return g_quiet || MessageBoxW(nullptr, text, L"tone deaf setup", MB_YESNO | MB_ICONQUESTION) == IDYES; }
static void Say(const wchar_t* text, UINT icon = MB_ICONINFORMATION) { if (!g_quiet) MessageBoxW(nullptr, text, L"tone deaf setup", MB_OK | icon); }
static std::wstring Shortcut(REFKNOWNFOLDERID where) { return Known(where) + L"\\tone deaf.lnk"; }   // the app is "tone deaf" since 0.2
static std::wstring OldShortcut(REFKNOWNFOLDERID where) { return Known(where) + L"\\tao.lnk"; }

// Closes only tone deaf running from `dir` (so its files can be replaced, moved or removed); older ones were TAO.exe.
static void CloseRunning(const std::wstring& dir) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W pe{sizeof(pe)};
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (lstrcmpiW(pe.szExeFile, g_exe.c_str()) && lstrcmpiW(pe.szExeFile, L"TAO.exe")) continue;
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID);
        if (!h) continue;
        wchar_t path[MAX_PATH]; DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(h, 0, path, &n) && !lstrcmpiW(path, (dir + L"\\" + pe.szExeFile).c_str())) {
            if (!g_update || WaitForSingleObject(h, 10000) != WAIT_OBJECT_0) { TerminateProcess(h, 0); WaitForSingleObject(h, 3000); }
        }
        CloseHandle(h);
    }
    CloseHandle(snap);
}

static bool WriteTao() {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(1), (LPCWSTR)RT_RCDATA);
    if (!r) return false;
    const void* data = LockResource(LoadResource(nullptr, r));
    DWORD size = SizeofResource(nullptr, r);
    std::wstring tmp = g_dir + L"\\" + g_exe + L".new";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0; BOOL ok = WriteFile(f, data, size, &w, nullptr) && w == size;
    CloseHandle(f);
    if (ok) ok = MoveFileExW(tmp.c_str(), (g_dir + L"\\" + g_exe).c_str(), MOVEFILE_REPLACE_EXISTING);
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}

static void SetStr(HKEY k, const wchar_t* name, const std::wstring& v) {
    RegSetValueExW(k, name, 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
}

// 0.2.1 renamed the folder and the files. An older install moves over whole: settings, library, thumbnails, your
// pictures (tone deaf renames tao.ini itself on its first start). If the folder can't be moved, its files are copied.
static void MoveOldInstall() {
    std::wstring old = Known(FOLDERID_LocalAppData) + L"\\Programs\\TAO";
    if (GetFileAttributesW(old.c_str()) == INVALID_FILE_ATTRIBUTES || GetFileAttributesW(g_dir.c_str()) != INVALID_FILE_ATTRIBUTES) return;
    CloseRunning(old);
    if (!MoveFileW(old.c_str(), g_dir.c_str())) {
        SHCreateDirectoryExW(nullptr, g_dir.c_str(), nullptr);
        WIN32_FIND_DATAW fd;
        HANDLE fh = FindFirstFileW((old + L"\\*").c_str(), &fd);
        if (fh != INVALID_HANDLE_VALUE) {
            do if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) CopyFileW((old + L"\\" + fd.cFileName).c_str(), (g_dir + L"\\" + fd.cFileName).c_str(), TRUE);
            while (FindNextFileW(fh, &fd));
            FindClose(fh);
        }
    }
    DeleteFileW((g_dir + L"\\TAO.exe").c_str());   // the new exe and uninstaller are written next
    RegDeleteTreeW(HKEY_CURRENT_USER, kOldUninstKey);
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE | KEY_QUERY_VALUE, &k) == ERROR_SUCCESS) {
        if (RegQueryValueExW(k, L"TAO", nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {   // it started with Windows: keep that
            RegDeleteValueW(k, L"TAO");
            SetStr(k, L"tone deaf", L"\"" + g_dir + L"\\tone-deaf.exe\" --minimized");
        }
        RegCloseKey(k);
    }
}

static int Install() {
    MoveOldInstall();
    SHCreateDirectoryExW(nullptr, g_dir.c_str(), nullptr);
    CloseRunning(g_dir);
    if (!WriteTao()) { Say(L"Couldn't write tone-deaf.exe. Exit tone deaf from its tray icon and run setup again.", MB_ICONERROR); return 2; }
    wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring uninst = g_dir + L"\\uninstall.exe", exe = g_dir + L"\\tone-deaf.exe";
    CopyFileW(self, uninst.c_str(), FALSE);

    IShellLinkW* sl = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl)))) {
        sl->SetPath(exe.c_str()); sl->SetWorkingDirectory(g_dir.c_str()); sl->SetDescription(L"tone deaf instant replay");
        IPersistFile* pf = nullptr;
        if (SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(&pf)))) {
            for (auto id : {&FOLDERID_Programs, &FOLDERID_Desktop}) {
                DeleteFileW(Shortcut(*id).c_str());
                DeleteFileW(OldShortcut(*id).c_str());   // tao.lnk from before the rename
                pf->Save(Shortcut(*id).c_str(), TRUE);
            }
            pf->Release();
        }
        sl->Release();
    }
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kUninstKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        SetStr(k, L"DisplayName", L"tone deaf");
        SetStr(k, L"DisplayVersion", L"" TD_VERSION_STR);
        SetStr(k, L"Publisher", L"tone deaf");
        SetStr(k, L"DisplayIcon", exe);
        SetStr(k, L"InstallLocation", g_dir);
        SetStr(k, L"UninstallString", L"\"" + uninst + L"\" /uninstall");
        DWORD one = 1, kb = 0;
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (GetFileAttributesExW(exe.c_str(), GetFileExInfoStandard, &fa)) kb = fa.nFileSizeLow / 1024 * 2;  // TAO + uninstaller
        RegSetValueExW(k, L"NoModify", 0, REG_DWORD, (const BYTE*)&one, 4);
        RegSetValueExW(k, L"NoRepair", 0, REG_DWORD, (const BYTE*)&one, 4);
        RegSetValueExW(k, L"EstimatedSize", 0, REG_DWORD, (const BYTE*)&kb, 4);
        RegCloseKey(k);
    }
    if (!g_quiet) ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, g_dir.c_str(), SW_SHOWNORMAL);
    return 0;
}

// A copy outside the install folder: settings sit next to the exe, so replacing just the exe keeps everything.
static int UpdateCopy(const std::wstring& exe) {
    size_t cut = exe.rfind(L'\\');
    if (cut == std::wstring::npos || GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) return 2;
    g_dir = exe.substr(0, cut); g_exe = exe.substr(cut + 1);
    CloseRunning(g_dir);
    bool ok = WriteTao();
    if (!ok) Say(L"Couldn't replace tone deaf's exe, so this is still the old version. Try the update again.", MB_ICONERROR);
    if (!g_quiet) ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, g_dir.c_str(), SW_SHOWNORMAL);
    return ok ? 0 : 2;
}

// Deletes files (wildcards too) or a folder inside the install folder.
static void Remove(const wchar_t* what) {
    std::wstring from = g_dir + L"\\" + what + L'\0';   // a list ends with two zeros
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE; op.pFrom = from.c_str(); op.fFlags = FOF_NO_UI | FOF_FILESONLY;
    SHFileOperationW(&op);
}

// Windows can't delete an exe that is running, so uninstall.exe carries on from a copy in the temp folder, which
// Windows empties by itself.
static bool ContinueFromTemp(const wchar_t* args) {
    wchar_t self[MAX_PATH], tmp[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH); GetTempPathW(MAX_PATH, tmp);
    if (lstrcmpiW(self, (g_dir + L"\\uninstall.exe").c_str())) return false;   // this is the copy (or the setup exe)
    std::wstring copy = std::wstring(tmp) + L"tone-deaf-uninstall.exe";
    return CopyFileW(self, copy.c_str(), FALSE) && (INT_PTR)ShellExecuteW(nullptr, L"open", copy.c_str(), args, tmp, SW_SHOWNORMAL) > 32;
}

static int Uninstall() {
    if (!Ask(L"Remove tone deaf and its settings?\n\nYour clips and screenshots are kept.")) return 1;
    CloseRunning(g_dir);
    DeleteFileW(Shortcut(FOLDERID_Programs).c_str()); DeleteFileW(OldShortcut(FOLDERID_Programs).c_str());
    DeleteFileW(Shortcut(FOLDERID_Desktop).c_str()); DeleteFileW(OldShortcut(FOLDERID_Desktop).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, kUninstKey);
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
        RegDeleteValueW(k, L"tone deaf"); RegDeleteValueW(k, L"TAO"); RegCloseKey(k);
    }
    // Only files tone deaf itself creates (and the tao names from before 0.2.1); the folder goes only if nothing else is left (e.g. a Clips fallback folder stays).
    for (const wchar_t* f : {L"tone-deaf.exe", L"tone-deaf.ini", L"tone-deaf.log", L"tone-deaf.old.log", L"TAO.exe", L"tao.ini", L"tao.log", L"tao.old.log", L"library.db", L"wgc.json"}) DeleteFileW((g_dir + L"\\" + f).c_str());
    for (const wchar_t* f : {L"clip-sound.*", L"banner.*", L"*hook_*.dll", L"cache", L"riot"}) Remove(f);
    std::wstring self = g_dir + L"\\uninstall.exe";   // the copy that started this one may still be closing
    for (int i = 0; i < 50 && !DeleteFileW(self.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND; i++) Sleep(100);
    RemoveDirectoryW(g_dir.c_str());
    Say(L"tone deaf was removed.");
    return 0;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR cmd, int) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    g_dir = Known(FOLDERID_LocalAppData) + L"\\Programs\\tone-deaf";
    g_quiet = wcsstr(cmd, L"/S");
    g_update = wcsstr(cmd, L"/update");
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (g_update && argv && argc > 1 && argv[argc - 1][0] != L'/') return UpdateCopy(argv[argc - 1]);   // the path comes last
    if (!wcsstr(cmd, L"/uninstall")) return Install();
    return ContinueFromTemp(cmd) ? 0 : Uninstall();
}
