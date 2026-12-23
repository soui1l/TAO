# tone deaf architecture

## The one idea everything follows

The part that runs while you game (the **recorder**) must be tiny, native, and never touch the CPU for pixels.
Everything heavy (library, editor, settings UI) lives in a **separate process that only exists while its window is open**.
Medal keeps 7 Electron processes plus an encoder process alive in the background (measured: 9 processes, ~1.3 GB private memory while recording). tone deaf's recorder is one 0.57 MB process.

## Recorder pipeline (built, working)

```
 chosen display (monitor=, 1 = main)               opted-in D3D11 game (game capture)
      │  Desktop Duplication (DuplicateOutput1)          │  tone-deaf-hook.dll: at Present, copy back buffer into
      │  ← GPU texture, no copy to RAM                   │  1 of 6 shared GPU textures + signal a shared fence
      │                                                  │  tone deaf takes the newest copy the fence says is finished
      └──────────────┬───────────────────────────────────┘  (neither side ever waits; duplication released)
                     ▼
 D3D11 VideoProcessor (GPU)                             ← scale to recording size + BGRA→NV12 + BT.709, letterbox, rotation
      ▼
 hardware encoder MFT (async)                           ← NVENC / AMD AMF / Intel QSV, picked on the SAME GPU as the monitor
      ▼  H.264 or HEVC packets (~25-80 KB each)
 Ring (RAM)  ◄── AAC packets ◄── AAC MFT ◄── WASAPI loopback (track 1: everything you hear)
             ◄── AAC packets ◄── AAC MFT ◄── WASAPI mic      (track 2: microphone)
      │  hotkey
      ▼
 MP4 mux (Media Foundation, stream copy, no re-encode) → clip.mp4.part → rename → clip.mp4
```

Source: [src/video.cpp](../src/video.cpp), [src/game.cpp](../src/game.cpp), [src/hook/tone-deaf-hook.cpp](../src/hook/tone-deaf-hook.cpp), [src/audio.cpp](../src/audio.cpp), [src/replay.cpp](../src/replay.cpp), [src/main.cpp](../src/main.cpp), [src/common.h](../src/common.h).

Key decisions in the hot path:

| Decision | Why | Evidence |
|---|---|---|
| Wake once per *output* frame (high-resolution waitable timer), then grab the latest desktop image | DDA accumulates updates, so polling every desktop refresh only burns CPU. On a 279 Hz panel the poll-every-update loop costs ~13% of a core | [bench/lang/results.md](../bench/lang/results.md): ~460-510 µs CPU per captured frame × 279/s |
| Frames never leave VRAM until compressed | A 1440p BGRA frame is 14.7 MB; copying 60 of those per second to RAM is what makes recorders feel heavy | encoder input is a D3D11 texture via `IMFDXGIDeviceManager` |
| Encoder matched to the monitor's GPU by PCI vendor id | On hybrid laptops the Intel encoder can't read NVIDIA textures (and vice versa) | found and fixed on this laptop (RTX 4050 + UHD) |
| Constant frame rate, timestamps from one QPC clock | Exact A/V sync, editors and players handle CFR perfectly | audio re-anchors to the clock if it drifts > 40 ms (long sessions stay in sync) |
| No B-frames, keyframe every 1 s | pts == dts (simple, exact muxing); saved clip starts within 1 s of the request | self-test: 5 s request → 6.0 s clip |
| Encoded packets in RAM, not on disk | Zero disk writes while gaming; saving is a memory copy | save takes 22-27 ms |
| Save = stream copy into MP4 | No re-encode, no GPU work at save time, bit-identical to what was recorded | |
| Write `.part`, then rename | A crash or full disk can never leave a half-written clip with the real name | self-test checks no `.part` remains |
| Duplication failure is never fatal | Windows refuses duplication for moments (UAC prompt, mode switch, protected video); tone deaf retries | hit this live during development |
| `DuplicateOutput1` instead of `DuplicateOutput` | Old call returns "unsupported" when a display is in HDR mode | |
| Game frames handed over with a fence, not a keyed mutex | Any GPU-side wait between the two processes hurts someone. A keyed mutex made the game's GPU wait for tone deaf's read: on a busy iGPU the game stalled one frame ~5×/s (1% low 139 → 65 FPS). Opening the game's texture on tone deaf's encoder device made the encoder wait behind the game (15-25% frames dropped). Now the game copies into a ring of 6 textures and signals a fence; tone deaf checks the fence on the CPU and converts only finished copies | 1% low with tone deaf recording: 65 → 120 FPS (baseline 139); [BENCHMARKS.md](BENCHMARKS.md) |

