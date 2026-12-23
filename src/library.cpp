// Clip library (see library.h). Metadata/thumbnails are made by one low-priority background thread that pauses while
// a game runs (unless the TAO window is open), so the library never competes with gameplay.
#include "library.h"
#include "app.h"
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>
#include <algorithm>
#include <cwctype>

namespace {
std::wstring Lower(std::wstring s) { for (auto& c : s) c = towlower(c); return s; }
std::wstring Ext(const std::wstring& p) { size_t d = p.find_last_of(L'.'), s = p.find_last_of(L'\\'); return d == std::wstring::npos || (s != std::wstring::npos && d < s) ? L"" : Lower(p.substr(d)); }
uint64_t Fnv(const std::wstring& s) { uint64_t h = 1469598103934665603ull; for (wchar_t c : s) { h ^= (uint64_t)c; h *= 1099511628211ull; } return h; }
std::string Utf8(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0); WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr); return s;
}
std::wstring Wide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0); MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n); return w;
}
std::wstring Clean(std::wstring s) { for (auto& c : s) if (c == L'\t' || c == L'\n' || c == L'\r') c = L' '; return s; }
bool FileStat(const std::wstring& p, uint64_t* size, int64_t* mtime) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a) || (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
    *size = ((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    *mtime = ((int64_t)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
    return true;
}
// "MyGame 2026-12-17 21-05-33.mp4" (TAO's naming) -> "MyGame"
std::wstring GameFromName(const std::wstring& name) {
    size_t sp = name.find_last_of(L' ');   // "Roblox 3": TAO's names since 0.1.4
    if (sp != std::wstring::npos && sp > 0 && sp + 1 < name.size() && std::all_of(name.begin() + sp + 1, name.end(), [](wchar_t c) { return iswdigit(c) != 0; })) {
        std::wstring g = name.substr(0, sp);
        return g == L"Desktop" || (g == L"TAO" || g == L"tone deaf") ? L"" : g;
    }
    if (name.size() < 21) return L"";   // older names: "<Game> 2026-12-17 21-53-32"
    size_t p = name.size() - 20;
    while (p > 0 && !(iswdigit(name[p]) && name[p + 4] == L'-' && name[p + 7] == L'-')) { if (name.size() - p > 40) return L""; p--; }
    std::wstring g = name.substr(0, p);
    while (!g.empty() && g.back() == L' ') g.pop_back();
    return (g == L"TAO" || g == L"tone deaf") ? L"" : g;
}
bool ValidName(const std::wstring& n) {
    if (n.empty() || n.size() > 200) return false;
    for (wchar_t c : n) if (wcschr(L"\\/:*?\"<>|", c) || c < 32) return false;
    return n.back() != L'.' && n.back() != L' ';
}
uint64_t HashHead(const std::wstring& p) {  // identical-file check: size + first 64 KB
    HANDLE f = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return 0;
    std::vector<uint8_t> b(65536); DWORD n = 0;
    ReadFile(f, b.data(), (DWORD)b.size(), &n, nullptr);
    CloseHandle(f);
    uint64_t h = 1469598103934665603ull;
    for (DWORD i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}
int64_t NowFt() { FILETIME t; GetSystemTimeAsFileTime(&t); return ((int64_t)t.dwHighDateTime << 32) | t.dwLowDateTime; }
bool Under(const std::wstring& path, const std::wstring& root) {
    return !root.empty() && path.size() > root.size() + 1 && path[root.size()] == L'\\' && _wcsnicmp(path.c_str(), root.c_str(), root.size()) == 0;
}
// "Auto-delete safe" is a hidden file in the folder itself: it stays with the folder when that is renamed or moved in
// Explorer, and losing the settings or library.db doesn't unprotect anything. Can't tell (drive error) counts as safe.
constexpr wchar_t kSafeMark[] = L"\\.tone-deaf-safe";
bool SafeDir(const std::wstring& dir) { return GetFileAttributesW((dir + kSafeMark).c_str()) != INVALID_FILE_ATTRIBUTES || GetLastError() != ERROR_FILE_NOT_FOUND; }
}  // namespace

bool IsMediaFile(const std::wstring& path, bool* image) {
    std::wstring e = Ext(path);
    bool img = e == L".png" || e == L".jpg" || e == L".jpeg";
    if (image) *image = img;
    return img || e == L".mp4" || e == L".mov" || e == L".m4v";
}

std::wstring ClipInfo::Name() const {
    size_t s = path.find_last_of(L'\\') + 1, d = path.find_last_of(L'.');
    return path.substr(s, d == std::wstring::npos || d < s ? std::wstring::npos : d - s);
}
std::wstring ClipInfo::Folder(const std::wstring& root) const {
    if (!Under(path, root)) return L"";
    std::wstring rest = path.substr(root.size() + 1);
    size_t s = rest.find(L'\\');
    return s == std::wstring::npos ? L"" : rest.substr(0, s);
}

Library& Library::Get() { static Library l; return l; }

void Library::Open(const std::wstring& exe_dir, const Settings& s) {
    db_ = exe_dir + L"\\library.db";
    thumbs_ = exe_dir + L"\\cache\\thumbs";
    SHCreateDirectoryExW(nullptr, thumbs_.c_str(), nullptr);
    clips_root = s.out_dir; shots_root = s.shot_dir;
    Load();
    th_ = std::thread([this] { Worker(); });
    th_.detach();  // lives until the process exits; it only reads/writes files TAO owns
    Rescan();
}

void Library::SetRoots(const std::wstring& clips, const std::wstring& shots) {
    { std::lock_guard<std::mutex> l(m_); clips_root = clips; shots_root = shots; }
    Rescan();
}

void Library::Load() {
    FILE* f = _wfopen(db_.c_str(), L"rb");
    if (!f) return;
    std::string all; char buf[65536]; size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) all.append(buf, n);
    fclose(f);
    std::lock_guard<std::mutex> l(m_);
    size_t pos = 0;
    while (pos < all.size()) {
        size_t e = all.find('\n', pos); if (e == std::string::npos) e = all.size();
        std::string line = all.substr(pos, e - pos); pos = e + 1;
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::wstring> fld;
        for (size_t p = 0;;) { size_t t = line.find('\t', p); fld.push_back(Wide(line.substr(p, t == std::string::npos ? std::string::npos : t - p))); if (t == std::string::npos) break; p = t + 1; }
        if (fld.size() < 13) continue;
        ClipInfo c;
        c.path = fld[0]; c.fav = fld[1] == L"1"; c.tags = fld[2]; c.game = fld[3];
        c.size = _wcstoui64(fld[4].c_str(), nullptr, 10); c.mtime = _wcstoi64(fld[5].c_str(), nullptr, 10);
        c.duration = _wtof(fld[6].c_str()); c.width = _wtoi(fld[7].c_str()); c.height = _wtoi(fld[8].c_str()); c.fps = (float)_wtof(fld[9].c_str());
        for (size_t p = 0; p < fld[10].size();) { size_t t = fld[10].find(L';', p); if (t == std::wstring::npos) t = fld[10].size(); if (t > p) c.marks.push_back(_wtof(fld[10].substr(p, t - p).c_str())); p = t + 1; }
        c.external = fld[11] == L"1";
        c.hash = _wcstoui64(fld[12].c_str(), nullptr, 16);
        c.opened = fld.size() > 13 ? _wcstoi64(fld[13].c_str(), nullptr, 10) : 0;
        if (c.opened <= 0) { c.opened = NowFt(); dirty_ = true; }   // from before this was kept: the clock starts now, never "not opened for years"
        IsMediaFile(c.path, &c.shot);
        c.probed = c.duration > 0 || (c.shot && c.width > 0);
        clips_[Lower(c.path)] = c;
    }
}

void Library::Reload() {
    { std::lock_guard<std::mutex> l(m_); clips_.clear(); todo_.clear(); dirty_ = false; }
    Load();
    version++;
}

void Library::Flush() {
    if (suspended) return;
    std::string out = "# TAO library: path, favorite, tags, game, size, mtime, duration, width, height, fps, bookmarks, imported, hash, opened\n";
    {
        std::lock_guard<std::mutex> l(m_);
        if (!dirty_) return;
        for (auto& [k, c] : clips_) {
            std::wstring marks;
            for (double m : c.marks) { wchar_t b[32]; swprintf(b, 32, L"%.2f;", m); marks += b; }
            wchar_t nums[256];
            swprintf(nums, 256, L"%llu\t%lld\t%.3f\t%d\t%d\t%.2f", (unsigned long long)c.size, (long long)c.mtime, c.duration, c.width, c.height, c.fps);
            wchar_t h[24]; swprintf(h, 24, L"%llx", (unsigned long long)c.hash);
            out += Utf8(c.path + L"\t" + (c.fav ? L"1" : L"0") + L"\t" + Clean(c.tags) + L"\t" + Clean(c.game) + L"\t" + nums + L"\t" + marks + L"\t" +
                        (c.external ? L"1" : L"0") + L"\t" + h + L"\t" + std::to_wstring(c.opened)) + "\n";
        }
        dirty_ = false;
    }
    std::wstring part = db_ + L".part";
    if (FILE* f = _wfopen(part.c_str(), L"wb")) {
        bool ok = fwrite(out.data(), 1, out.size(), f) == out.size();
        ok = fclose(f) == 0 && ok;
        if (ok) MoveFileExW(part.c_str(), db_.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
}

static void Walk(const std::wstring& dir, std::vector<std::wstring>& out, int depth) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::wstring n = fd.cFileName;
        if (n == L"." || n == L".." || (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (depth < 3) Walk(dir + L"\\" + n, out, depth + 1); }
        else if (IsMediaFile(n, nullptr)) out.push_back(dir + L"\\" + n);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

void Library::Rescan() {
    {
        std::lock_guard<std::mutex> l(m_);
        if (scanning_) return;
        scanning_ = true;
    }
    std::thread([this] {
        std::wstring a, b;
        { std::lock_guard<std::mutex> l(m_); a = clips_root; b = shots_root; }
        std::vector<std::wstring> files;
        Walk(a, files, 0);
        if (_wcsicmp(a.c_str(), b.c_str()) != 0) Walk(b, files, 0);
        std::lock_guard<std::mutex> l(m_);
        std::map<std::wstring, bool> seen;
        for (auto& f : files) {
            std::wstring k = Lower(f);
            seen[k] = true;
            auto it = clips_.find(k);
            uint64_t size; int64_t mt;
            if (!FileStat(f, &size, &mt)) continue;
            if (it == clips_.end()) {
                ClipInfo c; c.path = f; IsMediaFile(f, &c.shot); c.game = GameFromName(c.Name()); c.size = size; c.mtime = mt; c.opened = NowFt();
                clips_[k] = c; todo_.push_back(f); dirty_ = true;
            } else if (it->second.size != size || it->second.mtime != mt) {   // edited/replaced outside TAO
                it->second.size = size; it->second.mtime = mt; it->second.probed = false; todo_.push_back(f); dirty_ = true;
            } else if (!it->second.probed || ThumbPath(f).empty()) todo_.push_back(f);
        }
        for (auto it = clips_.begin(); it != clips_.end();) {
            uint64_t size; int64_t mt;
            bool gone = !seen.count(it->first) && (!it->second.external || !FileStat(it->second.path, &size, &mt));
            if (gone) { it = clips_.erase(it); dirty_ = true; } else ++it;
        }
        scanning_ = false;
        version++;
        cv_.notify_one();
    }).detach();
}

void Library::Queue(const std::wstring& path) { todo_.push_back(path); cv_.notify_one(); }

void Library::Add(const std::wstring& path, const std::wstring& game, const std::vector<double>& marks) {
    std::lock_guard<std::mutex> l(m_);
    ClipInfo c; c.path = path; IsMediaFile(path, &c.shot); c.game = game; c.marks = marks;
    FileStat(path, &c.size, &c.mtime);
    c.opened = NowFt();
    clips_[Lower(path)] = c;
    dirty_ = true; version++;
    Queue(path);
}

int Library::Import(const std::vector<std::wstring>& files) {
    std::lock_guard<std::mutex> l(m_);
    int n = 0;
    for (auto& f : files) {
        bool img; uint64_t size; int64_t mt;
        if (!IsMediaFile(f, &img) || !FileStat(f, &size, &mt) || clips_.count(Lower(f))) continue;
        ClipInfo c; c.path = f; c.shot = img; c.size = size; c.mtime = mt; c.opened = NowFt(); c.game = GameFromName(c.Name());
        c.external = _wcsnicmp(f.c_str(), clips_root.c_str(), clips_root.size()) != 0 && _wcsnicmp(f.c_str(), shots_root.c_str(), shots_root.size()) != 0;
        clips_[Lower(f)] = c; Queue(f); n++;
    }
    if (n) { dirty_ = true; version++; }
    return n;
}

std::vector<ClipInfo> Library::All() {
    std::lock_guard<std::mutex> l(m_);
    std::vector<ClipInfo> v; v.reserve(clips_.size());
    for (auto& [k, c] : clips_) v.push_back(c);
    return v;
}

std::vector<ClipInfo> Library::Recent(size_t n, bool shots) {
    auto v = All();
    v.erase(std::remove_if(v.begin(), v.end(), [&](auto& c) { return c.shot && !shots; }), v.end());
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.mtime > b.mtime; });
    if (v.size() > n) v.resize(n);
    return v;
}

bool Library::Get(const std::wstring& path, ClipInfo* out) {
    std::lock_guard<std::mutex> l(m_);
    auto it = clips_.find(Lower(path));
    if (it == clips_.end()) return false;
    *out = it->second;
    return true;
}

void Library::SetFav(const std::wstring& path, bool fav) {
    std::lock_guard<std::mutex> l(m_);
    if (auto it = clips_.find(Lower(path)); it != clips_.end()) { it->second.fav = fav; dirty_ = true; version++; }
}
void Library::SetTags(const std::wstring& path, const std::wstring& tags) {
    std::lock_guard<std::mutex> l(m_);
    if (auto it = clips_.find(Lower(path)); it != clips_.end()) { it->second.tags = tags; dirty_ = true; version++; }
}
void Library::SetMarks(const std::wstring& path, const std::vector<double>& marks) {
    std::lock_guard<std::mutex> l(m_);
    if (auto it = clips_.find(Lower(path)); it != clips_.end()) { it->second.marks = marks; dirty_ = true; version++; }
}
void Library::SetOpened(const std::wstring& path) {
    std::lock_guard<std::mutex> l(m_);
    if (auto it = clips_.find(Lower(path)); it != clips_.end()) { it->second.opened = NowFt(); dirty_ = true; }
}

std::wstring Library::ThumbPath(const std::wstring& path) {
    wchar_t n[32]; swprintf(n, 32, L"\\%016llx.v2.jpg", (unsigned long long)Fnv(Lower(path)));
    std::wstring t = thumbs_ + n;
    return GetFileAttributesW(t.c_str()) == INVALID_FILE_ATTRIBUTES ? L"" : t;
}

std::wstring Library::Rename(const std::wstring& path, const std::wstring& new_name) {
    if (!ValidName(new_name)) return L"";
    std::wstring dir = path.substr(0, path.find_last_of(L'\\')), np = dir + L"\\" + new_name + Ext(path);
    if (_wcsicmp(np.c_str(), path.c_str()) == 0) return path;
    std::wstring old_thumb = ThumbPath(path);
    if (!MoveFileW(path.c_str(), np.c_str())) return L"";
    std::lock_guard<std::mutex> l(m_);
    auto it = clips_.find(Lower(path));
    if (it != clips_.end()) { ClipInfo c = it->second; c.path = np; clips_.erase(it); clips_[Lower(np)] = c; }
    bool moved = false;
    if (!old_thumb.empty()) {
        wchar_t n[32]; swprintf(n, 32, L"\\%016llx.v2.jpg", (unsigned long long)Fnv(Lower(np)));
        moved = MoveFileExW(old_thumb.c_str(), (thumbs_ + n).c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    }
    // No thumbnail yet (renamed before the worker got to it; it looks the clip up by its old name and skips it) or it
    // couldn't move: make one for the new name.
    if (!moved) Queue(np);
    dirty_ = true; version++;
    return np;
}

int Library::Recycle(const std::vector<std::wstring>& paths) {
    if (paths.empty()) return 0;
    std::wstring list;
    for (auto& p : paths) { list += p; list.push_back(0); }
    list.push_back(0);
    SHFILEOPSTRUCTW op{}; op.wFunc = FO_DELETE; op.pFrom = list.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    SHFileOperationW(&op);
    std::lock_guard<std::mutex> l(m_);
    int n = 0;
    for (auto& p : paths)
        if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) {
            clips_.erase(Lower(p)); n++;
            std::wstring t = ThumbPath(p);
            if (!t.empty()) DeleteFileW(t.c_str());
        }
    dirty_ = true; version++;
    return n;
}

int Library::MoveTo(const std::vector<std::wstring>& paths, const std::wstring& folder) {
    if (!folder.empty() && !ValidName(folder)) return 0;
    std::wstring dir = clips_root + (folder.empty() ? L"" : L"\\" + folder);
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    int n = 0;
    for (auto& p : paths) {
        std::wstring name = p.substr(p.find_last_of(L'\\') + 1), np = dir + L"\\" + name;
        if (_wcsicmp(np.c_str(), p.c_str()) == 0) continue;
        // Taken: "Roblox 3 (2)". Common, as numbers start over in the main folder once its clips are moved out.
        size_t dot = std::min(name.find_last_of(L'.'), name.size());
        for (int k = 2; GetFileAttributesW(np.c_str()) != INVALID_FILE_ATTRIBUTES; k++) np = dir + L"\\" + name.substr(0, dot) + L" (" + std::to_wstring(k) + L")" + name.substr(dot);
        if (!MoveFileW(p.c_str(), np.c_str())) continue;
        std::wstring old_thumb = ThumbPath(p);
        std::lock_guard<std::mutex> l(m_);
        auto it = clips_.find(Lower(p));
        if (it != clips_.end()) { ClipInfo c = it->second; c.path = np; c.external = false; clips_.erase(it); clips_[Lower(np)] = c; }
        wchar_t t[32]; swprintf(t, 32, L"\\%016llx.v2.jpg", (unsigned long long)Fnv(Lower(np)));
        if (old_thumb.empty() || !MoveFileExW(old_thumb.c_str(), (thumbs_ + t).c_str(), MOVEFILE_REPLACE_EXISTING)) Queue(np);   // no picture yet: make one under the new name
        n++;
    }
    std::lock_guard<std::mutex> l(m_);
    dirty_ = true; version++;
    return n;
}

std::vector<std::wstring> Library::Folders() {
    std::vector<std::wstring> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((clips_root + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        std::wstring n = fd.cFileName;
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && n != L"." && n != L".." && !(fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)) out.push_back(n);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end());
    return out;
}

bool Library::CreateFolder(const std::wstring& name) {
    if (!ValidName(name)) return false;
    bool ok = CreateDirectoryW((clips_root + L"\\" + name).c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
    version++;
    return ok;
}

bool Library::FolderSafe(const std::wstring& name) { return SafeDir(clips_root + L"\\" + name); }

bool Library::SetFolderSafe(const std::wstring& name, bool on) {
    std::wstring m = clips_root + L"\\" + name + kSafeMark;
    if (on) {
        HANDLE h = CreateFileW(m.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_HIDDEN, nullptr);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    } else DeleteFileW(m.c_str());
    version++;
    return FolderSafe(name) == on;
}

uint64_t Library::TotalBytes(bool own) {
    std::lock_guard<std::mutex> l(m_);
    uint64_t t = 0;
    for (auto& [k, c] : clips_) if (!own || !c.external) t += c.size;
    return t;
}

// Auto-delete (Settings > Clips & storage). Only files in tone deaf's own folders: never imported ones, never those in a
// safe folder, and no favorites if that's set.
std::vector<ClipInfo> DueForDelete(std::vector<ClipInfo> v, const Settings& s, int64_t now) {
    if (!s.cleanup) return {};
    constexpr int64_t day = 864000000000LL;
    std::erase_if(v, [&](auto& c) { return c.external || !(Under(c.path, s.out_dir) || Under(c.path, s.shot_dir)); });
    uint64_t total = 0, limit = (uint64_t)s.cleanup_gb << 30;   // protected clips take up room too
    for (auto& c : v) total += c.size;
    std::map<std::wstring, bool> safe;
    std::erase_if(v, [&](auto& c) {
        if (c.fav && s.cleanup_keep_fav) return true;
        std::wstring f = c.Folder(s.out_dir);
        if (f.empty()) return false;
        auto [it, first] = safe.try_emplace(Lower(f), false);
        if (first) it->second = SafeDir(s.out_dir + L"\\" + f);
        return it->second;
    });
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.mtime < b.mtime; });
    std::vector<ClipInfo> due;
    // The time rules first: what they delete makes room, so the cap has less to do. The cap leaves the last day's clips
    // alone: with favorites and safe folders filling it, every new clip would be gone as soon as it's saved.
    for (int cap = 0; cap < 2; cap++)
        for (auto& c : v) {
            bool old = (s.cleanup_days > 0 && now - c.mtime > s.cleanup_days * day) ||
                       (s.cleanup_unopened > 0 && now - std::max(c.opened, c.mtime) > s.cleanup_unopened * day);
            if (cap ? old || s.cleanup_gb <= 0 || total <= limit || now - c.mtime <= day : !old) continue;
            due.push_back(c); total -= c.size;
        }
    return due;
}

std::vector<ClipInfo> Library::Due(const Settings& s) { return DueForDelete(All(), s, NowFt()); }

// Permanent (the Recycle Bin wouldn't free the space the rules are there to free).
int Library::Cleanup(const Settings& s) {
    if (suspended) return 0;   // the window process has the library: what's here may miss a star or that a clip was just opened
    int n = 0;
    for (auto& c : Due(s)) {
        if (!DeleteFileW(c.path.c_str())) continue;   // open somewhere: next time
        Log("cleanup: deleted %ls", c.path.c_str());
        std::wstring t = ThumbPath(c.path);
        if (!t.empty()) DeleteFileW(t.c_str());
        std::lock_guard<std::mutex> l(m_);
        clips_.erase(Lower(c.path)); dirty_ = true; n++;
    }
    if (n) version++;
    return n;
}

void Library::Probe(ClipInfo& c) {
    FileStat(c.path, &c.size, &c.mtime);
    c.hash = HashHead(c.path);
    if (c.shot) {
        ComPtr<IWICImagingFactory> f; ComPtr<IWICBitmapDecoder> d; ComPtr<IWICBitmapFrameDecode> fr;
        UINT w = 0, h = 0;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) &&
            SUCCEEDED(f->CreateDecoderFromFilename(c.path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &d)) &&
            SUCCEEDED(d->GetFrame(0, &fr)))
            fr->GetSize(&w, &h);
        c.width = (int)w; c.height = (int)h;
    } else {
        ComPtr<IMFSourceReader> r;
        if (SUCCEEDED(MFCreateSourceReaderFromURL(c.path.c_str(), nullptr, &r))) {
            PROPVARIANT pv; PropVariantInit(&pv);
            if (SUCCEEDED(r->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &pv))) c.duration = pv.uhVal.QuadPart / 1e7;
            PropVariantClear(&pv);
            ComPtr<IMFMediaType> t;
            if (SUCCEEDED(r->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &t))) {
                UINT32 w = 0, h = 0, n = 0, d = 1;
                MFGetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, &w, &h);
                MFGetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, &n, &d);
                c.width = (int)w; c.height = (int)h; c.fps = d ? (float)n / d : 0;
            }
        }
    }
    c.probed = true;
}

