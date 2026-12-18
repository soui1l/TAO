// Clip sound: a short built-in chime, or the user's own file (MP3/WAV/M4A, max 5 s, copied next to TAO.exe).
// Played with PlaySound from TAO's own process; the system-audio track leaves TAO's sounds out (src/audio.cpp).
#include "app.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmsystem.h>
#include <algorithm>
#include <cmath>

namespace {
std::vector<uint8_t> g_wav;   // what PlaySound is given (kept alive while it plays)
std::wstring g_key;           // file + volume the cached WAV was made for
constexpr double kPi = 3.14159265358979;

// Two soft notes a fifth apart (G5 then D6), ~0.3 s.
std::vector<int16_t> Chime(uint32_t rate) {
    std::vector<int16_t> pcm(rate * 32 / 100);
    auto note = [](double t, double f, double start, double len) {
        double u = t - start;
        if (u < 0) return 0.0;
        double env = std::min(1.0, u / 0.006) * std::exp(-u / len * 4);
        return (std::sin(2 * kPi * f * u) + 0.25 * std::sin(4 * kPi * f * u)) * env;
    };
    for (size_t i = 0; i < pcm.size(); i++) {
        double t = (double)i / rate, s = 0.5 * note(t, 783.99, 0, 0.18) + 0.5 * note(t, 1174.66, 0.09, 0.22);
        pcm[i] = (int16_t)std::clamp(s * 0.55 * 32767, -32767.0, 32767.0);
    }
    return pcm;
}

// Any file Windows can decode -> 16-bit PCM at its own rate/channels (at most 6 s read).
bool Decode(const std::wstring& path, std::vector<int16_t>* pcm, uint32_t* rate, uint32_t* ch, double* secs) {
    ComPtr<IMFSourceReader> r;
    if (FAILED(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &r))) return false;
    PROPVARIANT pv; PropVariantInit(&pv);
    if (SUCCEEDED(r->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &pv))) *secs = pv.uhVal.QuadPart / 1e7;
    PropVariantClear(&pv);
    r->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
    if (FAILED(r->SetStreamSelection(MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE))) return false;
    ComPtr<IMFMediaType> t; MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM); t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    if (FAILED(r->SetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, t.Get()))) return false;
    ComPtr<IMFMediaType> cur;
    if (FAILED(r->GetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, &cur))) return false;
    *rate = MFGetAttributeUINT32(cur.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
    *ch = MFGetAttributeUINT32(cur.Get(), MF_MT_AUDIO_NUM_CHANNELS, 2);
    pcm->clear();
    while (pcm->size() < (size_t)*rate * *ch * 6) {
        DWORD flags = 0; ComPtr<IMFSample> s;
        if (FAILED(r->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, nullptr, &flags, nullptr, &s)) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) break;
        if (!s) continue;
        ComPtr<IMFMediaBuffer> b; BYTE* d; DWORD n;
        if (FAILED(s->ConvertToContiguousBuffer(&b)) || FAILED(b->Lock(&d, nullptr, &n))) break;
        pcm->insert(pcm->end(), (int16_t*)d, (int16_t*)(d + (n & ~1u)));
        b->Unlock();
    }
    if (*secs <= 0 && *rate && *ch) *secs = (double)pcm->size() / *rate / *ch;
    return !pcm->empty();
}

void BuildWav(const std::vector<int16_t>& pcm, uint32_t rate, uint16_t ch, float vol) {
    uint32_t bytes = (uint32_t)(pcm.size() * 2);
    g_wav.assign(44 + bytes, 0);
    auto put32 = [&](size_t at, uint32_t v) { memcpy(&g_wav[at], &v, 4); };
    auto put16 = [&](size_t at, uint16_t v) { memcpy(&g_wav[at], &v, 2); };
    memcpy(&g_wav[0], "RIFF", 4); put32(4, 36 + bytes); memcpy(&g_wav[8], "WAVEfmt ", 8);
    put32(16, 16); put16(20, 1); put16(22, ch); put32(24, rate); put32(28, rate * ch * 2); put16(32, (uint16_t)(ch * 2)); put16(34, 16);
    memcpy(&g_wav[36], "data", 4); put32(40, bytes);
    int16_t* out = (int16_t*)&g_wav[44];
    for (size_t i = 0; i < pcm.size(); i++) out[i] = (int16_t)std::clamp(pcm[i] * vol, -32767.f, 32767.f);
}
}  // namespace

bool CheckSoundFile(const std::wstring& path, double* secs) {
    std::vector<int16_t> pcm; uint32_t rate = 0, ch = 0; *secs = 0;
    return Decode(path, &pcm, &rate, &ch, secs);
}

void PlayClipSound(const Settings& s) {
    if (!s.clip_sound) return;
    std::wstring key = s.clip_sound_file + L"|" + std::to_wstring(s.clip_sound_vol);
    if (key != g_key || g_wav.empty()) {
        PlaySoundW(nullptr, nullptr, 0);   // stop anything still playing from the old buffer
        std::vector<int16_t> pcm; uint32_t rate = 48000, ch = 1; double secs = 0;
        if (s.clip_sound_file.empty() || !Decode(s.clip_sound_file, &pcm, &rate, &ch, &secs) || secs > 5.5) {
            if (!s.clip_sound_file.empty()) Log("clip sound %ls unusable, playing the built-in one", s.clip_sound_file.c_str());
            rate = 48000; ch = 1; pcm = Chime(rate);
        }
        BuildWav(pcm, rate, (uint16_t)ch, std::clamp(s.clip_sound_vol, 0, 100) / 100.f);
        g_key = key;
    }
    PlaySoundW((LPCWSTR)g_wav.data(), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}
