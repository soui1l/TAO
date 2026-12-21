# Benchmarks

Nothing here is estimated. Every number comes from a script in `bench/` that anyone can rerun, and raw results are kept
next to the scripts with the date in the file name.

## 1. C++ vs Rust (language choice)

`bench/lang/run.ps1`: the same capture loop (Desktop Duplication → GPU VideoProcessor → NV12 1080p) in C++ and in Rust,
5 alternating runs × 20 s each, same animated screen content, same LLVM backend. Result: no measurable difference
(full table in `bench/lang/results.md`). Decision: C++.

## 2. tone deaf vs Medal (side by side)

`bench/medal/run.ps1`

**Setup, identical for both:**
- Same PC, same session, same synthetic game kept running the whole time.
- Recording settings matched to what Medal *actually* produced on this PC (read from a Medal clip with `tests/probe.cpp`,
  not from the settings screen): **HEVC, 1280×720, 60 fps, ~6.3 Mbps, 15 s buffer, primary monitor, NVIDIA encoder**.
- Medal in its "Screen Recording" mode (records the primary monitor, same as tone deaf). Its recording is verified, not
  assumed: the harness waits until Medal's processes are actually using the GPU video encoder.
- Medal's window is minimized during measurement so it doesn't cover the game.

**The game:** `TaoBenchGame` (`bench/medal/loadgame.cpp`), D3D11, borderless fullscreen on the primary monitor,
uncapped FPS with tearing, GPU-bound shader. It logs every frame's timestamp. GPU-bound and uncapped is the harshest
case for a recorder: any GPU time it steals shows up directly as lost FPS.

