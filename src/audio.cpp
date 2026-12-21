// Audio: WASAPI shared-mode capture -> volume/gate/PTT -> AAC MFT -> Ring. Each source is its own track:
//   system  = loopback of an output device (everything you hear)
//   mic     = a microphone, optionally through Windows' voice processing (noise suppression / echo cancellation)
//   process = one app's sound only (the game, or Discord), via process loopback (Windows 10 2004+)
#include "common.h"
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <audioclient.h>
#include <algorithm>
#include <cmath>

namespace {
constexpr UINT32 kCh = 2;
constexpr int64_t kResync = 400000;  // 40 ms: beyond this, re-anchor audio to the shared clock (fills gaps / drops overlap)

// --- process loopback declarations (audioclientactivationparams.h is missing from this SDK) ---
enum AUDIOCLIENT_ACTIVATION_TYPE { AUDIOCLIENT_ACTIVATION_TYPE_DEFAULT = 0, AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK = 1 };
enum PROCESS_LOOPBACK_MODE { PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE = 0, PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE = 1 };
struct AUDIOCLIENT_PROCESS_LOOPBACK_PARAMS { DWORD TargetProcessId; PROCESS_LOOPBACK_MODE ProcessLoopbackMode; };
struct AUDIOCLIENT_ACTIVATION_PARAMS { AUDIOCLIENT_ACTIVATION_TYPE ActivationType; AUDIOCLIENT_PROCESS_LOOPBACK_PARAMS ProcessLoopbackParams; };
const wchar_t* kProcessLoopbackDevice = L"VAD\\Process_Loopback";
const IID kIID_IAgileObject = {0x94ea2b94, 0xe9cc, 0x49e0, {0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90}};

class ActivateDone : public IActivateAudioInterfaceCompletionHandler {
public:
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~ActivateDone() { CloseHandle(ev); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** p) override {
        if (id == IID_IUnknown || id == __uuidof(IActivateAudioInterfaceCompletionHandler) || id == kIID_IAgileObject) { *p = this; AddRef(); return S_OK; }
        *p = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override { LONG r = InterlockedDecrement(&refs_); if (!r) delete this; return r; }
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation*) override { SetEvent(ev); return S_OK; }
private:
    LONG refs_ = 1;
};

// --- Windows 11 audio effects (IAudioEffectsManager): which voice effects the mic path offers, and turn them on/off ---
enum AUDIO_EFFECT_STATE { AUDIO_EFFECT_STATE_OFF = 0, AUDIO_EFFECT_STATE_ON = 1 };
struct AUDIO_EFFECT { GUID id; BOOL canSetState; AUDIO_EFFECT_STATE state; };
struct IAudioEffectsManager : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE RegisterAudioEffectsChangedNotificationCallback(IUnknown*) = 0;
    virtual HRESULT STDMETHODCALLTYPE UnregisterAudioEffectsChangedNotificationCallback(IUnknown*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetAudioEffects(AUDIO_EFFECT** effects, UINT32* n) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetAudioEffectState(GUID id, AUDIO_EFFECT_STATE state) = 0;
};
const GUID kEffectAEC = {0x6f64adbe, 0x8211, 0x11e2, {0x8c, 0x70, 0x2c, 0x27, 0xd7, 0xf0, 0x01, 0xfa}};
const GUID kEffectNS = {0x6f64adbf, 0x8211, 0x11e2, {0x8c, 0x70, 0x2c, 0x27, 0xd7, 0xf0, 0x01, 0xfa}};
const IID kIID_IAudioEffectsManager = {0x4460B3AE, 0x4B44, 0x4527, {0x86, 0x76, 0x75, 0x48, 0xA8, 0xAC, 0xD2, 0x60}};
}  // namespace

AudioSource::AudioSource() = default;
AudioSource::~AudioSource() { Stop(); }
std::wstring AudioSource::Status() { std::lock_guard<std::mutex> l(status_m_); return status_; }
void AudioSource::SetStatus(const std::wstring& s) { std::lock_guard<std::mutex> l(status_m_); status_ = s; }

HRESULT AudioSource::Start(Kind kind, const Settings& s, std::function<DWORD()> target) {
    kind_ = kind; s_ = s; target_ = std::move(target);
    rate_ = s.sample_rate == 44100 ? 44100 : 48000;
    run_ = true;
    th_ = std::thread([this] { Loop(); });
    return S_OK;
}

