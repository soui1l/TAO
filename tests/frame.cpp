// Decodes one frame of a clip with Windows' decoder and writes a BMP: proves the picture, not just the container.
//   frame.exe clip.mp4 out.bmp [seconds]
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
using Microsoft::WRL::ComPtr;

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) return 2;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    ComPtr<IMFAttributes> a; MFCreateAttributes(&a, 1);
    a->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    ComPtr<IMFSourceReader> r;
    if (FAILED(MFCreateSourceReaderFromURL(argv[1], a.Get(), &r))) { puts("open failed"); return 1; }
    ComPtr<IMFMediaType> t; MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    if (FAILED(r->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, t.Get()))) { puts("no decoder"); return 1; }
    ComPtr<IMFMediaType> cur; r->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur);
    UINT32 w, h; MFGetAttributeSize(cur.Get(), MF_MT_FRAME_SIZE, &w, &h);
    PROPVARIANT pos; PropVariantInit(&pos); pos.vt = VT_I8; pos.hVal.QuadPart = (LONGLONG)((argc > 3 ? _wtof(argv[3]) : 2.0) * 1e7);
    r->SetCurrentPosition(GUID_NULL, pos);
    ComPtr<IMFSample> s; DWORD idx, flags; LONGLONG ts;
    while (!s) { if (FAILED(r->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &idx, &flags, &ts, &s)) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) { puts("no frame"); return 1; } }
    ComPtr<IMFMediaBuffer> b; s->ConvertToContiguousBuffer(&b);
    BYTE* d; DWORD len; b->Lock(&d, nullptr, &len);
    BITMAPFILEHEADER fh{0x4D42, (DWORD)(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) + w * h * 4), 0, 0, sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER)};
    BITMAPINFOHEADER ih{sizeof ih, (LONG)w, -(LONG)h, 1, 32, BI_RGB};
    FILE* f = _wfopen(argv[2], L"wb");
    fwrite(&fh, sizeof fh, 1, f); fwrite(&ih, sizeof ih, 1, f); fwrite(d, 1, w * h * 4, f); fclose(f);
    b->Unlock();
    printf("%ux%u frame at %.2fs written\n", w, h, ts / 1e7);
    return 0;
}