void Library::MakeThumb(const ClipInfo& c) {
    wchar_t n[32]; swprintf(n, 32, L"\\%016llx.v2.jpg", (unsigned long long)Fnv(Lower(c.path)));
    std::wstring out = thumbs_ + n;
    if (c.shot) {
        ComPtr<IWICImagingFactory> f; ComPtr<IWICBitmapDecoder> d; ComPtr<IWICBitmapFrameDecode> fr; ComPtr<IWICFormatConverter> cv;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) ||
            FAILED(f->CreateDecoderFromFilename(c.path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &d)) ||
            FAILED(d->GetFrame(0, &fr)) || FAILED(f->CreateFormatConverter(&cv)) ||
            FAILED(cv->Initialize(fr.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
            return;
        UINT w, h; cv->GetSize(&w, &h);
        std::vector<uint8_t> px((size_t)w * h * 4);
        if (SUCCEEDED(cv->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data()))) SaveImage(out, px.data(), w, h, w * 4, true, 400);
        return;
    }
    ComPtr<IMFAttributes> a; MFCreateAttributes(&a, 1);
    a->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);   // Windows converts to RGB for us
    ComPtr<IMFSourceReader> r;
    if (FAILED(MFCreateSourceReaderFromURL(c.path.c_str(), a.Get(), &r))) return;
    r->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
    r->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
    ComPtr<IMFMediaType> t; MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    if (FAILED(r->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, t.Get()))) return;
    ComPtr<IMFMediaType> cur; r->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur);
    UINT32 w = 0, h = 0; MFGetAttributeSize(cur.Get(), MF_MT_FRAME_SIZE, &w, &h);
    if (!w || !h) return;
    PROPVARIANT pos; PropVariantInit(&pos); pos.vt = VT_I8;
    pos.hVal.QuadPart = (LONGLONG)(std::min(1.0, c.duration * 0.3) * 1e7);
    r->SetCurrentPosition(GUID_NULL, pos);
    for (int tries = 0; tries < 30; tries++) {
        DWORD idx, fl; LONGLONG ts; ComPtr<IMFSample> s;
        if (FAILED(r->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &idx, &fl, &ts, &s)) || (fl & MF_SOURCE_READERF_ENDOFSTREAM)) return;
        if (!s) continue;
        ComPtr<IMFMediaBuffer> b; s->ConvertToContiguousBuffer(&b);
        ComPtr<IMF2DBuffer> b2; BYTE* line0 = nullptr; LONG pitch = 0;
        if (b && SUCCEEDED(b.As(&b2)) && SUCCEEDED(b2->Lock2D(&line0, &pitch))) {
            std::vector<uint8_t> px((size_t)w * h * 4);
            for (UINT32 y = 0; y < h; y++) memcpy(&px[(size_t)y * w * 4], line0 + (LONG)y * pitch, (size_t)w * 4);
            b2->Unlock2D();
            SaveImage(out, px.data(), w, h, w * 4, true, 400);
        } else if (b) {
            BYTE* d; DWORD len;
            if (SUCCEEDED(b->Lock(&d, nullptr, &len)) && len >= w * h * 4) { SaveImage(out, d, w, h, w * 4, true, 400); }
            b->Unlock();
        }
        return;
    }
}