void AudioSource::Stop() {
    run_ = false;
    if (th_.joinable()) th_.join();
}

const char* AudioSource::Name() const { return kind_ == kSystem ? "system" : kind_ == kMic ? "mic" : "app"; }

void AudioSource::Loop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    // Device unplugged / default changed / app closed: retry instead of dying; video keeps recording either way.
    while (run_) {
        HRESULT hr = Run();
        if (run_ && FAILED(hr)) { Log("%s audio stopped (0x%08lx), retrying in 2 s", Name(), (unsigned long)hr); }
        for (int i = 0; i < 20 && run_; i++) { Sleep(100); KeepContinuous(); }
    }
    monitor_.reset();
    aac_.Reset();
    CoUninitialize();
}

void AudioSource::SetGate(bool on, int db) { gate_on_ = on; gate_thr_ = std::pow(10.f, db / 20.f); }

// Volume, push-to-talk and noise gate, in place on 16-bit stereo; also feeds the level meters.
void AudioSource::Process(int16_t* pcm, UINT32 frames) {
    float g = gain_;
    if (ptt_mode && !ptt_down_) g = 0;
    const bool gate = gate_on_;
    const float thr = gate_thr_, att = 1 - std::exp(-1.f / (rate_ * 0.005f)), rel = 1 - std::exp(-1.f / (rate_ * 0.15f));
    float sum = 0, pk = 0;
    for (UINT32 i = 0; i < frames; i++) {
        float l = pcm[i * 2] / 32768.f, r = pcm[i * 2 + 1] / 32768.f, a = std::max(std::fabs(l), std::fabs(r));
        float target = 1;
        if (gate) { env_ += (a - env_) * (a > env_ ? att : rel); target = env_ > thr ? 1.f : 0.f; }
        gate_gain_ += (target - gate_gain_) * (target > gate_gain_ ? att * 4 : rel);
        float k = g * gate_gain_;
        l = std::clamp(l * k, -1.f, 1.f); r = std::clamp(r * k, -1.f, 1.f);
        pcm[i * 2] = (int16_t)(l * 32767); pcm[i * 2 + 1] = (int16_t)(r * 32767);
        sum += l * l + r * r; pk = std::max(pk, std::max(std::fabs(l), std::fabs(r)));
    }
    float rms = frames ? std::sqrt(sum / (frames * 2)) : 0;
    level = std::min(1.f, rms * 2.5f);
    peak_hold_ = std::max(pk, peak_hold_ * 0.92f);
    peak = peak_hold_;
}

// "Listen to microphone": the processed mic goes to the default output, with a small buffer (~40 ms).
struct AudioSource::Monitor {
    ComPtr<IAudioClient> ac;
    ComPtr<IAudioRenderClient> rc;
    UINT32 cap = 0;
    bool Open(UINT32 rate) {
        ComPtr<IMMDeviceEnumerator> en; ComPtr<IMMDevice> dev;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) ||
            FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) ||
            FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)ac.GetAddressOf()))) return false;
        WAVEFORMATEX wf{WAVE_FORMAT_PCM, (WORD)kCh, rate, rate * kCh * 2, (WORD)(kCh * 2), 16, 0};
        if (FAILED(ac->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 400000, 0, &wf, nullptr)) ||
            FAILED(ac->GetService(IID_PPV_ARGS(&rc)))) return false;
        ac->GetBufferSize(&cap);
        return SUCCEEDED(ac->Start());
    }
    void Write(const int16_t* pcm, UINT32 frames) {
        UINT32 pad = 0; ac->GetCurrentPadding(&pad);
        UINT32 n = std::min(frames, cap - pad);
        BYTE* d;
        if (n && SUCCEEDED(rc->GetBuffer(n, &d))) { memcpy(d, pcm + (frames - n) * kCh, n * kCh * 2); rc->ReleaseBuffer(n, 0); }
    }
    ~Monitor() { if (ac) ac->Stop(); }
};

