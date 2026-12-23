// Local clip library: every clip/screenshot in the clips and screenshot folders (plus imported files, by reference:
// nothing is copied). Metadata lives in library.db next to TAO.exe (a small text table: fast to load, survives
// edits by hand, no database engine to ship); thumbnails are cached JPEGs in cache\thumbs.
#pragma once
#include "common.h"
#include <map>

struct ClipInfo {
    std::wstring path, game, tags, dup_of;   // dup_of: path of an identical file already in the library
    bool fav = false, shot = false, external = false;
    uint64_t size = 0, hash = 0;            // hash: first 64 KB, for duplicate detection
    int64_t mtime = 0;                       // FILETIME (100 ns since 1601)
    int64_t opened = 0;                      // FILETIME: last played/edited/opened here; until then, when it joined the library
    double duration = 0;
    int width = 0, height = 0;
    float fps = 0;
    std::vector<double> marks;               // bookmarks, seconds into the clip
    bool probed = false;
    std::wstring Name() const;               // file name without folder/extension
    std::wstring Folder(const std::wstring& root) const;  // sub-folder under the clips folder, "" = top level
};

class Library {
public:
    static Library& Get();
    void Open(const std::wstring& exe_dir, const Settings& s);
    void SetRoots(const std::wstring& clips, const std::wstring& shots);
    void Rescan();                                             // background: find new/removed files
    void Add(const std::wstring& path, const std::wstring& game, const std::vector<double>& marks);
    int Import(const std::vector<std::wstring>& files);        // by reference; returns how many were new
    std::vector<ClipInfo> All();                               // snapshot
    std::vector<ClipInfo> Recent(size_t n, bool shots);
    bool Get(const std::wstring& path, ClipInfo* out);
    void SetFav(const std::wstring& path, bool fav);
    void SetTags(const std::wstring& path, const std::wstring& tags);
    void SetMarks(const std::wstring& path, const std::vector<double>& marks);
    void SetOpened(const std::wstring& path);                  // it was just played, edited or opened
    std::wstring Rename(const std::wstring& path, const std::wstring& new_name);   // returns the new path, "" on failure
    int Recycle(const std::vector<std::wstring>& paths);                          // to the Recycle Bin
    int MoveTo(const std::vector<std::wstring>& paths, const std::wstring& folder); // sub-folder of the clips folder
    std::vector<std::wstring> Folders();
    bool CreateFolder(const std::wstring& name);
    bool FolderSafe(const std::wstring& name);                 // auto-delete never touches the clips in it
    bool SetFolderSafe(const std::wstring& name, bool on);
    std::wstring ThumbPath(const std::wstring& path);         // cached JPEG ("" until made)
    uint64_t TotalBytes(bool own = false);                    // own: without imported files (they aren't in tone deaf's folders)
    std::vector<ClipInfo> Due(const Settings& s);             // what the auto-delete rules would delete right now
    int Cleanup(const Settings& s);                           // deletes them; returns how many
    void Flush();
    std::atomic<int> version{0};                              // bumps on every change (the UI redraws)
    std::atomic<bool> gaming{false};                          // a game is running: background work waits
    std::atomic<bool> suspended{false};                       // the window process owns library.db right now: don't write it
    bool media = true;                                        // probe files / make thumbnails (off in the recorder: no decoders there)
    void Reload();                                            // re-read library.db (after the window process changed it)
    std::wstring clips_root, shots_root;
private:
    void Worker();
    void Probe(ClipInfo& c);
    void MakeThumb(const ClipInfo& c);
    void Load();
    void Queue(const std::wstring& path);
    std::wstring db_, thumbs_;
    std::mutex m_;
    std::map<std::wstring, ClipInfo> clips_;  // key: lower-case path
    std::deque<std::wstring> todo_;
    std::condition_variable cv_;
    std::thread th_;
    bool dirty_ = false, scanning_ = false;
};

bool IsMediaFile(const std::wstring& path, bool* image);
std::vector<ClipInfo> DueForDelete(std::vector<ClipInfo> clips, const Settings& s, int64_t now);   // the auto-delete rules themselves
