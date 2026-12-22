// Editor engine (see editor.h).
#include "editor.h"
#include "app.h"
#include "library.h"
#include <d2d1effects.h>
#include <codecapi.h>
#include <dxgi1_3.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <shlobj.h>
#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <map>

namespace {
constexpr int kRate = 48000;

// Same GPU as the TAO window's device: decoding there doesn't load a second graphics driver.
HMONITOR WindowMonitor() { return MonitorFromWindow(FindWindowW(L"TAO.window", nullptr), MONITOR_DEFAULTTOPRIMARY); }

std::wstring Lower(std::wstring s) { for (auto& c : s) c = towlower(c); return s; }

// The graphics driver keeps the memory of what a device no longer uses for the next time: 60-90 MB after a clip, more with
// every clip, and on integrated graphics that is ordinary RAM. This hands it back.
static void GiveBack(ID3D11Device* d) {
    ComPtr<ID3D11DeviceContext> c; ComPtr<IDXGIDevice3> x;
    if (!d || FAILED(d->QueryInterface(IID_PPV_ARGS(&x)))) return;
    d->GetImmediateContext(&c); c->Flush(); x->Trim();
}

// ------------------------------------------------------------ video reader: one source file -> BGRA frames
// Hardware decoding through a D3D11 device manager; Windows' video processor converts to RGB32 (and scales when
// asked). Frames are copied to CPU memory (preview upload / export upload), which keeps threading simple.
// One decode device for every reader in the process (editor, clip preview, export): each own device cost tens of MB.
// Kept for the life of the window process (which ends when the window closes).
static void DecodeDevice(ComPtr<ID3D11Device>* dev, ComPtr<IMFDXGIDeviceManager>* mgr) {
    static std::mutex m;
    static ID3D11Device* d = nullptr;
    static IMFDXGIDeviceManager* g = nullptr;
    std::lock_guard<std::mutex> l(m);
    if (!d && SUCCEEDED(CreateDeviceFor(WindowMonitor(), D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, &d, nullptr))) {
        ComPtr<ID3D10Multithread> mt; if (SUCCEEDED(d->QueryInterface(IID_PPV_ARGS(&mt)))) mt->SetMultithreadProtected(TRUE);
        UINT tok; if (SUCCEEDED(MFCreateDXGIDeviceManager(&tok, &g))) g->ResetDevice(d, tok);
    }
    *dev = d; *mgr = g;
}

// Are the clip's frames stored in the order they are shown? tone deaf's own always are; other apps' often aren't (B-frames).
// Looks at the first 120 packets, a few ms, nothing is decoded.
static bool InOrder(const std::wstring& path) {
    const DWORD v = MF_SOURCE_READER_FIRST_VIDEO_STREAM;
    ComPtr<IMFSourceReader> r;
    if (FAILED(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &r))) return false;
    r->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE); r->SetStreamSelection(v, TRUE);
    LONGLONG last = -1;
    for (int n = 0; n < 120; n++) {
        DWORD idx, fl; LONGLONG ts; ComPtr<IMFSample> s;
        if (FAILED(r->ReadSample(v, 0, &idx, &fl, &ts, &s))) return false;
        if (fl & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (!s) continue;
        if (ts < last) return false;
        last = ts;
    }
    return last >= 0;
}

// A video's size as it is shown: phones store upright videos lying down, and Windows turns the frames when it decodes them.
static void ShownSize(IMFMediaType* t, UINT32* w, UINT32* h) {
    MFGetAttributeSize(t, MF_MT_FRAME_SIZE, w, h);
    if (MFGetAttributeUINT32(t, MF_MT_VIDEO_ROTATION, 0) % 180 == 90) std::swap(*w, *h);
}

class VReader {
public:
    ~VReader() { if (r_) { cur_smp_.Reset(); next_smp_.Reset(); r_.Reset(); GiveBack(dev_.Get()); } }
    bool Open(const std::wstring& path, int want_w) {
        path_ = path;
        if (!dev_) DecodeDevice(&dev_, &mgr_);
        ComPtr<IMFAttributes> a; MFCreateAttributes(&a, 4);
        a->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
        a->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        if (InOrder(path)) a->SetUINT32(MF_LOW_LATENCY, TRUE);   // no spare frames for putting them in order: about 30 MB less at 1080p 90 fps
        if (mgr_) a->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, mgr_.Get());
        if (FAILED(MFCreateSourceReaderFromURL(path.c_str(), a.Get(), &r_))) {
            a->DeleteItem(MF_SOURCE_READER_D3D_MANAGER);   // some drivers: fall back to software decode
            if (FAILED(MFCreateSourceReaderFromURL(path.c_str(), a.Get(), &r_))) return false;
        }
        r_->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
        r_->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
        ComPtr<IMFMediaType> nt;
        if (FAILED(r_->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &nt))) return false;
        UINT32 w = 0, h = 0, fn = 60, fd = 1;
        ShownSize(nt.Get(), &w, &h);
        MFGetAttributeRatio(nt.Get(), MF_MT_FRAME_RATE, &fn, &fd);
        fps_ = fd ? (double)fn / fd : 60;
        src_w_ = (int)w; src_h_ = (int)h;
        int ow = (int)w, oh = (int)h;
        if (want_w > 0 && want_w < ow) { oh = (int)((int64_t)h * want_w / w) & ~1; ow = want_w & ~1; }
        ComPtr<IMFMediaType> t; MFCreateMediaType(&t);
        t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        MFSetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, ow, oh);
        if (FAILED(r_->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, t.Get()))) {
            MFSetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, w, h);   // scaling not offered: native size, scaled when drawn
            if (FAILED(r_->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, t.Get()))) return false;
            ow = (int)w; oh = (int)h;
        }
        w_ = ow; h_ = oh;
        cur_pts_ = -1; next_pts_ = -1; eos_ = false;
        return true;
    }
    // Frame shown at source time s (seconds). Decodes forward; seeks if s jumped back or far ahead.
    bool At(double s, std::vector<uint8_t>* out) {
        if (!r_) return false;
        pos_ = -1; going_ = false;   // (the filmstrip has to find its place again)
        double fdur = 1.0 / fps_;
        if (cur_pts_ < 0 || s < cur_pts_ - fdur * 0.5 || s > cur_pts_ + 1.5) Seek(s);
        while (!eos_) {
            if (next_pts_ < 0 && !ReadOne()) break;
            if (next_pts_ > s + fdur * 0.5) break;           // next frame is in the future: keep the current one
            cur_smp_ = std::move(next_smp_); cur_pts_ = next_pts_; next_pts_ = -1;
        }
        if (cur_pts_ < 0 && next_pts_ >= 0) { cur_smp_ = std::move(next_smp_); cur_pts_ = next_pts_; next_pts_ = -1; }
        if (cur_smp_) Fetch(cur_smp_, &cur_);            // only the frame that is shown (a 90 fps clip has 30 a second that aren't)
        if (cur_.empty()) return false;
        *out = cur_;
        return true;
    }
    // For the filmstrip: works toward a frame at most `off` seconds before s (or just after it), a few frames a call, so the
    // player can answer a click in between. 1: got it, 0: call again, -1: there is none. A seek starts at the key frame before
    // s; in a clip with few of those (an export) that would go over the same stretch every time, so then it reads on instead.
    int Near(double s, double off, std::vector<uint8_t>* out) {
        if (!r_) return -1;
        bool seek = !going_ && (pos_ < 0 || s < pos_ || hop_);
        if (seek) Seek(s);
        going_ = true;
        for (int n = 0; n < 10; n++) {
            if (!ReadOne()) { going_ = false; return -1; }
            if (seek && n == 0) hop_ = next_pts_ > pos_ || s - next_pts_ < 2;
            pos_ = next_pts_;
            if (pos_ >= s - off) { going_ = false; next_pts_ = -1; return Fetch(next_smp_, out) ? 1 : -1; }
        }
        return 0;
    }
    int W() const { return w_; }
    int H() const { return h_; }
    int SrcW() const { return src_w_; }
    int SrcH() const { return src_h_; }
    double Fps() const { return fps_; }
