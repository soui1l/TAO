# Testing tone deaf

All tests run the real engine on the real GPU (no mocks). Build a test copy next to its own settings so it doesn't
touch your everyday tone deaf (only the files you changed are compiled again, into `build\obj`; a build into `dist` always
compiles everything):

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1 -Out build\dev\tone-deaf.exe
```

`build\dev\tone-deaf.ini` is that copy's settings. Set `monitor=2` there to test on your second display, so the main screen
(and whatever private stuff is on it) is never recorded.

## Self-test (after every build)

```powershell
Start-Process build\dev\tone-deaf.exe -ArgumentList '--selftest', "$PWD\build\dev\selftest.txt" -Wait; Get-Content build\dev\selftest.txt
```

Only test copies have it: a build into `dist` leaves the self-test out. Takes about a minute. Exit code 0 only if every line is PASS. About 36 checks:
- hotkey parsing (keys, mouse buttons, numpad), settings save/load round trip, game profiles
- instant replay: clip saved, readable by Windows' demuxer, 5–6.2 s long, frame rate within 10 % of the setting,
  right number of audio tracks, at most 2 % dropped frames
- file recording with pause/resume, cancel (file deleted), crash-safe `.part` handling
- screenshot at full source resolution
- anti-cheat guard (refuses protected games)
- editor export: two parts, 2× speed, crossfade, text, color filter, fade → right length, frame count, one audio track
- library: import, metadata, thumbnail, rename (keeps favorite/tags), invalid names rejected, rescan after outside delete

`--selftest-library <out.txt>` runs only the folder and auto-delete checks, on files it makes in a temporary folder. It
records nothing and takes a second, so it's fine while a game runs.

The last line names the encoder and codec actually used. To test another encoder, change `encoder=` (`auto`,
`nvidia`, `intel`, `amd`, `software`) or `codec=` (`h264`, `hevc`, `av1`) in `build\dev\tone-deaf.ini` and run it again.

Last results (display 2, Intel UHD): Intel HEVC — all passed; CPU H.264 (`encoder=software`) — all passed,
510/510 frames encoded.

## UI screenshots

```powershell
Start-Process build\dev\tone-deaf.exe -ArgumentList '--uishots', "$PWD\build\dev\shots" -Wait
```

Renders every page, every settings tab and the hover sidebar off-screen to PNG files (no window appears), plus Home
before the first performance sample (the first-run state that crashed 0.1.0). It records a 5 s clip so the editor page
shows real video. Point the test copy's `output_dir`/`screenshot_dir` at test folders so its library (and the Home and
Clips shots) don't show your own clips.

To record nothing, give it a clip. After that you can name the shots to take (the start of their name, `""` for all) and the
theme (0 flowers, 1 koi, 2 eye). Each run is its own process, so the three themes can run side by side, each into its own folder:

```powershell
Start-Process build\dev\tone-deaf.exe -ArgumentList '--uishots', "$PWD\build\dev\shots-koi", "`"$PWD\build\dev\testclips\Synthetic 2.mp4`"", '""', '1' -Wait
```

`storage` as the shot name clicks through "New folder..." and an auto-delete rule in the test copy's clips folder (it must
have no folders yet) and logs `folders PASS` and `auto-delete PASS`.

`titles_96`, `titles_144` and `titles_192` show headings of every length at 100, 150 and 200 % scale.

How much memory the window takes (about 25 seconds, records nothing): add `mem` after the clip. It opens a window behind
everything on the test display, as large as the real one, plays the startup animation, goes through the pages, plays the
clip in the editor and in the preview, and writes the
most memory of each step to `tone-deaf.log`, ending in `tour PASS` or `tour FAIL` (limit 300 MB). "video frames" should
be close to 180 for a 60 fps clip in the steps that play:

```powershell
Start-Process build\dev\tone-deaf.exe -ArgumentList '--uishots', "$PWD\build\dev\shots", "`"$PWD\build\dev\testclips\Synthetic 2.mp4`"", 'mem' -Wait
```

### As a separate window process

Start the test copy in the tray first (`build\dev\tone-deaf.exe --minimized`), then run the same `--uishots` command: it
links to the running recorder like the real window does (live status, a "save" command, the saved clip in the editor)
and the recorder's own memory can be watched from outside while it runs. Close the tray copy afterwards.

## Installer

```powershell
Start-Process dist\tone-deaf-setup.exe -ArgumentList '/S' -Wait                                    # install silently
Start-Process "$env:LOCALAPPDATA\Programs\tone-deaf\uninstall.exe" -ArgumentList '/uninstall','/S' -Wait   # remove
```

Checked: files, Start menu shortcut and Apps & features entry are created, then all removed by the uninstall.

## Benchmarks vs Medal

```powershell
powershell -ExecutionPolicy Bypass -File bench\medal\run.ps1 -Monitor 2
```

Runs a synthetic game and measures its FPS with nothing recording, with tone deaf and with Medal, alternating so heat and
background noise cancel out. Method and results: [BENCHMARKS.md](BENCHMARKS.md).