void Library::Worker() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    for (;;) {
        std::wstring path;
        {
            std::unique_lock<std::mutex> l(m_);
            cv_.wait_for(l, std::chrono::seconds(5), [&] { return !todo_.empty(); });
            if (!media) todo_.clear();   // recorder process: probing/thumbnails happen in the window process
            if (dirty_ && todo_.empty()) { l.unlock(); Flush(); continue; }
            if (todo_.empty()) continue;
            if (gaming && !MainWindowOpen()) { l.unlock(); Sleep(2000); continue; }  // a game is running: wait
            path = todo_.front(); todo_.pop_front();
        }
        ClipInfo c;
        if (!Get(path, &c)) continue;
        bool fresh = !c.probed;   // a new or changed file: it gets its own picture, even when it took a deleted clip's name
        if (fresh) Probe(c);
        if (fresh || ThumbPath(path).empty()) MakeThumb(c);
        {
            std::lock_guard<std::mutex> l(m_);
            auto it = clips_.find(Lower(path));
            if (it == clips_.end()) continue;
            c.fav = it->second.fav; c.tags = it->second.tags; c.marks = it->second.marks; c.opened = it->second.opened; c.game = it->second.game.empty() ? c.game : it->second.game;
            c.dup_of.clear();
            for (auto& [k, o] : clips_) if (k != it->first && o.hash && o.hash == c.hash && o.size == c.size) { c.dup_of = o.path; break; }
            it->second = c;
            dirty_ = true;
        }
        version++;
        if (AppReady()) TheApp().RunOnMain([path, fresh] { if (fresh) MainWindowThumbChanged(path); MainWindowRefresh(); });
    }
}
