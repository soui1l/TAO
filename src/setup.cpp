// TAO-Setup.exe: per-user installer (no admin) with TAO.exe embedded as RCDATA 1.
//   TAO-Setup.exe               no questions: install/upgrade to %LOCALAPPDATA%\Programs\TAO, Start menu + desktop shortcuts,
//                               Apps & features entry, then start TAO
//   uninstall.exe /uninstall    (this same exe, copied into the install folder) removes TAO; clips are kept
//   add /S to either for no dialogs
#include <windows.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <string>

static const wchar_t* kUninstKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\TAO";
static std::wstring g_dir;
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

// Closes only the TAO.exe running from the install folder (so its files can be replaced or removed).
static void CloseInstalledTao() {
    std::wstring target = g_dir + L"\\TAO.exe";
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W pe{sizeof(pe)};
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (lstrcmpiW(pe.szExeFile, L"TAO.exe")) continue;
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID);
        if (!h) continue;
        wchar_t path[MAX_PATH]; DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(h, 0, path, &n) && !lstrcmpiW(path, target.c_str())) { TerminateProcess(h, 0); WaitForSingleObject(h, 3000); }
        CloseHandle(h);
    }
    CloseHandle(snap);
}

static bool WriteTao() {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(1), (LPCWSTR)RT_RCDATA);
    if (!r) return false;
    const void* data = LockResource(LoadResource(nullptr, r));
    DWORD size = SizeofResource(nullptr, r);
    std::wstring tmp = g_dir + L"\\TAO.exe.new";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0; BOOL ok = WriteFile(f, data, size, &w, nullptr) && w == size;
    CloseHandle(f);
    if (ok) ok = MoveFileExW(tmp.c_str(), (g_dir + L"\\TAO.exe").c_str(), MOVEFILE_REPLACE_EXISTING);
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}

static void SetStr(HKEY k, const wchar_t* name, const std::wstring& v) {
    RegSetValueExW(k, name, 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
}

static int Install() {
    SHCreateDirectoryExW(nullptr, g_dir.c_str(), nullptr);
    CloseInstalledTao();
    if (!WriteTao()) { Say(L"Couldn't write TAO.exe. Exit tone deaf from its tray icon and run setup again.", MB_ICONERROR); return 2; }
    wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring uninst = g_dir + L"\\uninstall.exe", exe = g_dir + L"\\TAO.exe";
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
        SetStr(k, L"DisplayVersion", L"0.2.0");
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

static int Uninstall() {
    if (!Ask(L"Remove tone deaf and its settings?\n\nYour clips and screenshots are kept.")) return 1;
    CloseInstalledTao();
    DeleteFileW(Shortcut(FOLDERID_Programs).c_str()); DeleteFileW(OldShortcut(FOLDERID_Programs).c_str());
    DeleteFileW(Shortcut(FOLDERID_Desktop).c_str()); DeleteFileW(OldShortcut(FOLDERID_Desktop).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, kUninstKey);
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
        RegDeleteValueW(k, L"TAO"); RegCloseKey(k);
    }
    // Only files TAO itself creates; the folder goes only if nothing else is left (e.g. a Clips fallback folder stays).
    for (const wchar_t* f : {L"TAO.exe", L"tao_hook.dll", L"tao.ini", L"tao.log", L"library.db", L"wgc.json"}) DeleteFileW((g_dir + L"\\" + f).c_str());
    // This exe is running, so a hidden cmd removes it and the cache once we've exited.
    std::wstring cmd = L"cmd.exe /c ping -n 3 127.0.0.1 >nul & del /f /q \"" + g_dir + L"\\uninstall.exe\" & del /f /q \"" + g_dir + L"\\clip-sound.*\" & del /f /q \"" + g_dir + L"\\banner.*\" & rd /s /q \"" + g_dir +
                       L"\\cache\" & rd \"" + g_dir + L"\"";
    STARTUPINFOW si{sizeof(si)}; PROCESS_INFORMATION pi{};
    wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp);  // cmd must not sit inside the folder it removes
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, tmp, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    Say(L"tone deaf was removed.");
    return 0;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR cmd, int) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    g_dir = Known(FOLDERID_LocalAppData) + L"\\Programs\\TAO";
    g_quiet = wcsstr(cmd, L"/S");
    return wcsstr(cmd, L"/uninstall") ? Uninstall() : Install();
}