private:
    void Seek(double s) {
        PROPVARIANT pv; PropVariantInit(&pv); pv.vt = VT_I8; pv.hVal.QuadPart = (LONGLONG)(std::max(0.0, s) * 1e7);
        r_->SetCurrentPosition(GUID_NULL, pv);
        cur_.clear(); cur_smp_.Reset(); next_smp_.Reset(); cur_pts_ = -1; next_pts_ = -1; eos_ = false;
    }
    bool ReadOne() {   // decodes the next frame; its picture stays on the graphics card until Fetch
        for (int tries = 0; tries < 64; tries++) {
            DWORD idx, fl; LONGLONG ts; ComPtr<IMFSample> smp;
            if (FAILED(r_->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &idx, &fl, &ts, &smp))) { eos_ = true; return false; }
            if (fl & MF_SOURCE_READERF_ENDOFSTREAM) { eos_ = true; return false; }
            if (fl & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
                if (cur_smp_) Fetch(cur_smp_, &cur_);   // still the old size
                ComPtr<IMFMediaType> ct; r_->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &ct);
                UINT32 w, h; if (ct && SUCCEEDED(MFGetAttributeSize(ct.Get(), MF_MT_FRAME_SIZE, &w, &h))) { w_ = (int)w; h_ = (int)h; }
            }
            if (!smp) continue;
            ComPtr<IMFMediaBuffer> b; BYTE* d; DWORD len;   // now and then wait for the graphics card, or frames pile up in memory (+80 MB)
            if (++unfetched_ % 4 == 0 && SUCCEEDED(smp->GetBufferByIndex(0, &b)) && SUCCEEDED(b->Lock(&d, nullptr, &len))) b->Unlock();
            next_smp_ = std::move(smp); next_pts_ = ts / 1e7;
            return true;
        }
        return false;
    }
    bool Fetch(ComPtr<IMFSample>& smp, std::vector<uint8_t>* px) {   // copies a decoded frame's picture to memory and lets go of it
        ComPtr<IMFMediaBuffer> b; smp->ConvertToContiguousBuffer(&b); smp.Reset();
        unfetched_ = 0;
        if (!b) return false;
        px->resize((size_t)w_ * h_ * 4);
        ComPtr<IMF2DBuffer> b2; BYTE* line = nullptr; LONG pitch = 0;
        if (SUCCEEDED(b.As(&b2)) && SUCCEEDED(b2->Lock2D(&line, &pitch))) {
            for (int y = 0; y < h_; y++) memcpy(&(*px)[(size_t)y * w_ * 4], line + (LONG)y * pitch, (size_t)w_ * 4);
            b2->Unlock2D();
        } else {
            BYTE* d; DWORD len;
            if (FAILED(b->Lock(&d, nullptr, &len))) return false;
            memcpy(px->data(), d, std::min<size_t>(len, px->size()));
            b->Unlock();
        }
        for (size_t i = 3; i < px->size(); i += 4) (*px)[i] = 255;   // RGB32's 4th byte is undefined: make it opaque
        return true;
    }
    std::wstring path_;
    ComPtr<ID3D11Device> dev_;
    ComPtr<IMFDXGIDeviceManager> mgr_;
    ComPtr<IMFSourceReader> r_;
    std::vector<uint8_t> cur_;
    ComPtr<IMFSample> cur_smp_, next_smp_;   // decoded, picture not fetched yet
    double cur_pts_ = -1, next_pts_ = -1, fps_ = 60;
    int w_ = 0, h_ = 0, src_w_ = 0, src_h_ = 0;
    bool eos_ = false;
    double pos_ = -1; bool hop_ = true, going_ = false;   // Near: where it is, whether seeking pays, whether it's on its way to a frame
    unsigned unfetched_ = 0;
};

// ------------------------------------------------------------ audio reader: one audio stream -> float stereo 48 kHz
class AReader {
public:
    bool Open(const std::wstring& path, int stream_no) {   // stream_no: 0 = first audio stream, 1 = second...
        if (FAILED(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &r_))) return false;
        r_->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
        int k = 0;
        for (DWORD i = 0;; i++) {
            ComPtr<IMFMediaType> t;
            if (FAILED(r_->GetNativeMediaType(i, 0, &t))) break;
            GUID major; t->GetGUID(MF_MT_MAJOR_TYPE, &major);
            if (major == MFMediaType_Audio && k++ == stream_no) { stream_ = i; break; }
        }
        if (stream_ == (DWORD)-1) return false;
        r_->SetStreamSelection(stream_, TRUE);
        ComPtr<IMFMediaType> t; MFCreateMediaType(&t);
        t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
        t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kRate); t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
        t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 32); t->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 8); t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kRate * 8);
        if (FAILED(r_->SetCurrentMediaType(stream_, nullptr, t.Get()))) {
            // no resampler offered: decode to float at the native rate/channels and convert here
            ComPtr<IMFMediaType> f; MFCreateMediaType(&f);
            f->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); f->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
            if (FAILED(r_->SetCurrentMediaType(stream_, nullptr, f.Get()))) return false;
        }
        ComPtr<IMFMediaType> cur; r_->GetCurrentMediaType(stream_, &cur);
        rate_ = MFGetAttributeUINT32(cur.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, kRate);
        ch_ = MFGetAttributeUINT32(cur.Get(), MF_MT_AUDIO_NUM_CHANNELS, 2);
        base_ = -1; buf_.clear(); eos_ = false;
        return true;
    }
    // Stereo sample at source time s (seconds), linear interpolation. Reads forward; seeks on jumps.
    void Get(double s, float* l, float* r) {
        *l = *r = 0;
        if (!r_ || s < 0) return;
        if (base_ >= 0 && (s < base_ - 0.001 || s > base_ + buf_.size() / 2.0 / rate_ + 2.0)) Seek(s);   // jumped: reposition
        while (!eos_ && (base_ < 0 || (s - base_) * rate_ + 2 >= buf_.size() / 2.0)) if (!ReadMore()) break;
        if (base_ < 0) return;
        double pos = (s - base_) * rate_;
        if (pos > rate_ * 2) {   // drop what's behind us (keep a second for interpolation / small steps back)
            size_t drop = (size_t)(pos - rate_);
            buf_.erase(buf_.begin(), buf_.begin() + std::min(buf_.size(), drop * 2));
            base_ += (double)drop / rate_; pos -= drop;
        }
        if (pos < 0) return;
        size_t i = (size_t)pos; float f = (float)(pos - i);
        if ((i + 1) * 2 + 1 >= buf_.size()) return;
        *l = buf_[i * 2] * (1 - f) + buf_[i * 2 + 2] * f;
        *r = buf_[i * 2 + 1] * (1 - f) + buf_[i * 2 + 3] * f;
    }
private:
    void Seek(double s) {
        PROPVARIANT pv; PropVariantInit(&pv); pv.vt = VT_I8; pv.hVal.QuadPart = (LONGLONG)(std::max(0.0, s - 0.05) * 1e7);
        r_->SetCurrentPosition(GUID_NULL, pv);
        buf_.clear(); eos_ = false; base_ = -1;
    }
    bool ReadMore() {
        DWORD idx, fl; LONGLONG ts; ComPtr<IMFSample> smp;
        if (FAILED(r_->ReadSample(stream_, 0, &idx, &fl, &ts, &smp)) || (fl & MF_SOURCE_READERF_ENDOFSTREAM)) { eos_ = true; return false; }
        if (!smp) return true;
        if (base_ < 0) base_ = ts / 1e7;
        ComPtr<IMFMediaBuffer> b; smp->ConvertToContiguousBuffer(&b);
        BYTE* d; DWORD len;
        if (!b || FAILED(b->Lock(&d, nullptr, &len))) return true;
        const float* f = (const float*)d; size_t n = len / 4 / std::max(1u, ch_);
        // gap before this packet (e.g. after a seek): pad silence so time stays exact
        double expect = base_ + buf_.size() / 2.0 / rate_, got = ts / 1e7;
        if (got - expect > 0.02) buf_.resize(buf_.size() + (size_t)((got - expect) * rate_) * 2, 0.f);
        for (size_t i = 0; i < n; i++) {
            float l = f[i * ch_], r = ch_ > 1 ? f[i * ch_ + 1] : l;
            if (ch_ > 2) { l = (l + f[i * ch_ + 2] * 0.7f); r = (r + f[i * ch_ + 2] * 0.7f); }   // fold centre into L/R
            buf_.push_back(l); buf_.push_back(r);
        }
        b->Unlock();
        return true;
    }
    ComPtr<IMFSourceReader> r_;
    DWORD stream_ = (DWORD)-1;
    UINT32 rate_ = kRate, ch_ = 2;
    std::vector<float> buf_;
    double base_ = 0;
    bool eos_ = false;
};