**Sequence:** 60 s warm-up (a laptop's clocks drop as it heats up), then `baseline, tone deaf, baseline, Medal, baseline`
per round. Each recorder phase is compared with the average of the baselines just before and after it, which cancels
the thermal drift (in the first trial run the baseline drifted 171 → 158 FPS on its own).

**Measured per phase:**
- Game: average FPS, 1% low FPS, worst frame, stutters (frames taking > 2.5× the median and > 8 ms longer).
- Recorder: CPU time of **all** its processes (% of the whole machine), private memory and working set summed over
  all its processes, GPU 3D and video-encoder engine utilization from Windows' per-process "GPU Engine" counters.

**Limits of this test (be honest about them):**
- A synthetic game, not a real one. Real-game test procedure below.
- Medal used HEVC with variable bitrate and variable frame rate; tone deaf uses HEVC with constant bitrate and constant
  frame rate at the same average bitrate. Encoder work is comparable but not identical.
- Medal recorded 6 audio tracks, tone deaf 2 (system + mic).
- One laptop (RTX 4050 Laptop + Intel UHD). AMD and Intel-only GPUs are untested.

### Results

Run on 2026-12-17: i5-13420H, RTX 4050 Laptop GPU (primary 2560×1440 @ 279 Hz) + Intel UHD, Windows 11 build 26300,
Medal recorder 2651.4511.1. Full per-phase table: `bench/medal/results-20261217-1402.md`.

| | tone deaf | Medal | tone deaf vs Medal |
|---|---|---|---|
| CPU, all processes (% of whole machine) | **0.75%** | 2.72% | **72% less** |
| RAM private, all processes | **130 MB** | 1,331 MB | **90% less** |
| Working set | **99 MB** | 1,308 MB | 92% less |
| Processes | **1** | 8 | |
| GPU 3D engine | **0.39%** | 4.13% | |
| GPU video encoder | **3.2%** | 6.0% | |
| Game FPS cost | **12.9%** | 18.3% | 30% less impact |
| Game 1% low cost | **14.1%** | 60.1% | |
| Stutters in 60 s (> 2.5× median frame) | **0** | 13 (worst frame 96 ms) | |
| Recording frames dropped | **0 of 5,040** | not exposed | |

**Against the original targets:**
- 50% lower CPU than Medal: **met** (72% lower).
- 50% lower RAM than Medal: **met** (90% lower).
- "100× fewer capture-related frame drops": tone deaf had 0 stutters and 0 dropped recording frames vs Medal's 13 stutters.
  A ratio against zero isn't meaningful; it needs hour-long runs to put a number on it.
- "Virtually unnoticeable": **not yet** in this worst case. The next section explains where the 12.9% goes.

### Where tone deaf's remaining FPS cost comes from

`bench/medal/composition.ps1`, same game, 2 rounds (`bench/medal/composition-*.md`):

| | Game FPS cost |
|---|---|
| Something merely *holding* a screen duplication (no conversion, no encoding) | **9.1%** |
| Full tone deaf | 12.3% |

About 3/4 of the cost is Windows compositing the game through DWM because the screen is being duplicated (the game
loses "independent flip"). Any screen recorder pays it, Medal's screen mode included. tone deaf's own pipeline adds about
3 points. The fix is game capture (copying the game's back buffer at Present, like OBS "game capture"), now built:
see the next section. Real games that are CPU-bound or frame-capped will see less of this than an uncapped GPU-bound
synthetic load.

## 3. Game capture vs screen capture

`bench/medal/run.ps1 -GameCapture -SkipMedal -Monitor 2 -Iterations 96 -Ini "codec=hevc;width=1280;height=720;video_kbps=6300;seconds=15"`

Same harness, same recording settings as section 2, but on **display 2** (the laptop panel, 1920×1080 @ 144 Hz, wired
to the **Intel UHD** iGPU), so the PC stayed usable on the main display. The game, tone deaf's converter and tone deaf's encoder
(Intel Quick Sync) therefore all share one small GPU that the game keeps at 100%. That is a much harsher case than
section 2's NVIDIA GPU with its separate NVENC chip. Medal was skipped (it was set to the main display).

The harness now rejects a phase if tone deaf's own report doesn't match it (a "tone deaf game" phase must report `source: game`
and a full frame count) and flags a phase as NOISY if the baselines on either side differ by more than 5%. Both rounds
of this run passed. Full table: `bench/medal/results-20261217-1720.md`.

| | Screen capture | Game capture | Change |
|---|---|---|---|
| Game FPS cost (baseline 148 FPS) | 22.1% | **9.8%** | **56% less** |
| Game 1% low cost (baseline 137 FPS) | 40.8% | **15.8%** | **61% less** |
| Stutters | 0 | 0 | |
| Recording frames dropped (encoder had no free input) | 31% | **8.5%** | |
| CPU, % of whole machine | 1.35% | 1.31% | same |
| RAM private | 198 MB | 202 MB | +4 MB (6 frame textures live in VRAM, not RAM) |
| tone deaf GPU 3D engine | 1.71% | 1.88% | |

**What the dropped frames mean:** a dropped frame is a repeated frame in the clip (the clip still has 60 fps and the
right length). Here they are the Intel encoder not getting enough GPU time from a game that saturates the same chip,
not a capture problem: with the game at a lighter load (390 FPS, `build\gt.ps1 -Iter 32`) the self-test passes with
1% dropped. On a GPU with a separate encoder chip (NVIDIA NVENC, section 2) the screen-capture run dropped 0 of 5,040.

**A design that was measured and rejected:** the first version handed frames over with a keyed mutex (OBS-style
lock). It cut the FPS cost too (16.0%), but the game's 1% low got *worse* than with screen capture (52% cost): the
game's GPU had to wait for tone deaf's read of the previous frame, and on the shared iGPU that wait sometimes lasted a whole
frame (about 5 stalls of ~15 ms per second, on tone deaf's 60 Hz rhythm). The fence handoff that replaced it never makes
either side wait (details in [ARCHITECTURE.md](ARCHITECTURE.md)). Rejected run: `bench/medal/results-20261217-1700-keyedmutex.md`.

**Not yet measured:** game capture on the NVIDIA display (needs the main screen for ~7 minutes: run the command above
with `-Monitor 1`, ideally without `-SkipMedal`, while away from the PC), and real games (section 4).

## 4. Real-game test (manual)

PresentMon (Intel, signed, in `tools\`) measures any game's frame times, but needs an **administrator** terminal:

```powershell
tools\PresentMon.exe --process_name YourGame.exe --output_file baseline.csv --timed 60 --terminate_after_timed
```

Run it three times in the same match/area: nothing recording, tone deaf recording, Medal recording. Compare average FPS and
the 99th-percentile frame time from the CSVs.
