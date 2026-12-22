// Settings > About > Updates: one button that looks at the latest GitHub release and, when it's newer, downloads its
// installer, checks it against the SHA-256 GitHub publishes for it and runs it. Only ever connects when pressed.
#include "app.h"
#include <bcrypt.h>
#include <algorithm>

namespace {
UpdateInfo g;   // main thread only; the workers hand their results over with RunOnMain
std::string g_url, g_sha;

void Set(UpdateInfo::State st, const std::wstring& note) { g.state = st; g.note = note; MainWindowRefresh(); }

std::string Sha256(std::string& d) {
    BYTE h[32]; std::string s;
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, (PUCHAR)d.data(), (ULONG)d.size(), h, sizeof h) != 0) return s;
    for (BYTE b : h) { char x[3]; snprintf(x, 3, "%02x", b); s += x; }
    return s;
}

// The installer replaces the copy in Programs\tone-deaf; for a copy anywhere else it is told which exe to replace.
bool Installed() {
    wchar_t dir[MAX_PATH];
    return SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, dir)) && !_wcsicmp(ExeDir().c_str(), (std::wstring(dir) + L"\\Programs\\tone-deaf").c_str());
}

bool CanWrite() {   // may the installer (no admin) put a new exe in this folder?
    HANDLE f = CreateFileW((ExeDir() + L"\\update.tmp").c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    return CloseHandle(f);
}

const wchar_t* Busy() {   // the installer closes tone deaf: never in the middle of these
    return TheApp().rec.Active() ? L"A recording is running. Stop it, then press Install." : EditorBusy() ? L"An export is running. Press Install when it's done." : nullptr;
}

void Install(const std::string& exe) {
    if (auto why = Busy()) return Set(UpdateInfo::Available, why);
    wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp);
    std::wstring path = std::wstring(tmp) + L"tone-deaf-setup.exe";
    FILE* f = _wfopen(path.c_str(), L"wb");
    bool ok = f && fwrite(exe.data(), 1, exe.size(), f) == exe.size();
    if (f && fclose(f)) ok = false;
    // /update: setup waits for tone deaf to close by itself, then installs and starts the new one
    wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring args = Installed() ? L"/update" : L"/update \"" + std::wstring(self) + L"\"";
    if (!ok || (INT_PTR)ShellExecuteW(nullptr, L"open", path.c_str(), args.c_str(), nullptr, SW_SHOWNORMAL) <= 32) return Set(UpdateInfo::Available, L"Couldn't start the installer. Try again.");
    Log("update: installing %ls", g.version.c_str());
    if (TheApp().remote) LinkSend(false, kCmdExit, L"");
    CloseMainWindow();
}
}  // namespace

const UpdateInfo& Update() { return g; }

const std::wstring& AppVersion() {   // from the exe's version resource (src/tone-deaf.rc)
    static const std::wstring v = [] {
        wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::vector<BYTE> d(GetFileVersionInfoSizeW(exe, nullptr));
        VS_FIXEDFILEINFO* i = nullptr; UINT n = 0;
        if (d.empty() || !GetFileVersionInfoW(exe, 0, (DWORD)d.size(), d.data()) || !VerQueryValueW(d.data(), L"\\", (void**)&i, &n)) return std::wstring(L"0.0.0");
        return std::to_wstring(HIWORD(i->dwFileVersionMS)) + L"." + std::to_wstring(LOWORD(i->dwFileVersionMS)) + L"." + std::to_wstring(HIWORD(i->dwFileVersionLS));
    }();
    return v;
}

bool NewerVersion(const std::wstring& a, const std::wstring& b) {   // is a newer than b? "0.10.0" > "0.9.3"
    int x[3] = {}, y[3] = {};
    if (swscanf(a.c_str(), L"%d.%d.%d", x, x + 1, x + 2) != 3 || swscanf(b.c_str(), L"%d.%d.%d", y, y + 1, y + 2) != 3) return false;
    return std::lexicographical_compare(y, y + 3, x, x + 3);
}

void UpdateCheck() {
    Set(UpdateInfo::Working, L"Checking GitHub for a new version...");
    std::thread([] {
        std::string json, url, sha; std::wstring ver;
        int code = WebGet("https://api.github.com/repos/soui1l/tone-deaf/releases/latest", &json);
        bool ok = code == 200 && ReadRelease(json, &ver, &url, &sha);
        Log("update: check -> %d, latest %ls", code, ver.c_str());
        TheApp().RunOnMain([=] {
            if (!ok) return Set(UpdateInfo::Idle, code ? L"GitHub didn't give a usable answer. Try again later." : L"Couldn't reach GitHub. Check your connection and try again.");
            if (!NewerVersion(ver, AppVersion())) return Set(UpdateInfo::Idle, L"You have the latest version.");
            g.version = ver; g_url = url; g_sha = sha;
            Set(UpdateInfo::Available, L"Version " + ver + L" is out. Installing closes tone deaf and opens the new version; settings and clips are kept.");
        });
    }).detach();
}

void UpdateInstall() {
    if (!CanWrite()) {
        ShellExecuteW(nullptr, L"open", (std::wstring(kGetUrl) + L"/releases/latest").c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return Set(UpdateInfo::Available, L"Windows doesn't let tone deaf change its own folder, so it can't update itself. Download the new version from the page that opened.");
    }
    if (auto why = Busy()) return Set(UpdateInfo::Available, why);
    Set(UpdateInfo::Working, L"Downloading " + g.version + L"...");
    std::thread([url = g_url, sha = g_sha] {
        auto exe = std::make_shared<std::string>();
        int code = WebGet(url, exe.get());
        bool ok = code == 200 && Sha256(*exe) == sha;
        Log("update: download -> %d, %zu bytes, %s", code, exe->size(), ok ? "verified" : "NOT verified");
        TheApp().RunOnMain([=] {
            if (ok) Install(*exe);
            else Set(UpdateInfo::Available, code == 200 ? L"The download was incomplete or damaged, so it wasn't installed. Try again." : L"The download failed. Try again.");
        });
    }).detach();
}