RAM cost of the ring is `seconds × bitrate`: 30 s at 20 Mbps ≈ 75 MB; 15 s at 6.3 Mbps ≈ 12 MB.
The packets sit in 2 MB blocks of their own pages, so old footage goes straight back to Windows. One heap block per packet
left holes: 15-33 MB extra after a busy buffer went quiet (simulated hour), now about 4 MB.
Upgrade path when someone wants 5-10 minute buffers: spill old GOPs to a temp file (ShadowPlay-style). Not built yet.

## Technology choices (and how each was decided)

### C++ vs Rust: measured, not guessed
Same capture loop written in both, same LLVM backend, alternating runs on the same animated screen
([bench/lang](../bench/lang), results in [bench/lang/results.md](../bench/lang/results.md)):

| | C++ | Rust |
|---|---|---|
| CPU per frame | 508 µs (runs 430-629) | 458 µs (runs 380-525) |
| Peak RAM | 47.4 MB | 47.7 MB |
| Cold start | 220 ms | 220 ms |

The run-to-run ranges overlap almost completely: **no measurable difference**. The cost lives in the GPU driver, not
in the language. Rust is not better here, so C++ was kept as requested, which also has the advantage that every SDK in this
space (Media Foundation, NVENC/AMF/oneVPL samples, OBS as reference) is C/C++. Rust's real advantage (memory safety)
would apply to the non-FFI code; in the capture/encode path nearly every line is `unsafe` FFI anyway.

### Media Foundation instead of bundling FFmpeg
- Hardware encoder MFTs ship with the GPU driver: NVENC, AMF and QSV through one API, no SDKs to bundle.
- MP4 muxing, AAC encoding and HEVC/H.264 decoding are part of Windows.
- Result: `tone-deaf.exe` is a single 0.5 MB static file. No DLLs, no runtime installs.
- FFmpeg (LGPL, as DLLs) is still the plan for the editor's import of odd formats and filters, loaded only by the editor process.

### Screen capture by default, game capture for opted-in games
- **Screen (Desktop Duplication):** lowest overhead for whole-monitor capture, no yellow border, works for everything.
  Its cost: while any duplication is active, Windows can't use "independent flip" for a fullscreen/borderless game and
  composes it through DWM, which costs a GPU-bound game FPS (measured in [BENCHMARKS.md](BENCHMARKS.md)).
- **Game capture (`tone-deaf-hook.dll`, 14 KB):** for games listed in `tone-deaf.ini`, tone deaf loads a hook into the game
  (`CreateRemoteThread` + `LoadLibraryW`, the method OBS uses). The hook patches `IDXGISwapChain::Present`/`Present1`
  and, at each Present (at most ~2× the recording rate), copies the back buffer into the next of 6 shared GPU
  textures and signals a shared fence with the frame number. tone deaf checks the fence from the CPU and converts the newest
  finished copy. **Neither side ever waits for the other, on the CPU or the GPU**: if tone deaf falls 5 frames behind, the
  game just skips copies. 6 textures (48 MB of VRAM at 1080p) because a GPU-bound game finishes its copy 2-3 frames
  after queueing it; with 4, tone deaf got only ~45 fresh frames/s. While game frames arrive, tone deaf releases its desktop
  duplication so Windows can flip the game straight to the screen again.
