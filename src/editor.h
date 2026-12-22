// Built-in editor engine: non-destructive projects (originals are never modified), GPU-decoded preview, and export
// through the hardware encoder. Decoding/encoding use Media Foundation (built into Windows); compositing (crop, scale,
// colour, text, transitions) uses Direct2D on the GPU. The same Compose() draws the preview and the exported frames,
// so what you see is what you export.
#pragma once
#include "common.h"
#include <d2d1_3.h>
#include <dwrite.h>

struct Segment { std::wstring src; double in = 0, out = 0; float speed = 1; };        // seconds in the source file
struct TextItem {
    std::wstring text = L"Text";
    double start = 0, end = 3;                       // output timeline seconds
    float x = 0.5f, y = 0.85f, size = 0.07f;         // centre position (0..1 of the frame), height as a fraction of the frame
    uint32_t color = 0xFFFFFF;
    bool box = true;                                  // dark backing box for readability
};
struct Project {
    std::vector<Segment> segs;
    std::vector<TextItem> texts;
    std::vector<double> marks;                       // bookmarks shown on the timeline (output seconds)
    float crop_l = 0, crop_t = 0, crop_r = 0, crop_b = 0;   // fraction of the source removed from each edge
    int aspect = 0;                                   // 0 source, 1 16:9, 2 9:16, 3 1:1, 4 4:3, 5 21:9 (centred crop)
    float vol[4] = {1, 1, 1, 1};                      // per audio track of the source clips
    bool mute[4] = {};
    float fade_in = 0, fade_out = 0;                  // audio + video fade at the very start/end (seconds)
    std::wstring music;                               // background music file (any format Windows can decode)
    float music_vol = 0.4f;
    double music_offset = 0;                          // where in the song to start (seconds)
    int transition = 0;                               // between segments: 0 cut, 1 fade through black, 2 crossfade
    float trans_dur = 0.5f;
    float brightness = 0, contrast = 0, saturation = 0;  // -1..1
    int filter = 0;                                   // 0 none, 1 black & white, 2 sepia, 3 vivid, 4 cinematic
    double SegStart(size_t i) const;                  // where segment i begins on the output timeline
    double SegDur(size_t i) const { return segs[i].speed > 0 ? (segs[i].out - segs[i].in) / segs[i].speed : 0; }
    double Duration() const;
    int Active(double t, int* second = nullptr, float* mix = nullptr) const;  // segment(s) visible at t (crossfade: two)
    void SourceRect(int sw, int sh, D2D1_RECT_F* r) const;  // the part of the source that is shown (crop + aspect)
};

struct SourceInfo { double duration = 0; int width = 0, height = 0; float fps = 0; int audio_tracks = 0; int64_t mtime = 0; };   // mtime: the file's, when probed
bool ProbeSource(const std::wstring& path, SourceInfo* out);
// Last write time of a file, 0 if it is gone. tao reuses names ("Roblox 1" after "Roblox 1" was deleted), so anything
// remembered per file name is checked against this: a different time is a different clip.
int64_t FileTime(const std::wstring& path);

// Draws one output frame: frame bitmap(s) of the active segment(s), colour/filter, transition, fades and text.
void Compose(ID2D1DeviceContext* dc, IDWriteFactory* dw, const Project& p, double t, D2D1_RECT_F out, ID2D1Bitmap* a, int aw, int ah,
             ID2D1Bitmap* b, int bw, int bh);

// Preview: decodes the frame for the playhead on a background thread at preview size; plays mixed audio.
class Player {
public:
    ~Player() { Close(); }
    void SetProject(const Project& p);
    void Play();
    void Pause();
    bool Playing() const { return playing_; }
    bool Running() const { return run_; }     // false after Close
    void Seek(double t);
    double Time() const;
    // Latest decoded frames (a = main segment, b = crossfade partner); true if they changed since the last call.
    bool Take(std::vector<uint8_t>* a, int* aw, int* ah, std::vector<uint8_t>* b, int* bw, int* bh);
    void Close();
    inline static std::atomic<int> frames{0};   // shown so far by any player (the memory test checks playback keeps up)
    std::function<void()> on_frame;   // called from the decode thread when a new frame is ready (UI redraw)
private:
    void VideoLoop();
    void AudioLoop();
    Project p_;
    std::mutex m_;
    std::condition_variable cv_;
    std::thread vth_, ath_;
    std::atomic<bool> run_{false}, playing_{false};
    std::atomic<int64_t> seek_gen_{0};
    double t0_ = 0;            // output time when play started / seek position
    int64_t qpc0_ = 0;         // Now100ns() when play started
    std::vector<uint8_t> fa_, fb_;
    int faw_ = 0, fah_ = 0, fbw_ = 0, fbh_ = 0;
    bool fresh_ = false;
    int64_t proj_gen_ = 0;
};

struct ExportSettings {
    int width = 0, height = 0;      // 0 = the shown (cropped) source size
    int fps = 0;                    // 0 = source frame rate
    int kbps = 0;                   // 0 = automatic for the size
    std::wstring codec = L"h264";
    bool mix_audio = true;          // one mixed stereo track (what Discord/phones play) vs keep tracks separate
    double from = 0, to = -1;       // export a section of the timeline (-1 = to the end)
    std::wstring path;
};
class ExportJob {
public:
    std::atomic<float> progress{0};
    std::atomic<bool> done{false}, failed{false}, cancel{false};
    std::wstring path, name, error;
};
std::shared_ptr<ExportJob> StartExport(const Project& p, const ExportSettings& s);
// Compress: settings that fit `dur` seconds under limit_bytes. Spends the whole budget: the highest bitrate that fits
// (never more than the original had), and a smaller picture / frame rate only when that bitrate would look blocky.
// cw x ch / fps: the shown size and frame rate; src_kbps: the original's bitrate (0 = unknown).
ExportSettings CompressSettings(double dur, int cw, int ch, double fps, double src_kbps, double limit_bytes);
std::vector<std::shared_ptr<ExportJob>> ExportJobs();
// Audio peaks of a file for the timeline (one value per 10 ms, 0..1), computed once in the background; empty until ready.
std::shared_ptr<const std::vector<float>> Waveform(const std::wstring& path);
// Timeline filmstrip: small BGRA frames spread evenly over the clip (empty = that frame failed). nullptr until decoded, which a
// paused Player that has the clip in its project does.
struct Film { int w = 0, h = 0; std::vector<std::vector<uint8_t>> frames; };
std::shared_ptr<const Film> Filmstrip(const std::wstring& path, double duration);
// Save/load a project next to the app's data (keyed by the first clip), so edits survive closing TAO.
void SaveProject(const Project& p, const std::wstring& key);
bool LoadProject(const std::wstring& key, Project* p);
