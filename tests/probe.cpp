// Prints a clip's real parameters (codec, size, fps, duration, bitrate, audio tracks) using Windows' demuxer.
//   probe.exe clip.mp4
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <cstdio>
using Microsoft::WRL::ComPtr;

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) return 2;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    ComPtr<IMFSourceReader> r;
    if (FAILED(MFCreateSourceReaderFromURL(argv[1], nullptr, &r))) { puts("open failed"); return 1; }
    PROPVARIANT pv; PropVariantInit(&pv);
    r->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &pv);
    double dur = pv.uhVal.QuadPart / 1e7;
    WIN32_FILE_ATTRIBUTE_DATA fa; GetFileAttributesExW(argv[1], GetFileExInfoStandard, &fa);
    double mb = (((ULONGLONG)fa.nFileSizeHigh << 32) | fa.nFileSizeLow) / 1e6;
    printf("{\"duration_s\":%.2f,\"size_mb\":%.2f,\"total_mbps\":%.2f,\"streams\":[", dur, mb, mb * 8 / dur);
    for (DWORD i = 0;; i++) {
        ComPtr<IMFMediaType> t;
        if (FAILED(r->GetNativeMediaType(i, 0, &t))) break;
        GUID major, sub; t->GetGUID(MF_MT_MAJOR_TYPE, &major); t->GetGUID(MF_MT_SUBTYPE, &sub);
        char cc[5] = {(char)(sub.Data1 & 255), (char)(sub.Data1 >> 8 & 255), (char)(sub.Data1 >> 16 & 255), (char)(sub.Data1 >> 24), 0};
        if (major == MFMediaType_Video) {
            UINT32 w = 0, h = 0, n = 0, d = 1, br = 0; MFGetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, &w, &h);
            MFGetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, &n, &d); t->GetUINT32(MF_MT_AVG_BITRATE, &br);
            printf("%s{\"video\":\"%s\",\"size\":\"%ux%u\",\"fps\":%.2f,\"declared_kbps\":%u}", i ? "," : "", sub.Data1 == 0x31435641 ? "H264" : cc, w, h, (double)n / d, br / 1000);
        } else if (major == MFMediaType_Audio) {
            UINT32 rate = 0, ch = 0, bps = 0; t->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate); t->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch);
            t->GetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, &bps);
            printf("%s{\"audio\":\"%s\",\"rate\":%u,\"channels\":%u,\"kbps\":%u}", i ? "," : "", sub == MFAudioFormat_AAC ? "AAC" : cc, rate, ch, bps * 8 / 1000);
        }
    }
    puts("]}");
    return 0;
}