HRESULT AudioSource::Feed(const int16_t* pcm, UINT32 frames) {
    ComPtr<IMFMediaBuffer> b; HR(MFCreateMemoryBuffer(frames * kCh * 2, &b));
    BYTE* d; HR(b->Lock(&d, nullptr, nullptr));
    if (pcm) {
        memcpy(d, pcm, frames * kCh * 2);
        Process((int16_t*)d, frames);
        if (kind_ == kMic && monitor_on) {
            if (!monitor_) { monitor_ = std::make_unique<Monitor>(); if (!monitor_->Open(rate_)) { Log("mic monitoring: no output device"); monitor_on = false; monitor_.reset(); } }
            if (monitor_) monitor_->Write((const int16_t*)d, frames);
        } else if (monitor_) monitor_.reset();
    } else { memset(d, 0, frames * kCh * 2); level = 0; peak_hold_ *= 0.92f; peak = peak_hold_; }
    b->Unlock(); b->SetCurrentLength(frames * kCh * 2);
    ComPtr<IMFSample> smp; HR(MFCreateSample(&smp)); smp->AddBuffer(b.Get());
    smp->SetSampleTime(start_ + written_ * 10000000 / rate_ + (int64_t)sync_ms * 10000);
    smp->SetSampleDuration((int64_t)frames * 10000000 / rate_);
    written_ += frames;
    HR(aac_->ProcessInput(0, smp.Get(), 0));
    for (;;) {
        MFT_OUTPUT_STREAM_INFO si{}; aac_->GetOutputStreamInfo(0, &si);
        ComPtr<IMFMediaBuffer> ob; HR(MFCreateMemoryBuffer(si.cbSize ? si.cbSize : 8192, &ob));
        ComPtr<IMFSample> os; HR(MFCreateSample(&os)); os->AddBuffer(ob.Get());
        MFT_OUTPUT_DATA_BUFFER odb{}; odb.pSample = os.Get();
        DWORD st = 0;
        HRESULT hr = aac_->ProcessOutput(0, 1, &odb, &st);
        if (odb.pEvents) odb.pEvents->Release();
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return S_OK;
        HR(hr);
        auto p = std::make_shared<Packet>();
        os->GetSampleTime(&p->pts);
        if (FAILED(os->GetSampleDuration(&p->dur))) p->dur = 1024 * 10000000LL / rate_;
        p->key = true;
        BYTE* od; DWORD len; HR(ob->Lock(&od, nullptr, &len)); hr = track.Put(*p, od, len); ob->Unlock(); HR(hr);
        if (stats) stats->audio_packets++;
        track.Push(std::move(p), ReplayWindow(s_, 3));
    }
}

// Keeps the track continuous with silence while nothing is captured (quiet loopback, no game/Discord running).
void AudioSource::KeepContinuous() {
    if (!aac_) return;
    int64_t lag = Now100ns() - 500000 - (start_ + written_ * 10000000 / rate_);
    if (lag > kResync * 2) Feed(nullptr, (UINT32)(lag * rate_ / 10000000));
}

HRESULT AudioSource::EnsureEncoder() {
    if (aac_) return S_OK;
    MFT_REGISTER_TYPE_INFO in{MFMediaType_Audio, MFAudioFormat_PCM}, out{MFMediaType_Audio, MFAudioFormat_AAC};
    IMFActivate** acts = nullptr; UINT32 n = 0;
    HR(MFTEnumEx(MFT_CATEGORY_AUDIO_ENCODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, &in, &out, &acts, &n));
    HRESULT hr = n ? acts[0]->ActivateObject(IID_PPV_ARGS(&aac_)) : MF_E_NOT_FOUND;
    for (UINT32 i = 0; i < n; i++) acts[i]->Release();
    CoTaskMemFree(acts);
    HR(hr);
    ComPtr<IMFMediaType> it, ot;
    HR(MFCreateMediaType(&it));
    it->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); it->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    it->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16); it->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate_);
    it->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, kCh); it->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, kCh * 2);
    it->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, rate_ * kCh * 2);
    HR(MFCreateMediaType(&ot));
    ot->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); ot->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    ot->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16); ot->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate_);
    ot->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, kCh);
    // MS AAC encoder accepts 96/128/160/192 kbps.
    int kbps = s_.audio_kbps >= 192 ? 192 : s_.audio_kbps >= 160 ? 160 : s_.audio_kbps >= 128 ? 128 : 96;
    ot->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kbps * 1000 / 8);
    ot->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
    HR(aac_->SetInputType(0, it.Get(), 0));
    HR(aac_->SetOutputType(0, ot.Get(), 0));
    ComPtr<IMFMediaType> cur; HR(aac_->GetOutputCurrentType(0, &cur));  // carries the AudioSpecificConfig for the muxer
    { std::lock_guard<std::mutex> l(track.type_m); track.type = cur; }
    aac_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    start_ = Now100ns(); written_ = 0;
    return S_OK;
}