- Safety rules in the hook: no D3D work in `DllMain`; the DLL pins itself (the game's vtable points into it); if tone deaf
  stops sending a heartbeat for 3 s the hook frees its texture and does nothing; a second hook copy (from another tone deaf
  build) refuses to start; D3D12 swap chains are detected and reported, not touched.
- **Opt-in, with an anti-cheat guard:** loading a DLL into a game can get an account banned by anti-cheat. tone deaf only
  hooks exe names the user lists, and refuses known anti-cheat games and any game with anti-cheat files
  (EasyAntiCheat, BattlEye, …) in its folder or 3 parents. Refusals and failures show a notification and fall back to
  screen capture.
- Limits now: 64-bit D3D11 only, Windows 10 1703+ (shared fences); the game must render on the GPU that drives the recorded display. D3D12 (most new AAA
  games) and Vulkan are the next coverage step. Windows.Graphics.Capture is planned for single-window capture.

### Toolchain: Clang (llvm-mingw), not MSVC
Visual Studio Build Tools needed 6 GB free on C:, which this PC doesn't have (C: has under 2 GB free). llvm-mingw is a
portable compiler (the same one VLC uses for its Windows builds) that lives entirely on D:. The code is plain Win32/COM,
so it also builds with MSVC.

### UI: native, in the same exe, only while open
- Not Electron (Medal's Electron UI alone was ~640 MB private memory in our measurement), and not Qt either: a small
  immediate-mode toolkit (`src/ui/ui.cpp`) drawn with Direct2D/DirectWrite on a flip-model swap chain, redrawn only when
  something changes. Per-monitor DPI, dark title bar, Windows' own icon font.
- The window is its own process (`tone-deaf.exe --ui`, same exe), started when you open it and gone when you close it, so
  while you play tone deaf is only the recorder in the tray and everything the window used (GPU devices, video decoders,
  thumbnails, driver caches) goes back to Windows. `src/link.cpp`: the recorder publishes its state (recording, FPS,
  audio meters, performance history, hotkey status) in shared memory, 10x a second while the window is open; the window
  sends actions as WM_COPYDATA, accepted only from this same tone-deaf.exe. While the window runs it owns `library.db`: the
  recorder hands it new clips (with game name and bookmarks) and reloads the library when the window exits. The recorder
  never decodes video: thumbnails are made in the window process.
- Measured (private bytes, Intel UHD recording display 2 at 720p, replay buffer full): recorder 244 MB before opening
  the window, 247 MB after the window process rendered every page and played video in the editor (all of the window
  process's memory is returned when it exits). Before 0.1.3 the window lived in the recorder and about 125 MB stayed after
  closing it.
- The editor's decoder and exports use the GPU the window is drawn on: on hybrid laptops a device on the other GPU would
  load a second graphics driver and wake that GPU.
- Video is what costs the window memory, so at most one clip is decoded at a time (two during a crossfade): leaving the
  editor closes its decoder (coming back continues at the same spot), the timeline's pictures are made by the player's
  own decoder while it is paused, and closing a clip tells the graphics driver to hand its memory back (`GiveBack`).
  Clips without B-frames (all of tone deaf's own) are decoded in low-latency mode, which needs no spare frames, and only
  the frames that are shown are copied out of the graphics card.
- The window's graphics devices are created without the driver's own worker threads (`CreateDeviceFor`): 20-25 MB less per
  device, and drawing, playback and exports measured no slower. The startup animation stamps its characters from one
  small picture (a sprite batch); drawn as text it left about 70 MB behind for as long as the window was open.
- Most private memory of the real window (Intel UHD, 1650x1040, startup animation on, a 1080p 90 fps clip), before and
  after these changes: Home 153 -> 72 MB, preview 506 -> 241 MB, editor 443 -> 234 MB, clip closed 460 -> 216 MB. In the
  `mem` run (docs/TESTING.md) a 1440p clip takes 274 MB. Over 300 MB: a crossfade between a 1080p and a 1440p clip, about
  360 MB while both play.

### Pieces added for the full app
- **Capture sources**: Desktop Duplication (a display), Windows.Graphics.Capture (one window, `src/wgc.cpp`), game hook.
- **Encoders**: GPU MFT by vendor (NVIDIA/Intel/AMD), AV1 → HEVC → H.264 fallback when the GPU lacks a codec, then
  Windows' CPU H.264 encoder (synchronous, frame copied to memory). Encoder settings (no B-frames, low latency, rate
  control) are applied before and after the media types: the CPU encoder ignores them if set only after, and then emits
  B-frames the passthrough muxer can't time (caught by the self-test's frame-rate check).
- **Audio** (`src/audio.cpp`): system audio on the default output through process loopback in exclude mode (everything
  except tone deaf's own processes, so its clip sound and previews aren't recorded; a chosen device uses plain loopback), mic (optional Windows voice processing: noise suppression and
  echo cancellation), process loopback (game only, Discord) each as its own track; volume, gate, push-to-talk, sync offset.
- **File recording** (`src/recorder.cpp`): taps the same encoded packets as the replay, so recording costs no second
  encode. Fragmented MP4 (survives a crash) for H.264; regular MP4 for HEVC/AV1, which Windows' fMP4 writer rejects.
  Leftover `.part` files are recovered at startup if they play.
- **Library** (`src/library.cpp`): plain text index next to the exe, thumbnails made by a low-priority thread that waits
  while you're gaming, Recycle Bin deletes, duplicate detection. Folders are real sub-folders of the clips folder;
  "auto-delete safe" is a hidden `.tone-deaf-safe` file inside one, so it goes where the folder goes. Auto-delete (off by
  default; `DueForDelete` holds the rules) runs when a clip is saved: age, days since last opened, storage cap. It never
  touches imported files or safe folders, and the cap leaves the last day's clips alone.
- **Editor** (`src/editor.cpp`): hardware decode (Source Reader + D3D11), D2D compositing (filters, text, transitions),
  WASAPI preview, export on a separate GPU device to the hardware encoder.
- **Games** (`src/games.cpp`): foreground game detection (store library folders, or full-screen 3D apps), installed-game
  scan (Steam, Epic, GOG), per-game profiles.
- **Window link** (`src/link.cpp`): the window runs as its own process (`tone-deaf.exe --ui`) and reads the recorder's status
  from shared memory; commands go back by WM_COPYDATA, accepted only from the same tone-deaf.exe. Nothing is uploaded anywhere.
- **Keyboard & mouse in clips** (`src/inputviz.cpp`): D2D draws the panel into a small BGRA texture only when a key
  changes; every encoded frame gets it blended onto its NV12 planes by two tiny shader draws (luma, then half-size
  chroma) in tone deaf's own device-context state. Never on screen. Self-tested on a synthetic frame and in a real clip.
- **Discord** (`src/discord.cpp`): Rich Presence over the Discord app's local pipe (`\\.\pipe\discord-ipc-N`), sent only
  when something shown changes (at most every 4 s). It opens no internet connection itself.
- **Memory**: the recorder hands start-up memory back to Windows 3 s after the engine starts and after each save, and
  the window process does when you switch away: in the background it draws only when what it says changes (no
  animation), then gives its memory back. Task Manager then shows ~10-15 MB + the replay buffer for the recorder.
- **Updates** (`src/update.cpp`): a button in Settings > General > About, never by itself. Reads the latest GitHub release, downloads its
  `tone-deaf-setup.exe`, checks GitHub's SHA-256 for it, and runs it with `/update`. A copy outside the install folder passes
  its own path too, and setup replaces just that exe (test: `tests/update-copy.ps1`).
- **Installer** (`src/setup.cpp`): per-user, no admin, embeds tone-deaf.exe, Start menu + Apps & features entry, uninstall
  keeps clips (it finishes from a copy in the temp folder, since a running exe can't delete itself). Signing: [SIGNING.md](SIGNING.md).

## What exists vs what's not built

Built and tested on real hardware (see [TESTING.md](TESTING.md)): everything in the README.

Not built, and why:
- **Game capture for Direct3D 12, Vulkan, OpenGL and 32-bit games**: each needs its own hook; these games are recorded
  with screen capture instead.
- **AI highlight detection**: listed as optional; it would need a model running while you play, against the low-overhead goal.
- **HDR recording/screenshots**: HDR screens are recorded tone-mapped to SDR.
- **Variable frame rate**: clips are constant frame rate (repeated frames compress to almost nothing).
- **Hiding Windows notifications from recordings**: Windows offers no way to do this for the whole screen; the privacy
  pause (stop recording while chosen apps are in front) covers it.
- **Not yet tested**: AV1 output (only the NVIDIA card has AV1, and it drives the main display, which tests don't record
  without permission), interactive clicking through every page (pages are verified by rendering them to images).