// ------------------------------------------------------------ mixer: project audio at output time t
class Mixer {
public:
    explicit Mixer(const Project& p) : p_(p) {
        for (auto& s : p_.segs) {
            if (srcs_.count(s.src)) continue;
            SourceInfo si; ProbeSource(s.src, &si);
            auto& v = srcs_[s.src];
            for (int k = 0; k < std::min(4, si.audio_tracks); k++) { auto r = std::make_unique<AReader>(); if (r->Open(s.src, k)) v.push_back(std::move(r)); else v.push_back(nullptr); }
            tracks_ = std::max(tracks_, (int)v.size());
        }
        if (!p_.music.empty()) { music_ = std::make_unique<AReader>(); if (!music_->Open(p_.music, 0)) music_.reset(); }
        dur_ = p_.Duration();
    }
    int Tracks() const { return std::max(1, tracks_); }
    // Renders `frames` stereo samples starting at output time t. track = -1: everything mixed; else one source track
    // (music goes on track 0).
    void Render(double t, float* out, int frames, int track) {
        for (int n = 0; n < frames; n++) {
            double ot = t + (double)n / kRate;
            float L = 0, R = 0;
            int second = -1; float mix = 0;
            int a = p_.Active(ot, &second, &mix);
            for (int pass = 0; pass < 2; pass++) {
                int si = pass == 0 ? a : second;
                if (si < 0) continue;
                const Segment& s = p_.segs[si];
                float w = second < 0 ? 1.f : (pass == 0 ? 1 - mix : mix);
                w *= Transition(ot, si);
                double st = s.in + (ot - p_.SegStart(si)) * s.speed;
                auto& rd = srcs_[s.src];
                for (int k = 0; k < (int)rd.size(); k++) {
                    if (!rd[k] || (track >= 0 && k != track) || p_.mute[k]) continue;
                    float l, r; rd[k]->Get(st, &l, &r);
                    L += l * p_.vol[k] * w; R += r * p_.vol[k] * w;
                }
            }
            if (music_ && (track <= 0)) {
                float l, r; music_->Get(p_.music_offset + ot, &l, &r);
                L += l * p_.music_vol; R += r * p_.music_vol;
            }
            float g = 1;
            if (p_.fade_in > 0 && ot < p_.fade_in) g *= (float)(ot / p_.fade_in);
            if (p_.fade_out > 0 && ot > dur_ - p_.fade_out) g *= (float)std::max(0.0, (dur_ - ot) / p_.fade_out);
            out[n * 2] = std::clamp(L * g, -1.f, 1.f);
            out[n * 2 + 1] = std::clamp(R * g, -1.f, 1.f);
        }
    }
private:
    float Transition(double t, int si) {  // fade-through-black also dips the audio
        if (p_.transition != 1 || p_.segs.size() < 2) return 1;
        double st = p_.SegStart(si), en = st + p_.SegDur(si), h = p_.trans_dur / 2;
        float g = 1;
        if (si > 0 && t - st < h) g = std::min(g, (float)((t - st) / h));
        if (si + 1 < (int)p_.segs.size() && en - t < h) g = std::min(g, (float)((en - t) / h));
        return std::max(0.f, g);
    }
    Project p_;
    std::map<std::wstring, std::vector<std::unique_ptr<AReader>>> srcs_;
    std::unique_ptr<AReader> music_;
    int tracks_ = 0;
    double dur_ = 0;
};

D2D1_MATRIX_5X4_F ColorMatrix(const Project& p) {
    float k = 1 + p.contrast, sat = 1 + p.saturation, off = p.brightness * 0.3f + 0.5f * (1 - k);
    if (p.filter == 1) sat = 0;
    if (p.filter == 3) { sat *= 1.35f; k *= 1.08f; off = p.brightness * 0.3f + 0.5f * (1 - k); }
    if (p.filter == 4) { sat *= 0.85f; k *= 1.12f; off = p.brightness * 0.3f + 0.5f * (1 - k); }
    const float lr = 0.2126f, lg = 0.7152f, lb = 0.0722f;
    float m[3][3];  // saturation (rows = output channel, cols = input channel)
    for (int o = 0; o < 3; o++) for (int i = 0; i < 3; i++) m[o][i] = (1 - sat) * (i == 0 ? lr : i == 1 ? lg : lb) + (o == i ? sat : 0);
    float tint[3] = {1, 1, 1}, add[3] = {0, 0, 0};
    if (p.filter == 2) {  // sepia: luminance -> warm brown
        float sp[3][3] = {{0.393f, 0.769f, 0.189f}, {0.349f, 0.686f, 0.168f}, {0.272f, 0.534f, 0.131f}};
        memcpy(m, sp, sizeof m);
    }
    if (p.filter == 4) { tint[0] = 1.04f; tint[2] = 1.06f; add[1] = -0.01f; }  // teal/orange-ish
    D2D1_MATRIX_5X4_F r{};
    // D2D: [R G B A 1] x M  -> M[input][output]
    for (int o = 0; o < 3; o++) {
        for (int i = 0; i < 3; i++) (&r._11)[i * 4 + o] = m[o][i] * k * tint[o];
        (&r._11)[4 * 4 + o] = off + add[o];
    }
    r._44 = 1;
    return r;
}
}  // namespace

// ============================================================ project helpers

double Project::SegStart(size_t i) const {
    double t = 0;
    for (size_t k = 0; k < i && k < segs.size(); k++) t += SegDur(k) - (transition == 2 && k + 1 < segs.size() ? std::min<double>(trans_dur, std::min(SegDur(k), SegDur(k + 1)) / 2) : 0);
    return t;
}
double Project::Duration() const { return segs.empty() ? 0 : SegStart(segs.size() - 1) + SegDur(segs.size() - 1); }
int Project::Active(double t, int* second, float* mix) const {
    if (second) *second = -1;
    if (mix) *mix = 0;
    if (segs.empty()) return -1;
    int found = -1;
    double start = 0;
    for (size_t i = 0; i < segs.size(); i++) {
        double s = start, e = s + SegDur(i);
        if (t >= s && t < e) {
            if (found < 0) found = (int)i;
            else {  // crossfade overlap: outgoing `found`, incoming i; mix goes 0 -> 1 across the overlap
                double fe = SegStart(found) + SegDur(found);
                if (second) *second = (int)i;
                if (mix) *mix = (float)std::clamp((t - s) / std::max(0.001, fe - s), 0.0, 1.0);
                break;
            }
        }
        start += SegDur(i) - (transition == 2 && i + 1 < segs.size() ? std::min<double>(trans_dur, std::min(SegDur(i), SegDur(i + 1)) / 2) : 0);
    }
    if (found < 0) found = t <= 0 ? 0 : (int)segs.size() - 1;
    return found;
}
void Project::SourceRect(int sw, int sh, D2D1_RECT_F* r) const {
    float x0 = crop_l * sw, y0 = crop_t * sh, x1 = sw * (1 - crop_r), y1 = sh * (1 - crop_b);
    if (x1 - x0 < 16) x1 = x0 + 16;
    if (y1 - y0 < 16) y1 = y0 + 16;
    float target = aspect == 1 ? 16.f / 9 : aspect == 2 ? 9.f / 16 : aspect == 3 ? 1.f : aspect == 4 ? 4.f / 3 : aspect == 5 ? 21.f / 9 : 0;
    if (target > 0) {
        float w = x1 - x0, h = y1 - y0, cx = (x0 + x1) / 2, cy = (y0 + y1) / 2;
        if (w / h > target) w = h * target; else h = w / target;
        x0 = cx - w / 2; x1 = cx + w / 2; y0 = cy - h / 2; y1 = cy + h / 2;
    }
    *r = {x0, y0, x1, y1};
}

int64_t FileTime(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) return 0;
    return ((int64_t)fa.ftLastWriteTime.dwHighDateTime << 32) | fa.ftLastWriteTime.dwLowDateTime;
}
static std::wstring FileKey(const std::wstring& path) { return path + L"|" + std::to_wstring(FileTime(path)); }   // cache key: this clip, not just this name

bool ProbeSource(const std::wstring& path, SourceInfo* o) {
    o->mtime = FileTime(path);
    ComPtr<IMFSourceReader> r;
    if (FAILED(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &r))) return false;
    PROPVARIANT pv; PropVariantInit(&pv);
    if (SUCCEEDED(r->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &pv))) o->duration = pv.uhVal.QuadPart / 1e7;
    PropVariantClear(&pv);
    o->audio_tracks = 0;
    for (DWORD i = 0;; i++) {
        ComPtr<IMFMediaType> t;
        if (FAILED(r->GetNativeMediaType(i, 0, &t))) break;
        GUID major; t->GetGUID(MF_MT_MAJOR_TYPE, &major);
        if (major == MFMediaType_Audio) o->audio_tracks++;
        else if (major == MFMediaType_Video && !o->width) {
            UINT32 w = 0, h = 0, n = 0, d = 1;
            ShownSize(t.Get(), &w, &h); MFGetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, &n, &d);
            o->width = (int)w; o->height = (int)h; o->fps = d ? (float)n / d : 0;
        }
    }
    return o->duration > 0;
}

// ============================================================ GIFs (the clip bot's ,gif)

