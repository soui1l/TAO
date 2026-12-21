# Builds dist\tone-deaf.exe (single static exe, no DLLs to ship; the game capture hook DLL is embedded in it).
# Run: powershell -ExecutionPolicy Bypass -File build.ps1
param([string]$Out = 'dist\tone-deaf.exe')   # e.g. -Out build\dev\tone-deaf.exe to build next to a running copy
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
. .\tools\env.ps1
New-Item -ItemType Directory -Force dist, build, (Split-Path $Out) | Out-Null
clang++ -O2 -std=c++20 -shared -static -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -DUNICODE -D_UNICODE `
    src\hook\tone-deaf-hook.cpp -o build\tone-deaf-hook.dll -ld3d11 -ldxgi '-Wl,--exclude-all-symbols'
if ($LASTEXITCODE) { throw 'hook compile failed' }
x86_64-w64-mingw32-strip build\tone-deaf-hook.dll
x86_64-w64-mingw32-windres src\tone-deaf.rc -O coff -o build\tone-deaf.res.o
if ($LASTEXITCODE) { throw 'windres failed' }
clang++ -O2 -std=c++20 -static -mwindows -municode -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -DUNICODE -D_UNICODE `
    src\app.cpp src\settings.cpp src\hotkeys.cpp src\recorder.cpp src\library.cpp src\games.cpp src\overlay.cpp src\inputviz.cpp src\discord.cpp src\bot.cpp src\image.cpp `
    src\link.cpp src\sound.cpp src\menu.cpp src\wgc.cpp src\editor.cpp src\selftest.cpp src\video.cpp src\audio.cpp src\replay.cpp src\game.cpp src\update.cpp `
    src\ui\ui.cpp src\ui\window.cpp src\ui\page_home.cpp src\ui\page_clips.cpp src\ui\page_editor.cpp src\ui\page_games.cpp `
    src\ui\page_settings.cpp src\ui\colorpick.cpp src\ui\page_perf.cpp build\tone-deaf.res.o -o $Out `
    -ld3d11 -ldxgi -ld2d1 -ldwrite -lwindowscodecs -ldwmapi -lshcore -lpdh -lbcrypt -lversion `
    -lmfplat -lmf -lmfreadwrite -lmfuuid -lole32 -loleaut32 -luuid -lshell32 -lshlwapi -luser32 -lgdi32 -lpsapi -lstrmiids -ldxguid -lruntimeobject -lmmdevapi -lwinmm -ld3dcompiler -lwinhttp -lcrypt32 -lcabinet
if ($LASTEXITCODE) { throw 'compile failed' }
x86_64-w64-mingw32-strip $Out
"built $Out ({0:N0} KB)" -f ((Get-Item $Out).Length / 1KB)
# installer next to tone-deaf.exe: tone-deaf-setup.exe embeds the exe just built
Copy-Item $Out build\payload.exe -Force
x86_64-w64-mingw32-windres src\setup.rc -O coff -o build\setup.res.o
if ($LASTEXITCODE) { throw 'setup windres failed' }
$Setup = Join-Path (Split-Path $Out) 'tone-deaf-setup.exe'
clang++ -O2 -std=c++20 -static -mwindows -municode -D_WIN32_WINNT=0x0A00 -DUNICODE -D_UNICODE src\setup.cpp build\setup.res.o -o $Setup -lole32 -lshell32 -luuid -ladvapi32
if ($LASTEXITCODE) { throw 'setup compile failed' }
x86_64-w64-mingw32-strip $Setup
"built $Setup ({0:N0} KB)" -f ((Get-Item $Setup).Length / 1KB)
# synthetic benchmark game (bench/medal): TaoBenchGame.exe <frames.bin> [shader iterations] [display number]
clang++ -O2 -std=c++20 -static -mwindows -municode -D_WIN32_WINNT=0x0A00 bench\medal\loadgame.cpp -o build\TaoBenchGame.exe -ld3d11 -ldxgi -ld3dcompiler -luser32
if ($LASTEXITCODE) { throw 'bench game compile failed' }
