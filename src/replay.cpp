// Replay ring + clip writer. Saving copies already-compressed packets into an MP4: no re-encode, no GPU work,
// so pressing the hotkey costs a few ms of CPU and the clip is bit-identical to what was encoded.
#include "common.h"
#include <algorithm>

static const int64_t g_qpc_freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f.QuadPart; }();
static const int64_t g_qpc0 = [] { LARGE_INTEGER c; QueryPerformanceCounter(&c); return c.QuadPart; }();

int64_t Now100ns() {
    LARGE_INTEGER c; QueryPerformanceCounter(&c);
    int64_t d = c.QuadPart - g_qpc0;
    return d / g_qpc_freq * 10000000 + d % g_qpc_freq * 10000000 / g_qpc_freq;
}
int64_t QpcTo100ns(int64_t abs100) {
    int64_t base = g_qpc0 / g_qpc_freq * 10000000 + g_qpc0 % g_qpc_freq * 10000000 / g_qpc_freq;
    return abs100 - base;
}

void Ring::Push(PacketPtr p, int64_t window) {
    std::lock_guard<std::mutex> l(m_);
    bytes_ += p->data.size();
    int64_t limit = p->pts - window;
    q_.push_back(std::move(p));
    // Drop the oldest GOP while the next keyframe is already older than the window: start always lands on a keyframe.
    for (;;) {
        size_t k = 1;
        while (k < q_.size() && !q_[k]->key) k++;
        if (k >= q_.size() || q_[k]->pts > limit) break;
        for (size_t i = 0; i < k; i++) { bytes_ -= q_.front()->data.size(); q_.pop_front(); }
    }
}
std::vector<PacketPtr> Ring::Snapshot() { std::lock_guard<std::mutex> l(m_); return {q_.begin(), q_.end()}; }
size_t Ring::Bytes() { std::lock_guard<std::mutex> l(m_); return bytes_; }

namespace {
HRESULT WritePacket(IMFSinkWriter* w, DWORD stream, const Packet& p, int64_t base) {
    ComPtr<IMFMediaBuffer> b; HR(MFCreateMemoryBuffer((DWORD)p.data.size(), &b));
    BYTE* d; HR(b->Lock(&d, nullptr, nullptr)); memcpy(d, p.data.data(), p.data.size()); b->Unlock();
    b->SetCurrentLength((DWORD)p.data.size());
    ComPtr<IMFSample> s; HR(MFCreateSample(&s)); s->AddBuffer(b.Get());
    s->SetSampleTime(p.pts - base); s->SetSampleDuration(p.dur);
    if (p.key) s->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
    return w->WriteSample(stream, s.Get());
}
}  // namespace

HRESULT SaveClip(const std::wstring& path, Track& video, std::vector<Track*> audio, int seconds, int64_t* base_out) {
    std::vector<PacketPtr> v = video.ring.Snapshot();
    ComPtr<IMFMediaType> vt;
    { std::lock_guard<std::mutex> l(video.type_m); vt = video.type; }
    UINT32 hdr = 0;
    if (v.empty() || !vt || FAILED(vt->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &hdr))) { Log("save: nothing recorded yet"); return MF_E_NOT_INITIALIZED; }
    // Start at the last keyframe at/before (newest - seconds).
    int64_t target = v.back()->pts - (int64_t)seconds * 10000000;
    size_t start = 0;
    for (size_t i = 0; i < v.size(); i++) if (v[i]->key && v[i]->pts <= target) start = i;
    while (start < v.size() && !v[start]->key) start++;
    if (start >= v.size()) return MF_E_NOT_INITIALIZED;
    const int64_t base = v[start]->pts;
    if (base_out) *base_out = base;

    std::wstring part = path + L".part";
    ComPtr<IMFAttributes> a; HR(MFCreateAttributes(&a, 2));
    a->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
    a->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
    ComPtr<IMFSinkWriter> w;
    HR(MFCreateSinkWriterFromURL(part.c_str(), nullptr, a.Get(), &w));
    struct Cursor { std::vector<PacketPtr> pk; size_t i; DWORD stream; };
    std::vector<Cursor> cur;
    DWORD vs; HR(w->AddStream(vt.Get(), &vs)); HR(w->SetInputMediaType(vs, vt.Get(), nullptr));
    cur.push_back({std::move(v), start, vs});
    for (Track* t : audio) {
        ComPtr<IMFMediaType> at;
        { std::lock_guard<std::mutex> l(t->type_m); at = t->type; }
        if (!at) continue;
        std::vector<PacketPtr> ap = t->ring.Snapshot();
        size_t i = 0;
        while (i < ap.size() && ap[i]->pts < base) i++;
        if (i >= ap.size()) continue;
        DWORD as; HR(w->AddStream(at.Get(), &as)); HR(w->SetInputMediaType(as, at.Get(), nullptr));
        cur.push_back({std::move(ap), i, as});
    }
    HR(w->BeginWriting());
    // Interleave by timestamp so the file streams/seeks well.
    for (;;) {
        Cursor* best = nullptr;
        for (auto& c : cur) if (c.i < c.pk.size() && (!best || c.pk[c.i]->pts < best->pk[best->i]->pts)) best = &c;
        if (!best) break;
        HR(WritePacket(w.Get(), best->stream, *best->pk[best->i++], base));
    }
    HR(w->Finalize());
    w.Reset();
    if (!MoveFileExW(part.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return HRESULT_FROM_WIN32(GetLastError());
    return S_OK;
}

// Reads a clip back with Windows' own demuxer: used by --selftest to prove the file is valid.
HRESULT ProbeClip(const std::wstring& path, double* seconds, int* video_frames, int* audio_streams) {
    ComPtr<IMFSourceReader> r;
    HR(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &r));
    PROPVARIANT pv; PropVariantInit(&pv);
    HR(r->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &pv));
    *seconds = pv.uhVal.QuadPart / 1e7; PropVariantClear(&pv);
    *audio_streams = 0;
    for (DWORD i = 0;; i++) {
        ComPtr<IMFMediaType> t;
        if (FAILED(r->GetNativeMediaType(i, 0, &t))) break;
        GUID major; t->GetGUID(MF_MT_MAJOR_TYPE, &major);
        if (major == MFMediaType_Audio) (*audio_streams)++;
    }
    r->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
    r->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
    *video_frames = 0;
    for (;;) {
        DWORD idx, flags; LONGLONG ts; ComPtr<IMFSample> s;
        HR(r->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &idx, &flags, &ts, &s));
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (s) (*video_frames)++;
    }
    return S_OK;
}