// Writes `frames` pictures (0: `still`) as one GIF that loops, `cs` hundredths of a second each. Stops early once it's over
// `limit`: *at is then the share that fitted.
static HRESULT WriteGif(IWICImagingFactory* f, const std::wstring& out, IWICBitmapSource* still, VReader* v, int frames, int cs, double limit, double* at) {
    ComPtr<IWICStream> st; ComPtr<IWICBitmapEncoder> enc; ComPtr<IWICMetadataQueryWriter> q;
    HR(f->CreateStream(&st)); HR(st->InitializeFromFilename(out.c_str(), GENERIC_WRITE));
    HR(f->CreateEncoder(GUID_ContainerFormatGif, nullptr, &enc)); HR(enc->Initialize(st.Get(), WICBitmapEncoderNoCache));
    PROPVARIANT pv; PropVariantInit(&pv);
    if (!still) {   // loop forever
        BYTE app[] = {'N','E','T','S','C','A','P','E','2','.','0'}, data[] = {3, 1, 0, 0, 0};
        HR(enc->GetMetadataQueryWriter(&q));
        pv.vt = VT_UI1 | VT_VECTOR; pv.caub = {sizeof app, app}; HR(q->SetMetadataByName(L"/appext/Application", &pv));
        pv.caub = {sizeof data, data}; HR(q->SetMetadataByName(L"/appext/Data", &pv));
    }
    std::vector<uint8_t> px;
    for (int i = 0; i < std::max(1, frames); i++) {
        ComPtr<IWICBitmapSource> src = still;
        if (!still) {
            if (!v->At(i * cs / 100.0, &px)) return E_FAIL;
            ComPtr<IWICBitmap> bmp;
            HR(f->CreateBitmapFromMemory(v->W(), v->H(), GUID_WICPixelFormat32bppBGR, v->W() * 4, (UINT)px.size(), px.data(), &bmp));
            src = bmp;
        }
        UINT w, h, n = 0; HR(src->GetSize(&w, &h));
        ComPtr<IWICPalette> pal; HR(f->CreatePalette(&pal));
        HR(pal->InitializeFromBitmap(src.Get(), 256, still != nullptr));
        ComPtr<IWICFormatConverter> cv; HR(f->CreateFormatConverter(&cv));
        HR(cv->Initialize(src.Get(), GUID_WICPixelFormat8bppIndexed, still ? WICBitmapDitherTypeErrorDiffusion : WICBitmapDitherTypeNone, pal.Get(), 50, WICBitmapPaletteTypeCustom));   // dithering a video makes it a lot bigger
        ComPtr<IWICBitmapFrameEncode> fr; ComPtr<IWICMetadataQueryWriter> fq;
        HR(enc->CreateNewFrame(&fr, nullptr)); HR(fr->Initialize(nullptr)); HR(fr->SetSize(w, h));
        WICPixelFormatGUID pf = GUID_WICPixelFormat8bppIndexed; HR(fr->SetPixelFormat(&pf)); HR(fr->SetPalette(pal.Get()));
        HR(fr->GetMetadataQueryWriter(&fq));
        pv.vt = VT_UI2; pv.uiVal = (USHORT)cs; HR(fq->SetMetadataByName(L"/grctlext/Delay", &pv));
        WICColor col[256];
        if (still && SUCCEEDED(pal->GetColors(256, col, &n))) for (UINT k = 0; k < n; k++) if (!(col[k] >> 24)) {   // see-through parts stay see-through
            pv.vt = VT_BOOL; pv.boolVal = VARIANT_TRUE; HR(fq->SetMetadataByName(L"/grctlext/TransparencyFlag", &pv));
            pv.vt = VT_UI1; pv.bVal = (BYTE)k; HR(fq->SetMetadataByName(L"/grctlext/TransparentColorIndex", &pv));
            break;
        }
        HR(fr->WriteSource(cv.Get(), nullptr)); HR(fr->Commit());
        ULARGE_INTEGER pos{}; LARGE_INTEGER zero{}; st->Seek(zero, STREAM_SEEK_CUR, &pos);
        if ((double)pos.QuadPart > limit) { *at = (i + 1.0) / std::max(1, frames); return S_FALSE; }
    }
    HR(enc->Commit());
    return S_OK;
}

// tone-deaf.exe --gif <in> <out> <bytes>: a picture, or the first 30 s of a video, as a GIF that fits (a smaller picture if it has to be).
// ponytail: every frame is stored whole. Storing only what changed would allow a bigger picture for videos that hardly move.
int MakeGif(const std::wstring& in, const std::wstring& out, double limit) {
    ComPtr<IWICImagingFactory> f; ComPtr<IWICBitmapDecoder> d; ComPtr<IWICBitmapFrameDecode> pic; ComPtr<IWICFormatConverter> cv;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) return 2;
    SourceInfo si; UINT pw = 0, ph = 0;
    bool still = SUCCEEDED(f->CreateDecoderFromFilename(in.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &d)) && SUCCEEDED(d->GetFrame(0, &pic));
    if (still) {
        if (FAILED(f->CreateFormatConverter(&cv)) || FAILED(cv->Initialize(pic.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) || FAILED(cv->GetSize(&pw, &ph))) return 2;
    } else if (!ProbeSource(in, &si) || si.width <= 0 || si.height <= 0) return 2;
    else { pw = si.width; ph = si.height; }
    double dur = std::min(si.duration, 30.0);
    int cs = dur > 10 ? 10 : 7, frames = still ? 0 : std::max(1, (int)(dur * 100 / cs));   // 14 frames a second, 10 when it's long
    double scale = std::min(1.0, (still ? 1280.0 : 480.0) / std::max(pw, ph));
    for (int pass = 0; pass < 6; pass++) {
        UINT w = std::max(1u, (UINT)(pw * scale)), h = std::max(1u, (UINT)(ph * scale));
        ComPtr<IWICBitmapScaler> sc; VReader v; double at = 1;
        if (still && (FAILED(f->CreateBitmapScaler(&sc)) || FAILED(sc->Initialize(cv.Get(), w, h, WICBitmapInterpolationModeFant)))) return 3;
        if (!still && !v.Open(in, (int)w)) return 3;
        HRESULT hr = WriteGif(f.Get(), out, sc.Get(), &v, frames, cs, limit, &at);
        if (FAILED(hr)) { Log("gif: 0x%08lx", (unsigned long)hr); return 3; }
        if (hr == S_OK && FileTime(out)) return 0;
        scale *= std::clamp(std::sqrt(at) * 0.93, 0.3, 0.93);   // the size goes with the area
    }
    return 4;
}

// ============================================================ compositor (preview + export)

