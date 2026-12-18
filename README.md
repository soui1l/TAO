# TAO

Game clipping for Windows: always-on instant replay, recording, screenshots, a clip library and an editor.
Native C++, one 1.4 MB `TAO.exe`, no Electron, no account, no cloud. Your clips stay files on your PC.

## Install

Run `TAO-Setup.exe`. There are no questions: it installs for your user only (no admin prompt) to
`%LOCALAPPDATA%\Programs\TAO`, puts TAO on the desktop and in the Start menu, adds it to **Settings → Apps** (uninstall
there; your clips are kept) and opens TAO. `TAO-Setup.exe /S` installs without opening it.
Or skip the installer: `TAO.exe` runs from any folder and keeps its settings (`tao.ini`) next to itself.

## Use it

TAO starts in the tray (cat-ear icon) and keeps the last 30 seconds in RAM. Nothing touches the disk until you save.
Saving plays a short sound (or your own MP3 up to 5 s) and shows a popup with the game's name for 2 seconds; neither
ends up in your clips. Clips are named after the game and numbered: `Roblox 1.mp4`, `Roblox 2.mp4`, ...

| Hotkey | Does |
|---|---|
| **Alt+F11** | save the replay (last 30 s) |
| Alt+F12 | save the long replay (last 60 s) |
| Alt+F8 | screenshot |
| Ctrl+Alt+F9 / F10 | start / stop recording to a file |
| Ctrl+Alt+F11 / F12 | pause / resume the recording |
| Ctrl+Alt+X | cancel the recording (deletes it) |
| Ctrl+Alt+M | mute / unmute the mic |
| Ctrl+Alt+B | bookmark the current moment |
| Ctrl+Alt+O | show / hide the overlay |
| Ctrl+Alt+E | open the editor |

All hotkeys are changeable (Settings → Hotkeys), including mouse buttons and push-to-talk. TAO warns about
combinations another app already uses.

Open the window from the tray icon. Top left, the status pill shows what TAO is recording ("Waiting for a game" or the
game's name) and the save key; click it for the recorder panel: instant replay on/off, Game or Desktop capture, quality,
microphone, shortcuts to the audio and recorder settings. Game records only the detected game's window (the screen until
a game runs); Desktop records a whole display. Pages:
- **Home**: status, last clips.
- **Clips**: click a clip to preview it, right-click for Rename, Delete, Edit, Show in folder and Copy. Library with thumbnails, search, filters, favorites, folders, import, duplicates, and drag a clip out into
  Discord/Explorer.
- **Editor**: trim, split, speed, crossfades, fades, text, color filters, separate audio track volumes; exports MP4.
  Edits are non-destructive (the original clip is never changed).
- **Games**: detected games (Steam, Epic, GOG, Xbox, …) with per-game settings: replay length, quality, auto-record,
  game capture, hotkey.
- **Settings**: one tab per group, each on its own: Recording (replay length 15 s to 3 min, quality presets, codec
  H.264/HEVC/AV1, encoder), Audio (system, mic, game only, Discord tracks; noise gate/suppression/echo cancellation),
  General, Hotkeys, Clips & storage, Overlay (keyboard & mouse drawn into clips with your own colors, size and corner;
  status bar over the game), Privacy, Appearance (accent color, sidebar that opens on hover), Backup, Discord (TAO on
  your Discord profile with the game, optional download button), About.
- **Performance**: TAO's own CPU, GPU, RAM and encoder load while you play.

The window is its own process: closing it gives all its memory back while recording continues in the tray
(numbers: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)).

### Game capture (per game, opt-in)

By default TAO records the screen. Turn on **Game capture** for a game (Games page) and TAO records the game's own
frames instead, which costs far less FPS (see [docs/BENCHMARKS.md](docs/BENCHMARKS.md)). It loads a small file into the
game, so anti-cheat can object: TAO refuses known anti-cheat games (Valorant, Fortnite, Apex, CS2, Roblox, Overwatch,
anything with EasyAntiCheat/BattlEye) and records the screen for those. Works with 64-bit Direct3D 11 games; for others
TAO says so and records the screen.

Requirements: Windows 10 2004+ or 11, 64-bit. A GPU video encoder (NVIDIA, AMD or Intel) is used when present;
without one TAO falls back to the CPU encoder (H.264) and tells you.

## Build it

One-time: unzip [llvm-mingw](https://github.com/mstorsjo/llvm-mingw/releases) (`ucrt-x86_64`) into `D:\TAO-dev`
(already done on this PC).

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1
```

This writes `dist\TAO.exe` and `dist\TAO-Setup.exe`. Use `-Out release\TAO.exe` to build somewhere else (for example
while TAO is running from `dist`). Testing: [docs/TESTING.md](docs/TESTING.md).

## Docs

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): how it works and why each technology was chosen
- [docs/BENCHMARKS.md](docs/BENCHMARKS.md): side-by-side measurements against Medal
- [docs/TESTING.md](docs/TESTING.md): the self-test, UI screenshots and benchmarks

## Layout

```
src/        engine + app (C++); src/ui = window toolkit and pages; src/hook = game capture DLL (embedded);
            src/setup.cpp = installer
assets/     icon (made from the cat-ear image)
tests/      probe.cpp (clip parameters), frame.cpp (decode a frame)
bench/      lang = C++ vs Rust comparison; medal = side-by-side harness vs Medal + synthetic game
tools/      env.ps1 (toolchain paths), PresentMon.exe (FPS measurement)
```
