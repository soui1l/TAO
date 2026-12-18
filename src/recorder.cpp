// File recording: taps the encoded packets that also feed the replay rings and writes them to a fragmented MP4 on
// its own thread (disk writes never touch the capture/encode threads). Fragmented MP4 means the file is playable up
// to the last ~second even if TAO or Windows crashes mid-recording; startup recovery renames such leftovers.
#include "app.h"

namespace {
HRESULT WriteOne(IMFSinkWriter* w, DWORD stream, const Packet& p, int64_t t) {
    ComPtr<IMFMediaBuffer> b; HR(MFCreateMemoryBuffer((DWORD)p.data.size(), &b));
    BYTE* d; HR(b->Lock(&d, nullptr, nullptr)); memcpy(d, p.data.data(), p.data.size()); b->Unlock();
    b->SetCurrentLength((DWORD)p.data.size());
    ComPtr<IMFSample> s; HR(MFCreateSample(&s)); s->AddBuffer(b.Get());
    s->SetSampleTime(t); s->SetSampleDuration(p.dur);
    if (p.key) s->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
    return w->WriteSample(stream, s.Get());
}
}  // namespace

HRESULT Recorder::Start(const std::wstring& path, Track& video, std::vector<Track*> audio, const std::vector<std::wstring>&) {
    if (active_) return S_FALSE;
    { std::lock_guard<std::mutex> l(video.type_m); if (!video.type) return MF_E_NOT_INITIALIZED; }
    tracks_ = {&video};
    for (Track* t : audio) { std::lock_guard<std::mutex> l(t->type_m); if (t->type) tracks_.push_back(t); }
    path_ = path; part_ = path + L".part";
    q_.clear(); bytes_ = 0;
    started_ = resume_wait_ = false; base_ = offset_ = pause_at_ = last_pts_ = 0;
    paused_ = false; stop_ = false; cancel_ = false;
    wall_start_ = Now100ns(); paused_total_ = 0;
    active_ = true;
    th_ = std::thread([this] { Writer(); });
    for (size_t i = 0; i < tracks_.size(); i++) {
        std::lock_guard<std::mutex> l(tracks_[i]->tap_m);
        tracks_[i]->tap = [this, i](const PacketPtr& p) { Tap((int)i, p); };
    }
    if (want_keyframe) want_keyframe();
    return S_OK;
}

void Recorder::Tap(int stream, const PacketPtr& p) {
    std::lock_guard<std::mutex> l(m_);
    if (stop_ || paused_) return;
    bool video_key = stream == 0 && p->key;
    if (!started_) { if (!video_key) return; started_ = true; base_ = p->pts; }          // files start on a keyframe
    if (resume_wait_) { if (!video_key) return; resume_wait_ = false; offset_ += p->pts - pause_at_; }  // close the paused gap
    int64_t t = p->pts - base_ - offset_;
    if (t < 0) return;                       // audio that predates the first video frame
    if (stream == 0) last_pts_ = p->pts + p->dur;
    q_.push_back({stream, p, t});
    cv_.notify_one();
}