void Compose(ID2D1DeviceContext* dc, IDWriteFactory* dw, const Project& p, double t, D2D1_RECT_F out, ID2D1Bitmap* a, int aw, int ah,
             ID2D1Bitmap* b, int bw, int bh) {
    ComPtr<ID2D1SolidColorBrush> br; dc->CreateSolidColorBrush({0, 0, 0, 1}, &br);
    dc->FillRectangle(out, br.Get());
    D2D1_MATRIX_3X2_F base; dc->GetTransform(&base);
    int second = -1; float mix = 0;
    int act = p.Active(t, &second, &mix);
    auto draw = [&](ID2D1Bitmap* bmp, int w, int h, float opacity) {
        if (!bmp || w <= 0 || h <= 0) return;
        D2D1_SIZE_F bs = bmp->GetSize();   // preview bitmaps may be smaller than the source: scale the crop rect
        D2D1_RECT_F src; p.SourceRect(w, h, &src);
        float sx = bs.width / w, sy = bs.height / h;
        src = {src.left * sx, src.top * sy, src.right * sx, src.bottom * sy};
        float sw = src.right - src.left, sh = src.bottom - src.top, ow = out.right - out.left, oh = out.bottom - out.top;
        float scale = std::min(ow / sw, oh / sh), dw2 = sw * scale, dh2 = sh * scale;
        float dx = out.left + (ow - dw2) / 2, dy = out.top + (oh - dh2) / 2;
        ComPtr<ID2D1Effect> fx;
        bool color = p.brightness != 0 || p.contrast != 0 || p.saturation != 0 || p.filter != 0;
        if (color && SUCCEEDED(dc->CreateEffect(CLSID_D2D1ColorMatrix, &fx))) {
            fx->SetInput(0, bmp);
            fx->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, ColorMatrix(p));
            fx->SetValue(D2D1_COLORMATRIX_PROP_CLAMP_OUTPUT, TRUE);
        }
        if (opacity < 1) dc->PushLayer(D2D1::LayerParameters1(out, nullptr, D2D1_ANTIALIAS_MODE_ALIASED, D2D1::IdentityMatrix(), opacity), nullptr);
        dc->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) * D2D1::Matrix3x2F::Translation(dx - src.left * scale, dy - src.top * scale) * base);
        if (fx) dc->DrawImage(fx.Get(), D2D1::Point2F(src.left, src.top), src, D2D1_INTERPOLATION_MODE_LINEAR);
        else dc->DrawBitmap(bmp, src, 1, D2D1_INTERPOLATION_MODE_LINEAR, src);
        dc->SetTransform(base);
        if (opacity < 1) dc->PopLayer();
    };
    draw(a, aw, ah, 1);
    if (second >= 0 && b) draw(b, bw, bh, mix);   // crossfade
    // fades (black): transitions "through black", and the project's fade in/out
    float black = 0;
    double dur = p.Duration();
    if (p.transition == 1 && act >= 0 && p.segs.size() > 1) {
        double st = p.SegStart(act), en = st + p.SegDur(act), h = p.trans_dur / 2;
        if (act > 0 && t - st < h) black = std::max(black, (float)(1 - (t - st) / h));
        if (act + 1 < (int)p.segs.size() && en - t < h) black = std::max(black, (float)(1 - (en - t) / h));
    }
    if (p.fade_in > 0 && t < p.fade_in) black = std::max(black, (float)(1 - t / p.fade_in));
    if (p.fade_out > 0 && t > dur - p.fade_out) black = std::max(black, (float)(1 - (dur - t) / p.fade_out));
    if (black > 0) { br->SetColor({0, 0, 0, std::min(1.f, black)}); dc->FillRectangle(out, br.Get()); }
    // text overlays (fade 0.25 s in/out)
    float ow = out.right - out.left, oh = out.bottom - out.top;
    for (auto& tx : p.texts) {
        if (t < tx.start || t > tx.end || tx.text.empty()) continue;
        float al = (float)std::min({1.0, (t - tx.start) / 0.25, (tx.end - t) / 0.25});
        ComPtr<IDWriteTextFormat> f;
        if (FAILED(dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                        std::max(6.f, tx.size * oh), L"en-us", &f))) continue;
        ComPtr<IDWriteTextLayout> l;
        if (FAILED(dw->CreateTextLayout(tx.text.c_str(), (UINT32)tx.text.size(), f.Get(), ow * 0.95f, oh, &l))) continue;
        l->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        DWRITE_TEXT_METRICS m{}; l->GetMetrics(&m);
        float cx = out.left + tx.x * ow, cy = out.top + tx.y * oh;
        float x0 = cx - ow * 0.475f, y0 = cy - m.height / 2;
        if (tx.box) {
            float pad = tx.size * oh * 0.25f;
            br->SetColor({0, 0, 0, 0.55f * al});
            D2D1_RECT_F bx{cx - m.width / 2 - pad, y0 - pad * 0.5f, cx + m.width / 2 + pad, y0 + m.height + pad * 0.5f};
            dc->FillRoundedRectangle({bx, pad, pad}, br.Get());
        } else {
            br->SetColor({0, 0, 0, 0.6f * al});
            dc->DrawTextLayout({x0 + oh * 0.003f, y0 + oh * 0.003f}, l.Get(), br.Get());
        }
        br->SetColor({((tx.color >> 16) & 255) / 255.f, ((tx.color >> 8) & 255) / 255.f, (tx.color & 255) / 255.f, al});
        dc->DrawTextLayout({x0, y0}, l.Get(), br.Get());
    }
}

// ============================================================ preview player

void Player::SetProject(const Project& p) {
    {
        std::lock_guard<std::mutex> l(m_);
        p_ = p; proj_gen_++;
        double d = p_.Duration();
        if (t0_ > d) t0_ = d;
    }
    if (!run_) {
        run_ = true;
        vth_ = std::thread([this] { VideoLoop(); });
        ath_ = std::thread([this] { AudioLoop(); });
    }
    cv_.notify_all();
}

double Player::Time() const {
    if (!playing_) return t0_;
    return t0_ + (Now100ns() - qpc0_) / 1e7;
}

void Player::Play() {
    std::lock_guard<std::mutex> l(m_);
    if (playing_) return;
    if (t0_ >= p_.Duration() - 0.05) t0_ = 0;   // at the end: play from the start
    qpc0_ = Now100ns(); playing_ = true; seek_gen_++;
    cv_.notify_all();
}

void Player::Pause() {
    std::lock_guard<std::mutex> l(m_);
    if (!playing_) return;
    t0_ = std::min(p_.Duration(), t0_ + (Now100ns() - qpc0_) / 1e7);
    playing_ = false; seek_gen_++;
    cv_.notify_all();
}

void Player::Seek(double t) {
    std::lock_guard<std::mutex> l(m_);
    t0_ = std::clamp(t, 0.0, std::max(0.0, p_.Duration() - 0.001));
    qpc0_ = Now100ns(); seek_gen_++;
    cv_.notify_all();
}

bool Player::Take(std::vector<uint8_t>* a, int* aw, int* ah, std::vector<uint8_t>* b, int* bw, int* bh) {
    std::lock_guard<std::mutex> l(m_);
    if (!fresh_) return false;
    *a = fa_; *aw = faw_; *ah = fah_; *b = fb_; *bw = fbw_; *bh = fbh_;
    fresh_ = false;
    return true;
}

void Player::Close() {
    if (!run_) return;
    run_ = false; playing_ = false;
    cv_.notify_all();
    if (vth_.joinable()) vth_.join();
    if (ath_.joinable()) ath_.join();
    std::lock_guard<std::mutex> l(m_);
    t0_ = 0; fresh_ = false;   // the next clip starts at 0:00 and never shows this one's last frame
    std::vector<uint8_t>().swap(fa_); std::vector<uint8_t>().swap(fb_);
}

// Timeline filmstrips: 40 small frames spread over a clip. The player makes them, one at a time while it has nothing else to
// do, with the decoder it already has: a second one costs about 100 MB more.
using Readers = std::map<std::wstring, std::unique_ptr<VReader>>;
struct StripJob { std::wstring path; double dur = 0; std::shared_ptr<Film> f = std::make_shared<Film>(); };
static std::mutex g_strip_m;
static std::map<std::wstring, StripJob> g_strips;                          // still being made
static std::map<std::wstring, std::shared_ptr<const Film>> g_strips_done;

static bool StripStep(const Project& p, Readers& readers) {   // true: there may be more to do
    constexpr size_t kFrames = 40;
    static std::mutex one; std::unique_lock<std::mutex> only(one, std::try_to_lock);   // one player at a time
    if (!only) return false;
    StripJob* j = nullptr; std::wstring key;
    {
        std::lock_guard<std::mutex> l(g_strip_m);
        for (auto& [k, v] : g_strips) for (auto& s : p.segs) if (s.src == v.path) { j = &v; key = k; }   // (map entries stay put; only the player in here takes them out)
    }
    if (!j) return false;
    Film& f = *j->f;
    if (!readers.count(j->path)) {
        readers.clear();
        auto r = std::make_unique<VReader>();
        if (r->Open(j->path, 960)) readers[j->path] = std::move(r); else f.frames.resize(kFrames);
    }
    if (f.frames.size() < kFrames) {
        VReader& rd = *readers[j->path];
        std::vector<uint8_t> px, small;
        double gap = j->dur / kFrames;
        int got = rd.Near((f.frames.size() + 0.5) * gap, gap, &px);
        if (!got) return true;
        bool ok = got > 0;
        int sw = rd.W(), sh = rd.H(), step = std::max(1, sw / 192);
        if (ok && !f.w) { f.w = sw / step; f.h = sh / step; }
        if (ok && f.w == sw / step && f.h == sh / step && px.size() >= (size_t)sw * sh * 4) {   // every step-th pixel: plenty for a thumbnail
            small.resize((size_t)f.w * f.h * 4);
            for (int y = 0; y < f.h; y++)
                for (int x = 0; x < f.w; x++) memcpy(&small[((size_t)y * f.w + x) * 4], &px[((size_t)y * step * sw + (size_t)x * step) * 4], 4);
        }
        f.frames.push_back(std::move(small));   // empty: that frame failed
    }
    if (f.frames.size() < kFrames) return true;
    int good = 0; for (auto& fr : f.frames) good += !fr.empty();
    Log("filmstrip: %d of %zu frames, %dx%d, source %.1f s", good, f.frames.size(), f.w, f.h, j->dur);
    {
        std::lock_guard<std::mutex> l(g_strip_m);
        if (g_strips_done.size() >= 6) g_strips_done.clear();   // ~3 MB a strip: keep only the last few clips
        g_strips_done[key] = j->f;
        g_strips.erase(key);
    }
    if (AppReady()) TheApp().RunOnMain([] { MainWindowRefresh(); });
    return true;
}

std::shared_ptr<const Film> Filmstrip(const std::wstring& path, double duration) {
    if (duration < 0.5) return nullptr;   // length not known yet (the editor is still loading): ask again next frame
    std::wstring key = FileKey(path);
    std::lock_guard<std::mutex> l(g_strip_m);
    auto it = g_strips_done.find(key);
    if (it != g_strips_done.end()) return it->second;
    auto& j = g_strips[key];
    if (j.path.empty()) { j.path = path; j.dur = duration; }
    return nullptr;
}