HRESULT AudioSource::Run() {
    HR(EnsureEncoder());   // the track exists (silent) even before a device/app is available
    ComPtr<IAudioClient> ac;
    DWORD pid = 0;
    WAVEFORMATEX wf{WAVE_FORMAT_PCM, (WORD)kCh, rate_, rate_ * kCh * 2, (WORD)(kCh * 2), 16, 0};
    // System audio on the default output: everything except TAO's own processes (its clip sound, previews, mic
    // listen-back), via process loopback in exclude mode. A chosen device, or an older Windows: plain device loopback.
    bool all_but_tao = kind_ == kSystem && s_.out_device.empty();
    if (kind_ == kProcess || all_but_tao) {
        pid = kind_ == kProcess ? (target_ ? target_() : 0) : GetCurrentProcessId();
        if (!pid) { SetStatus(L"waiting for the app to start"); return S_OK; }   // nothing to capture yet: Loop pads silence and retries
        AUDIOCLIENT_ACTIVATION_PARAMS ap{AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK,
                                         {pid, all_but_tao ? PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE : PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE}};
        PROPVARIANT pv; PropVariantInit(&pv); pv.vt = VT_BLOB; pv.blob.cbSize = sizeof ap; pv.blob.pBlobData = (BYTE*)&ap;
        auto* done = new ActivateDone();
        ComPtr<IActivateAudioInterfaceAsyncOperation> op;
        HRESULT hr = ActivateAudioInterfaceAsync(kProcessLoopbackDevice, __uuidof(IAudioClient), &pv, done, &op);
        if (SUCCEEDED(hr)) {
            WaitForSingleObject(done->ev, 5000);
            HRESULT ar = E_FAIL; ComPtr<IUnknown> unk;
            hr = op->GetActivateResult(&ar, &unk);
            if (SUCCEEDED(hr)) hr = ar;
            if (SUCCEEDED(hr)) hr = unk.As(&ac);
        }
        done->Release();
        if (SUCCEEDED(hr)) hr = ac->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
                                               2000000, 0, &wf, nullptr);
        if (FAILED(hr) && kind_ == kProcess) { SetStatus(L"not supported on this Windows version (needs Windows 10 2004+)"); return hr; }
        if (FAILED(hr)) { Log("system audio: process loopback unavailable (0x%08lx), recording the device", (unsigned long)hr); ac.Reset(); }
    }
    if (!ac) {
        ComPtr<IMMDeviceEnumerator> en;
        HR(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)));
        ComPtr<IMMDevice> dev;
        bool loop = kind_ == kSystem;
        const std::wstring& want = loop ? s_.out_device : s_.mic_device;
        if (want.empty() || FAILED(en->GetDevice(want.c_str(), &dev)))  // chosen device gone: fall back to the Windows default
            HR(en->GetDefaultAudioEndpoint(loop ? eRender : eCapture, loop ? eConsole : eCommunications, &dev));
        HR(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)ac.GetAddressOf()));
        bool voice = kind_ == kMic && (s_.noise_suppress || s_.echo_cancel);
        if (voice) {   // Windows' communications processing: noise suppression / echo cancellation where the PC provides them
            ComPtr<IAudioClient2> ac2;
            if (SUCCEEDED(ac.As(&ac2))) {
                AudioClientProperties pr{sizeof pr, FALSE, AudioCategory_Communications, AUDCLNT_STREAMOPTIONS_NONE};
                ac2->SetClientProperties(&pr);
            }
        }
        // Ask WASAPI itself to resample/downmix to stereo s16: works for 7.1 or 16 kHz mics with no conversion code.
        DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY |
                      (loop ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0);
        HR(ac->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 2000000, 0, &wf, nullptr));
        if (voice) {
            std::wstring st;
            ComPtr<IAudioEffectsManager> fx;
            if (SUCCEEDED(ac->GetService(kIID_IAudioEffectsManager, (void**)fx.GetAddressOf()))) {
                AUDIO_EFFECT* e = nullptr; UINT32 n = 0;
                if (SUCCEEDED(fx->GetAudioEffects(&e, &n))) {
                    bool ns = false, aec = false;
                    for (UINT32 i = 0; i < n; i++) {
                        bool is_ns = IsEqualGUID(e[i].id, kEffectNS), is_aec = IsEqualGUID(e[i].id, kEffectAEC);
                        if (!is_ns && !is_aec) continue;
                        bool want_on = is_ns ? s_.noise_suppress : s_.echo_cancel;
                        if (e[i].canSetState) fx->SetAudioEffectState(e[i].id, want_on ? AUDIO_EFFECT_STATE_ON : AUDIO_EFFECT_STATE_OFF);
                        if (is_ns) ns = true; else aec = true;
                    }
                    CoTaskMemFree(e);
                    st = std::wstring(ns ? L"noise suppression available" : L"no noise suppression on this mic") + L", " +
                         (aec ? L"echo cancellation available" : L"no echo cancellation on this mic");
                }
            }
            SetStatus(st.empty() ? L"Windows voice processing is on (your audio driver decides which effects run)" : st);
            Log("mic voice processing: %ls", Status().c_str());
        } else if (kind_ == kMic) SetStatus(L"");
    }
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HR(ac->SetEventHandle(ev));
    ComPtr<IAudioCaptureClient> cap;
    HR(ac->GetService(IID_PPV_ARGS(&cap)));
    HR(ac->Start());
    if (kind_ == kProcess) SetStatus(L"recording");
    Log("%s audio capturing (%u Hz%ls)", Name(), rate_, pid ? (L", pid " + std::to_wstring(pid)).c_str() : L"");
    HRESULT hr = S_OK;
    int64_t last_check = Now100ns();
    while (run_ && SUCCEEDED(hr)) {
        WaitForSingleObject(ev, 20);
        UINT32 next = 0;
        while (SUCCEEDED(hr = cap->GetNextPacketSize(&next)) && next) {
            BYTE* data; UINT32 frames; DWORD fl; UINT64 devpos, qpc;
            if (FAILED(hr = cap->GetBuffer(&data, &frames, &fl, &devpos, &qpc))) break;
            int64_t pkt = (fl & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) || !qpc ? Now100ns() - (int64_t)frames * 10000000 / rate_ : QpcTo100ns((int64_t)qpc);
            int64_t expect = start_ + written_ * 10000000 / rate_;
            const int16_t* pcm = (fl & AUDCLNT_BUFFERFLAGS_SILENT) ? nullptr : (const int16_t*)data;
            UINT32 skip = 0;
            if (pkt - expect > kResync) Feed(nullptr, (UINT32)((pkt - expect) * rate_ / 10000000));       // gap: pad silence
            else if (expect - pkt > kResync) skip = (UINT32)std::min<int64_t>(frames, (expect - pkt) * rate_ / 10000000);  // drift: drop overlap
            if (frames > skip) Feed(pcm ? pcm + skip * kCh : nullptr, frames - skip);
            cap->ReleaseBuffer(frames);
        }
        KeepContinuous();   // loopback delivers nothing while the PC is silent
        if (kind_ == kProcess && Now100ns() - last_check > 20000000) {   // the app closed or another game started: re-target
            last_check = Now100ns();
            if ((target_ ? target_() : 0) != pid) break;
        }
    }
    ac->Stop();
    CloseHandle(ev);
    return FAILED(hr) ? hr : S_OK;
}

std::vector<std::pair<std::wstring, std::wstring>> ListAudioDevices(bool capture) {
    std::vector<std::pair<std::wstring, std::wstring>> out;
    ComPtr<IMMDeviceEnumerator> en; ComPtr<IMMDeviceCollection> col; UINT n = 0;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) ||
        FAILED(en->EnumAudioEndpoints(capture ? eCapture : eRender, DEVICE_STATE_ACTIVE, &col)) || FAILED(col->GetCount(&n)))
        return out;
    for (UINT i = 0; i < n; i++) {
        ComPtr<IMMDevice> d; ComPtr<IPropertyStore> ps; LPWSTR id = nullptr;
        if (FAILED(col->Item(i, &d)) || FAILED(d->GetId(&id))) continue;
        std::wstring name = L"Audio device";
        if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps))) {
            PROPVARIANT v; PropVariantInit(&v);
            if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR) name = v.pwszVal;
            PropVariantClear(&v);
        }
        out.push_back({id, name});
        CoTaskMemFree(id);
    }
    return out;
}