void Recorder::Writer() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    // Fragmented MP4 first (crash-safe). Windows' fragmented writer accepts H.264 but refuses HEVC/AV1 streams;
    // those get a regular MP4 (complete when the recording stops normally).
    ComPtr<IMFSinkWriter> w;
    std::vector<DWORD> ids(tracks_.size());
    HRESULT hr = E_FAIL;
    for (const GUID* container : {&MFTranscodeContainerType_FMPEG4, &MFTranscodeContainerType_MPEG4}) {
        w.Reset();
        ComPtr<IMFAttributes> a; MFCreateAttributes(&a, 2);
        a->SetGUID(MF_TRANSCODE_CONTAINERTYPE, *container);
        a->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
        DeleteFileW(part_.c_str());
        hr = MFCreateSinkWriterFromURL(part_.c_str(), nullptr, a.Get(), &w);
        for (size_t i = 0; SUCCEEDED(hr) && i < tracks_.size(); i++) {
            ComPtr<IMFMediaType> t; { std::lock_guard<std::mutex> l(tracks_[i]->type_m); t = tracks_[i]->type; }
            hr = w->AddStream(t.Get(), &ids[i]);
            if (SUCCEEDED(hr)) hr = w->SetInputMediaType(ids[i], t.Get(), nullptr);
        }
        if (SUCCEEDED(hr)) hr = w->BeginWriting();
        if (SUCCEEDED(hr)) { crash_safe_ = container == &MFTranscodeContainerType_FMPEG4; break; }
    }
    if (FAILED(hr)) Log("recorder: cannot open %ls (0x%08lx)", part_.c_str(), (unsigned long)hr);
    else if (!crash_safe_) Log("recorder: regular MP4 (this codec can't use the crash-safe fragmented format)");
    std::vector<int64_t> last(tracks_.size(), -1);
    for (;;) {
        Item it;
        {
            std::unique_lock<std::mutex> l(m_);
            cv_.wait_for(l, std::chrono::milliseconds(200), [&] { return !q_.empty() || stop_; });
            if (q_.empty()) { if (stop_) break; continue; }
            it = q_.front(); q_.pop_front();
        }
        int64_t t = it.t;
        if (FAILED(hr) || cancel_) continue;
        if (t <= last[it.stream]) continue;  // keep every stream strictly increasing (resume overlap)
        last[it.stream] = t;
        HRESULT wr = WriteOne(w.Get(), ids[it.stream], *it.p, t);
        if (SUCCEEDED(wr)) bytes_ += it.p->data.size();
        else { Log("recorder: write failed 0x%08lx (disk full?)", (unsigned long)wr); hr = wr; }
    }
    bool have_data = SUCCEEDED(hr) && bytes_ > 0;
    if (w && SUCCEEDED(hr) && have_data && !cancel_) hr = w->Finalize();
    w.Reset();
    if (cancel_ || !have_data) DeleteFileW(part_.c_str());
    else if (!MoveFileExW(part_.c_str(), path_.c_str(), MOVEFILE_REPLACE_EXISTING)) Log("recorder: rename failed %lu", GetLastError());
    Log("recorder: %ls %ls (%llu bytes, 0x%08lx)", cancel_ ? L"cancelled" : L"saved", path_.c_str(), (unsigned long long)bytes_.load(), (unsigned long)hr);
    CoUninitialize();
}

void Recorder::Stop(bool cancel) {
    if (!active_) return;
    for (Track* t : tracks_) { std::lock_guard<std::mutex> l(t->tap_m); t->tap = nullptr; }
    { std::lock_guard<std::mutex> l(m_); cancel_ = cancel; stop_ = true; }
    cv_.notify_one();
    if (th_.joinable()) th_.join();
    active_ = false; paused_ = false;
}

void Recorder::Pause() {
    std::lock_guard<std::mutex> l(m_);
    if (!active_ || paused_) return;
    paused_ = true; pause_at_ = last_pts_; pause_wall_ = Now100ns();
}

void Recorder::Resume() {
    {
        std::lock_guard<std::mutex> l(m_);
        if (!active_ || !paused_) return;
        paused_ = false; resume_wait_ = started_; paused_total_ += Now100ns() - pause_wall_;
    }
    if (want_keyframe) want_keyframe();
}

double Recorder::Seconds() const {
    if (remote) return mirror.secs;
    if (!active_) return 0;
    int64_t now = Now100ns(), p = paused_total_ + (paused_ ? now - pause_wall_ : 0);
    return (now - wall_start_ - p) / 1e7;
}

// Startup: a recording interrupted by a crash or power loss is a playable fragmented MP4 named *.mp4.part.
int RecoverRecordings(const std::wstring& dir) {
    int n = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*.mp4.part").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        std::wstring part = dir + L"\\" + fd.cFileName, mp4 = part.substr(0, part.size() - 5);
        std::wstring dst = mp4.substr(0, mp4.size() - 4) + L" (recovered).mp4";
        if (fd.nFileSizeLow == 0 && fd.nFileSizeHigh == 0) { DeleteFileW(part.c_str()); continue; }
        if (!MoveFileExW(part.c_str(), dst.c_str(), 0)) continue;
        double secs = 0; int frames = 0, tracks = 0;
        if (SUCCEEDED(ProbeClip(dst, &secs, &frames, &tracks)) && frames > 0) { n++; Log("recovered interrupted recording -> %ls (%.0f s)", dst.c_str(), secs); }
        else { MoveFileExW(dst.c_str(), part.c_str(), 0); Log("interrupted recording %ls isn't playable; left as is", part.c_str()); }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return n;
}