void Player::VideoLoop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Readers readers;
    bool strip = false;   // busy with a filmstrip
    int64_t done_gen = -1, done_proj = -1;
    double done_t = -1;
    while (run_) {
        Project p; double t; bool play; int64_t gen, pg;
        {
            std::unique_lock<std::mutex> l(m_);
            if (!playing_ && done_gen == seek_gen_ && done_proj == proj_gen_)
                cv_.wait_for(l, std::chrono::milliseconds(strip ? 0 : 200), [&] { return !run_ || playing_ || done_gen != seek_gen_ || done_proj != proj_gen_; });
            if (!run_) break;
            p = p_; play = playing_; gen = seek_gen_; pg = proj_gen_;
            t = play ? t0_ + (Now100ns() - qpc0_) / 1e7 : t0_;
            if (play && t >= p.Duration()) { t0_ = p.Duration(); playing_ = false; seek_gen_++; t = t0_; play = false; }
        }
        if (p.segs.empty()) { done_gen = gen; done_proj = pg; continue; }
        if (!play && done_gen == gen && done_proj == pg && std::fabs(done_t - t) < 1e-6) {
            bool was = strip;
            strip = StripStep(p, readers);
            if (was && !strip) { readers.clear(); done_gen = -1; }   // finished: a fresh decoder (that one grew) shows the frame on screen again
            continue;
        }
        int second = -1; float mix = 0;
        int act = p.Active(std::min(t, p.Duration() - 0.001), &second, &mix);
        for (auto it = readers.begin(); it != readers.end();)   // only the clips on screen keep a decoder
            it = it->first == p.segs[act].src || (second >= 0 && it->first == p.segs[second].src) ? std::next(it) : readers.erase(it);
        std::vector<uint8_t> fa, fb; int aw = 0, ah = 0, bw = 0, bh = 0;
        double fps = 60;
        for (int pass = 0; pass < 2; pass++) {
            int si = pass == 0 ? act : second;
            if (si < 0) continue;
            const Segment& s = p.segs[si];
            auto& rd = readers[s.src];
            if (!rd) { rd = std::make_unique<VReader>(); if (!rd->Open(s.src, 960)) { rd.reset(); continue; } }
            double st = s.in + (std::min(t, p.Duration() - 0.001) - p.SegStart(si)) * s.speed;
            std::vector<uint8_t>& dst = pass == 0 ? fa : fb;
            if (rd->At(std::clamp(st, s.in, s.out), &dst)) {
                if (pass == 0) { aw = rd->W(); ah = rd->H(); fps = rd->Fps(); } else { bw = rd->W(); bh = rd->H(); }
            }
        }
        {
            std::lock_guard<std::mutex> l(m_);
            if (!fa.empty()) { fa_.swap(fa); faw_ = aw; fah_ = ah; }
            fb_.swap(fb); fbw_ = bw; fbh_ = bh;
            fresh_ = true; frames++;
        }
        if (on_frame) on_frame();
        done_gen = gen; done_proj = pg; done_t = t;
        if (play) {
            double frame = 1.0 / std::clamp(fps, 15.0, 60.0);   // preview at most 60 fps
            double next = (std::floor(t / frame) + 1) * frame;
            std::unique_lock<std::mutex> l(m_);
            double now = t0_ + (Now100ns() - qpc0_) / 1e7;
            if (next > now) cv_.wait_for(l, std::chrono::microseconds((int64_t)((next - now) * 1e6)), [&] { return !run_ || seek_gen_ != gen || proj_gen_ != pg; });
        }
    }
    readers.clear();
    CoUninitialize();
}

void Player::AudioLoop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IMMDeviceEnumerator> en; ComPtr<IMMDevice> dev; ComPtr<IAudioClient> ac; ComPtr<IAudioRenderClient> rc;
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    bool ok = SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) &&
              SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) &&
              SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)ac.GetAddressOf()));
    WAVEFORMATEXTENSIBLE wf{};
    wf.Format = {WAVE_FORMAT_EXTENSIBLE, 2, kRate, kRate * 8, 8, 32, 22};
    static const GUID kFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};  // KSDATAFORMAT_SUBTYPE_IEEE_FLOAT
    wf.Samples.wValidBitsPerSample = 32; wf.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT; wf.SubFormat = kFloat;
    ok = ok && SUCCEEDED(ac->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                         400000, 0, &wf.Format, nullptr)) &&
         SUCCEEDED(ac->SetEventHandle(ev)) && SUCCEEDED(ac->GetService(IID_PPV_ARGS(&rc)));
    UINT32 cap = 0; if (ok) ac->GetBufferSize(&cap);
    std::unique_ptr<Mixer> mixer;
    int64_t gen = -1, pg = -1;
    double pos = 0;      // output time of the next sample we write
    bool started = false;
    std::vector<float> tmp;
    while (run_ && ok) {
        bool play; int64_t g, p_gen; Project p; double t;
        { std::lock_guard<std::mutex> l(m_); play = playing_; g = seek_gen_; p_gen = proj_gen_; t = playing_ ? t0_ + (Now100ns() - qpc0_) / 1e7 : t0_; if (p_gen != pg) p = p_; }
        if (!play) {
            if (started) { ac->Stop(); ac->Reset(); started = false; }
            WaitForSingleObject(ev, 50);
            std::unique_lock<std::mutex> l(m_);
            cv_.wait_for(l, std::chrono::milliseconds(100), [&] { return !run_ || playing_; });
            continue;
        }
        if (p_gen != pg) { mixer = std::make_unique<Mixer>(p); pg = p_gen; gen = -1; }
        if (g != gen) {   // (re)started or seeked: restart from the clock position
            if (started) { ac->Stop(); ac->Reset(); started = false; }
            pos = t; gen = g;
        }
        UINT32 pad = 0; ac->GetCurrentPadding(&pad);
        UINT32 n = cap - pad;
        if (n > 0) {
            BYTE* d = nullptr;
            if (SUCCEEDED(rc->GetBuffer(n, &d))) {
                tmp.resize(n * 2);
                mixer->Render(pos, tmp.data(), (int)n, -1);
                memcpy(d, tmp.data(), n * 8);
                rc->ReleaseBuffer(n, 0);
                pos += (double)n / kRate;
            }
        }
        if (!started) { ac->Start(); started = true; }
        WaitForSingleObject(ev, 30);
    }
    if (ac && started) ac->Stop();
    CloseHandle(ev);
    CoUninitialize();
}

// ============================================================ export

namespace {
std::mutex g_jobs_m;
std::vector<std::shared_ptr<ExportJob>> g_jobs;

HRESULT RunExport(const Project& p, ExportSettings s, ExportJob& job) {
    if (p.segs.empty()) return E_INVALIDARG;
    SourceInfo first; ProbeSource(p.segs[0].src, &first);
    D2D1_RECT_F src; p.SourceRect(first.width, first.height, &src);
    int W = s.width > 0 ? s.width : (int)(src.right - src.left), H = s.height > 0 ? s.height : (int)(src.bottom - src.top);
    if (s.width > 0 && s.height <= 0) H = (int)(W * (src.bottom - src.top) / (src.right - src.left));
    W &= ~1; H &= ~1;
    int fps = s.fps > 0 ? s.fps : std::max(24, (int)std::lround(first.fps > 0 ? first.fps : 60));
    double from = std::max(0.0, s.from), to = s.to > 0 ? std::min(s.to, p.Duration()) : p.Duration();
    if (to - from < 0.1) return E_INVALIDARG;
    int kbps = s.kbps > 0 ? s.kbps : std::clamp((int)((double)W * H * fps * 0.15 / 1000 * (s.codec == L"hevc" ? 0.6 : 1.0)), 2000, 120000);

    // GPU: device + Direct2D target
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    HR(CreateDeviceFor(WindowMonitor(), D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, &dev, &ctx));
    ComPtr<ID3D10Multithread> mt; if (SUCCEEDED(dev.As(&mt))) mt->SetMultithreadProtected(TRUE);
    ComPtr<IDXGIDevice> dxd; HR(dev.As(&dxd));
    ComPtr<ID2D1Factory1> f2; D2D1_FACTORY_OPTIONS fo{};
    HR(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fo, (void**)f2.GetAddressOf()));
    ComPtr<ID2D1Device> d2; HR(f2->CreateDevice(dxd.Get(), &d2));
    ComPtr<ID2D1DeviceContext> dc; HR(d2->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc));
    ComPtr<IDWriteFactory> dw; HR(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)dw.GetAddressOf()));
    constexpr int kRing = 8;   // the encoder may still read a frame while the next ones are drawn
    ComPtr<ID3D11Texture2D> tex[kRing]; ComPtr<ID2D1Bitmap1> tgt[kRing];
    for (int i = 0; i < kRing; i++) {
        D3D11_TEXTURE2D_DESC td{(UINT)W, (UINT)H, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
        HR(dev->CreateTexture2D(&td, nullptr, &tex[i]));
        ComPtr<IDXGISurface> sf; HR(tex[i].As(&sf));
        D2D1_BITMAP_PROPERTIES1 bp{}; bp.pixelFormat = {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE}; bp.dpiX = bp.dpiY = 96;
        bp.bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
        HR(dc->CreateBitmapFromDxgiSurface(sf.Get(), &bp, &tgt[i]));
    }
    // sink writer: hardware encoder, RGB32 GPU frames in (converted to NV12 on the GPU by Media Foundation)
    UINT tok; ComPtr<IMFDXGIDeviceManager> mgr;
    HR(MFCreateDXGIDeviceManager(&tok, &mgr)); HR(mgr->ResetDevice(dev.Get(), tok));
    ComPtr<IMFAttributes> wa; MFCreateAttributes(&wa, 4);
    wa->SetUnknown(MF_SINK_WRITER_D3D_MANAGER, mgr.Get());
    wa->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    wa->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
    std::wstring part = s.path + L".part";
    ComPtr<IMFSinkWriter> w;
    HR(MFCreateSinkWriterFromURL(part.c_str(), nullptr, wa.Get(), &w));
    ComPtr<IMFMediaType> vo, vi;
    HR(MFCreateMediaType(&vo));
    vo->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); vo->SetGUID(MF_MT_SUBTYPE, s.codec == L"hevc" ? MFVideoFormat_HEVC : MFVideoFormat_H264);
    vo->SetUINT32(MF_MT_AVG_BITRATE, kbps * 1000); vo->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(vo.Get(), MF_MT_FRAME_SIZE, W, H); MFSetAttributeRatio(vo.Get(), MF_MT_FRAME_RATE, fps, 1); MFSetAttributeRatio(vo.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (s.codec != L"hevc") vo->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
    DWORD vs; HR(w->AddStream(vo.Get(), &vs));
    HR(MFCreateMediaType(&vi));
    vi->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); vi->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32); vi->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(vi.Get(), MF_MT_FRAME_SIZE, W, H); MFSetAttributeRatio(vi.Get(), MF_MT_FRAME_RATE, fps, 1); MFSetAttributeRatio(vi.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    HR(w->SetInputMediaType(vs, vi.Get(), nullptr));
    Mixer mixer(p);
    int ntracks = s.mix_audio ? 1 : mixer.Tracks();
    std::vector<DWORD> as(ntracks);
    for (int k = 0; k < ntracks; k++) {
        ComPtr<IMFMediaType> ao, ai;
        MFCreateMediaType(&ao);
        ao->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); ao->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
        ao->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16); ao->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kRate); ao->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
        ao->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 160000 / 8);
        HR(w->AddStream(ao.Get(), &as[k]));
        MFCreateMediaType(&ai);
        ai->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); ai->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        ai->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16); ai->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kRate); ai->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
        ai->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4); ai->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kRate * 4);
        HR(w->SetInputMediaType(as[k], ai.Get(), nullptr));
    }
    HR(w->BeginWriting());

    std::map<std::wstring, std::unique_ptr<VReader>> readers;
    std::map<std::wstring, ComPtr<ID2D1Bitmap1>> bitmaps;
    auto upload = [&](const std::wstring& key, const std::vector<uint8_t>& px, int bw, int bh) -> ID2D1Bitmap1* {
        auto& b = bitmaps[key];
        if (b) { D2D1_SIZE_U sz = b->GetPixelSize(); if ((int)sz.width != bw || (int)sz.height != bh) b.Reset(); }
        if (!b) {
            D2D1_BITMAP_PROPERTIES1 bp{}; bp.pixelFormat = {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE}; bp.dpiX = bp.dpiY = 96;
            if (FAILED(dc->CreateBitmap({(UINT)bw, (UINT)bh}, nullptr, 0, &bp, &b))) return nullptr;
        }
        b->CopyFromMemory(nullptr, px.data(), bw * 4);
        return b.Get();
    };
    int64_t frames = (int64_t)((to - from) * fps + 0.5), frame_dur = 10000000 / fps;
    int64_t audio_written = 0;  // samples per track
    std::vector<float> fbuf; std::vector<int16_t> ibuf;
    std::vector<uint8_t> pa, pb;
    for (int64_t k = 0; k < frames && !job.cancel; k++) {
        double t = from + (double)k / fps;
        int second = -1; float mix = 0;
        int act = p.Active(t, &second, &mix);
        ID2D1Bitmap* ba = nullptr; ID2D1Bitmap* bb = nullptr; int aw = 0, ah = 0, bw = 0, bh = 0;
        for (int pass = 0; pass < 2; pass++) {
            int si = pass == 0 ? act : second;
            if (si < 0) continue;
            const Segment& sg = p.segs[si];
            // crossfade partners may come from the same file: give each pass its own reader
            std::wstring key = sg.src + (pass ? L"#b" : L"");
            auto& rd = readers[key];
            if (!rd) { rd = std::make_unique<VReader>(); if (!rd->Open(sg.src, 0)) { rd.reset(); continue; } }
            double st = std::clamp(sg.in + (t - p.SegStart(si)) * sg.speed, sg.in, sg.out);
            std::vector<uint8_t>& px = pass ? pb : pa;
            if (!rd->At(st, &px)) continue;
            ID2D1Bitmap1* bmp = upload(key, px, rd->W(), rd->H());
            if (pass == 0) { ba = bmp; aw = rd->SrcW(); ah = rd->SrcH(); } else { bb = bmp; bw = rd->SrcW(); bh = rd->SrcH(); }
        }
        int ri = (int)(k % kRing);
        dc->SetTarget(tgt[ri].Get());
        dc->BeginDraw();
        dc->SetTransform(D2D1::IdentityMatrix());
        Compose(dc.Get(), dw.Get(), p, t, {0, 0, (float)W, (float)H}, ba, aw, ah, bb, bw, bh);
        HRESULT dhr = dc->EndDraw();
        dc->SetTarget(nullptr);
        if (FAILED(dhr)) return dhr;
        ComPtr<IMFMediaBuffer> buf; HR(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), tex[ri].Get(), 0, FALSE, &buf));
        ComPtr<IMF2DBuffer> b2; DWORD len = 0;
        if (SUCCEEDED(buf.As(&b2)) && SUCCEEDED(b2->GetContiguousLength(&len))) buf->SetCurrentLength(len);
        ComPtr<IMFSample> smp; HR(MFCreateSample(&smp)); smp->AddBuffer(buf.Get());
        smp->SetSampleTime(k * frame_dur); smp->SetSampleDuration(frame_dur);
        HR(w->WriteSample(vs, smp.Get()));
        // audio up to the end of this frame
        int64_t want = (int64_t)((double)(k + 1) / fps * kRate);
        int n = (int)(want - audio_written);
        if (n > 0) {
            fbuf.resize(n * 2); ibuf.resize(n * 2);
            for (int tr = 0; tr < ntracks; tr++) {
                mixer.Render(from + (double)audio_written / kRate, fbuf.data(), n, s.mix_audio ? -1 : tr);
                for (int i = 0; i < n * 2; i++) ibuf[i] = (int16_t)std::lround(fbuf[i] * 32767);
                ComPtr<IMFMediaBuffer> ab; HR(MFCreateMemoryBuffer(n * 4, &ab));
                BYTE* d; ab->Lock(&d, nullptr, nullptr); memcpy(d, ibuf.data(), n * 4); ab->Unlock(); ab->SetCurrentLength(n * 4);
                ComPtr<IMFSample> as2; MFCreateSample(&as2); as2->AddBuffer(ab.Get());
                as2->SetSampleTime(audio_written * 10000000 / kRate); as2->SetSampleDuration((int64_t)n * 10000000 / kRate);
                HR(w->WriteSample(as[tr], as2.Get()));
            }
            audio_written = want;
        }
        job.progress = (float)(k + 1) / frames;
    }
    if (job.cancel) { w.Reset(); DeleteFileW(part.c_str()); return E_ABORT; }
    HR(w->Finalize());
    w.Reset();
    if (!MoveFileExW(part.c_str(), s.path.c_str(), MOVEFILE_REPLACE_EXISTING)) return HRESULT_FROM_WIN32(GetLastError());
    return S_OK;
}
}  // namespace

std::shared_ptr<ExportJob> StartExport(const Project& p, const ExportSettings& s) {
    auto job = std::make_shared<ExportJob>();
    job->path = s.path;
    job->name = s.path.substr(s.path.find_last_of(L'\\') + 1);
    { std::lock_guard<std::mutex> l(g_jobs_m); g_jobs.push_back(job); }
    std::thread([p, s, job] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);   // never compete with a running game
        int64_t t0 = Now100ns();
        HRESULT hr = RunExport(p, s, *job);
        Log("export %ls -> 0x%08lx in %.1f s", s.path.c_str(), (unsigned long)hr, (Now100ns() - t0) / 1e7);
        if (FAILED(hr)) {
            job->failed = true;
            job->error = hr == E_ABORT ? L"Cancelled" : L"Export failed (see tone-deaf.log)";
            DeleteFileW((s.path + L".part").c_str());
        }
        job->done = true;
        CoUninitialize();
        if (AppReady()) TheApp().RunOnMain([job] {
            if (!job->failed) { Library::Get().Add(job->path, L"", {}); TheApp().Notify(L"Export finished", job->name); }
            MainWindowRefresh();
        });
    }).detach();
    return job;
}

std::vector<std::shared_ptr<ExportJob>> ExportJobs() { std::lock_guard<std::mutex> l(g_jobs_m); return g_jobs; }

// ============================================================ waveform

std::shared_ptr<const std::vector<float>> Waveform(const std::wstring& path) {
    static std::mutex m;
    static std::map<std::wstring, std::shared_ptr<const std::vector<float>>> cache;
    static std::map<std::wstring, bool> busy;
    std::wstring key = FileKey(path);
    std::lock_guard<std::mutex> l(m);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    if (!busy[key]) {
        busy[key] = true;
        std::thread([path, key] {
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            auto peaks = std::make_shared<std::vector<float>>();
            SourceInfo si; ProbeSource(path, &si);
            std::vector<std::unique_ptr<AReader>> rd;
            for (int k = 0; k < std::min(2, si.audio_tracks); k++) { auto r = std::make_unique<AReader>(); if (r->Open(path, k)) rd.push_back(std::move(r)); }
            size_t n = (size_t)(si.duration * 100);
            peaks->resize(n);
            float mx = 0.001f;
            for (size_t i = 0; i < n && !rd.empty(); i++) {
                float pk = 0;
                for (int j = 0; j < 480; j += 4) {   // every 4th sample of each 10 ms is plenty for a picture
                    for (auto& r : rd) { float a, b; r->Get(i / 100.0 + j / (double)kRate, &a, &b); pk = std::max(pk, std::max(std::fabs(a), std::fabs(b))); }
                }
                (*peaks)[i] = pk; mx = std::max(mx, pk);
            }
            for (auto& v : *peaks) v /= mx;
            CoUninitialize();
            std::lock_guard<std::mutex> l2(m);
            cache[key] = peaks;
            if (AppReady()) TheApp().RunOnMain([] { MainWindowRefresh(); });
        }).detach();
    }
    return nullptr;
}

ExportSettings CompressSettings(double dur, int cw, int ch, double fps, double src_kbps, double limit_bytes) {
    ExportSettings xs;
    xs.codec = L"h264"; xs.mix_audio = true;   // what Discord and phones play
    int sf = std::max(24, (int)std::lround(fps > 0 ? fps : 60));
    int kbps = (int)(limit_bytes * 8 * 0.93 / std::max(0.5, dur) / 1000) - 160;   // 7% for the MP4 box + encoder overshoot; 160 kbps sound
    if (src_kbps > 0) kbps = std::min(kbps, (int)(src_kbps * 1.05));                // already small: keep its quality, don't inflate
    kbps = std::max(kbps, 200);
    struct Step { int h, fps; } steps[] = {{ch, sf}, {std::min(ch, 1080), std::min(sf, 60)}, {std::min(ch, 720), std::min(sf, 60)},
                                           {std::min(ch, 720), std::min(sf, 30)}, {std::min(ch, 480), std::min(sf, 30)}, {std::min(ch, 360), std::min(sf, 30)}};
    Step pick = steps[5];
    for (const Step& st : steps) {   // ~0.075 bits per pixel per frame: H.264 still looks clean there
        double w = (double)st.h * cw / std::max(1, ch);
        if (kbps * 1000.0 / (w * st.h * st.fps) >= 0.075) { pick = st; break; }
    }
    if (pick.h < ch) { xs.height = pick.h & ~1; xs.width = (int)((int64_t)xs.height * cw / std::max(1, ch)) & ~1; }
    xs.fps = pick.fps < sf ? pick.fps : 0;
    xs.kbps = kbps;
    return xs;
}

// ============================================================ project files (cache\projects\<hash>.txt)

namespace {
std::wstring ProjectPath(const std::wstring& key) {
    uint64_t h = 1469598103934665603ull; for (wchar_t c : Lower(key)) { h ^= c; h *= 1099511628211ull; }
    wchar_t n[40]; swprintf(n, 40, L"\\%016llx.taoedit", (unsigned long long)h);
    std::wstring dir = ExeDir() + L"\\cache\\projects";
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    return dir + n;
}
std::wstring Esc(std::wstring s) { for (auto& c : s) if (c == L'\t' || c == L'\n' || c == L'\r') c = L' '; return s; }
}  // namespace

void SaveProject(const Project& p, const std::wstring& key) {
    std::wstring o = L"TAOEDIT 1\n";
    wchar_t b[512];
    for (auto& s : p.segs) { swprintf(b, 512, L"seg\t%.4f\t%.4f\t%.3f\t", s.in, s.out, s.speed); o += b + Esc(s.src) + L"\n"; }
    for (auto& t : p.texts) { swprintf(b, 512, L"text\t%.3f\t%.3f\t%.4f\t%.4f\t%.4f\t%u\t%d\t", t.start, t.end, t.x, t.y, t.size, t.color, (int)t.box); o += b + Esc(t.text) + L"\n"; }
    for (double m : p.marks) { swprintf(b, 512, L"mark\t%.3f\n", m); o += b; }
    swprintf(b, 512, L"look\t%.4f\t%.4f\t%.4f\t%.4f\t%d\t%.3f\t%.3f\t%.3f\t%d\t%d\t%.3f\t%.3f\t%.3f\n", p.crop_l, p.crop_t, p.crop_r, p.crop_b, p.aspect,
             p.brightness, p.contrast, p.saturation, p.filter, p.transition, p.trans_dur, p.fade_in, p.fade_out);
    o += b;
    swprintf(b, 512, L"audio\t%.3f\t%.3f\t%.3f\t%.3f\t%d\t%d\t%d\t%d\t%.3f\t%.3f\t", p.vol[0], p.vol[1], p.vol[2], p.vol[3], (int)p.mute[0], (int)p.mute[1], (int)p.mute[2], (int)p.mute[3], p.music_vol, p.music_offset);
    o += b + Esc(p.music) + L"\n";
    FILE* f = _wfopen(ProjectPath(key).c_str(), L"w, ccs=UTF-8");
    if (f) { fputws(o.c_str(), f); fclose(f); }
}

bool LoadProject(const std::wstring& key, Project* p) {
    int64_t saved = FileTime(ProjectPath(key));
    FILE* f = _wfopen(ProjectPath(key).c_str(), L"r, ccs=UTF-8");
    if (!f) return false;
    Project r;
    wchar_t line[4096];
    while (fgetws(line, 4096, f)) {
        std::wstring s = line; while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r')) s.pop_back();
        std::vector<std::wstring> v;
        for (size_t a = 0;;) { size_t t = s.find(L'\t', a); v.push_back(s.substr(a, t == std::wstring::npos ? std::wstring::npos : t - a)); if (t == std::wstring::npos) break; a = t + 1; }
        auto d = [&](size_t i) { return i < v.size() ? _wtof(v[i].c_str()) : 0.0; };
        if (v[0] == L"seg" && v.size() >= 5) r.segs.push_back({v[4], d(1), d(2), (float)d(3)});
        else if (v[0] == L"text" && v.size() >= 9) { TextItem t; t.start = d(1); t.end = d(2); t.x = (float)d(3); t.y = (float)d(4); t.size = (float)d(5); t.color = (uint32_t)wcstoul(v[6].c_str(), nullptr, 10); t.box = d(7) != 0; t.text = v[8]; r.texts.push_back(t); }
        else if (v[0] == L"mark") r.marks.push_back(d(1));
        else if (v[0] == L"look" && v.size() >= 14) { r.crop_l = (float)d(1); r.crop_t = (float)d(2); r.crop_r = (float)d(3); r.crop_b = (float)d(4); r.aspect = (int)d(5);
            r.brightness = (float)d(6); r.contrast = (float)d(7); r.saturation = (float)d(8); r.filter = (int)d(9); r.transition = (int)d(10); r.trans_dur = (float)d(11); r.fade_in = (float)d(12); r.fade_out = (float)d(13); }
        else if (v[0] == L"audio" && v.size() >= 12) { for (int i = 0; i < 4; i++) { r.vol[i] = (float)d(1 + i); r.mute[i] = d(5 + i) != 0; } r.music_vol = (float)d(9); r.music_offset = d(10); r.music = v[11]; }
    }
    fclose(f);
    for (auto& s : r.segs) {   // start fresh when a source moved, or is a newer clip that took a deleted clip's name (its edits aren't for this one)
        int64_t t = FileTime(s.src);
        if (!t || t > saved) return false;
    }
    if (r.segs.empty()) return false;
    *p = r;
    return true;
}
