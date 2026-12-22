# Builds dist\tone-deaf.exe (single static exe, no DLLs to ship; the game capture hook DLL is embedded in it).
# Run: powershell -ExecutionPolicy Bypass -File build.ps1
param([string]$Out = 'dist\tone-deaf.exe')   # e.g. -Out build\dev\tone-deaf.exe to build next to a running copy
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
. .\tools\env.ps1
New-Item -ItemType Directory -Force dist, build, (Split-Path $Out) | Out-Null
# The self-test (src\selftest.cpp) is only built into test copies, never into dist, which is what people install.
$SelfTest = (Split-Path $Out) -ne 'dist'
# Code signing: tools\sign.local.ps1 (git-ignored: it names your signing account) gets the path of a file to sign.
# Every file is signed before it is embedded in the next one. Without that script the build works but is unsigned.
function Sign($File) {
    if (-not (Test-Path tools\sign.local.ps1)) { return Write-Warning "$File is NOT signed: Windows will say 'unknown publisher' (docs\SIGNING.md)" }
    & .\tools\sign.local.ps1 (Resolve-Path $File).Path | Out-Host
    $s = Get-AuthenticodeSignature $File
    if ($s.Status -ne 'Valid' -or -not $s.TimeStamperCertificate) { throw "signing $File failed: $($s.Status), $($s.StatusMessage)" }
}
clang++ -O2 -std=c++20 -shared -static -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -DUNICODE -D_UNICODE `
    src\hook\tone-deaf-hook.cpp -o build\tone-deaf-hook.dll -ld3d11 -ldxgi '-Wl,--exclude-all-symbols'
if ($LASTEXITCODE) { throw 'hook compile failed' }
x86_64-w64-mingw32-strip build\tone-deaf-hook.dll
Sign build\tone-deaf-hook.dll
x86_64-w64-mingw32-windres src\tone-deaf.rc -O coff -o build\tone-deaf.res.o
if ($LASTEXITCODE) { throw 'windres failed' }
$Flags = '-O2','-std=c++20','-static','-mwindows','-municode','-D_WIN32_WINNT=0x0A00','-DWINVER=0x0A00','-DUNICODE','-D_UNICODE'
$Src = 'src\app.cpp','src\settings.cpp','src\hotkeys.cpp','src\recorder.cpp','src\library.cpp','src\games.cpp','src\overlay.cpp','src\inputviz.cpp','src\discord.cpp','src\bot.cpp','src\image.cpp','src\link.cpp','src\sound.cpp','src\menu.cpp','src\wgc.cpp','src\editor.cpp','src\video.cpp','src\audio.cpp','src\replay.cpp','src\game.cpp','src\update.cpp','src\ui\ui.cpp','src\ui\window.cpp','src\ui\themeart.cpp','src\ui\page_home.cpp','src\ui\page_clips.cpp','src\ui\page_editor.cpp','src\ui\page_games.cpp','src\ui\page_settings.cpp','src\ui\colorpick.cpp','src\ui\page_perf.cpp'
$Libs = '-ld3d11','-ldxgi','-ld2d1','-ldwrite','-lwindowscodecs','-ldwmapi','-lshcore','-lpdh','-lbcrypt','-lversion','-lmfplat','-lmf','-lmfreadwrite','-lmfuuid','-lole32','-loleaut32','-luuid','-lshell32','-lshlwapi','-luser32','-lgdi32','-lpsapi','-lstrmiids','-ldxguid','-lruntimeobject','-lmmdevapi','-lwinmm','-ld3dcompiler','-lwinhttp','-lcrypt32','-lcabinet'
if ($SelfTest) {   # a test copy: only the files that changed, a few at a time (build\obj). dist is always compiled whole.
    New-Item -ItemType Directory -Force build\obj | Out-Null
    $Head = (Get-ChildItem src -Recurse -Filter *.h | Sort-Object LastWriteTime | Select-Object -Last 1).LastWriteTime
    $Jobs = @()
    $Src = foreach ($f in $Src + 'src\selftest.cpp') {
        $o = 'build\obj\' + [IO.Path]::GetFileNameWithoutExtension($f) + '.o'; $o
        $built = (Get-Item $o -ErrorAction SilentlyContinue).LastWriteTime
        if ($built -gt $Head -and $built -gt (Get-Item $f).LastWriteTime) { continue }
        Remove-Item $o -ErrorAction SilentlyContinue
        while (@($Jobs | Where-Object { -not $_.HasExited }).Count -ge 8) { Start-Sleep -Milliseconds 100 }
        $p = Start-Process clang++ -ArgumentList ($Flags + '-DTD_SELFTEST', '-Wno-unused-command-line-argument', '-c', $f, '-o', $o) -NoNewWindow -PassThru; $null = $p.Handle; $p.PriorityClass = 'BelowNormal'; $Jobs += $p
    }
    $Jobs | ForEach-Object { $_.WaitForExit(); if ($_.ExitCode) { throw 'compile failed' } }
}
clang++ @Flags @Src build\tone-deaf.res.o -o $Out @Libs
if ($LASTEXITCODE) { throw 'compile failed' }
x86_64-w64-mingw32-strip $Out
Sign $Out
"built $Out ({0:N0} KB)" -f ((Get-Item $Out).Length / 1KB)
# installer next to tone-deaf.exe: tone-deaf-setup.exe embeds the exe just built
Copy-Item $Out build\payload.exe -Force
x86_64-w64-mingw32-windres src\setup.rc -O coff -o build\setup.res.o
if ($LASTEXITCODE) { throw 'setup windres failed' }
$Setup = Join-Path (Split-Path $Out) 'tone-deaf-setup.exe'
clang++ -O2 -std=c++20 -static -mwindows -municode -D_WIN32_WINNT=0x0A00 -DUNICODE -D_UNICODE src\setup.cpp build\setup.res.o -o $Setup -lole32 -lshell32 -luuid -ladvapi32
if ($LASTEXITCODE) { throw 'setup compile failed' }
x86_64-w64-mingw32-strip $Setup
Sign $Setup
"built $Setup ({0:N0} KB)" -f ((Get-Item $Setup).Length / 1KB)
# synthetic benchmark game (bench/medal): TaoBenchGame.exe <frames.bin> [shader iterations] [display number]
clang++ -O2 -std=c++20 -static -mwindows -municode -D_WIN32_WINNT=0x0A00 bench\medal\loadgame.cpp -o build\TaoBenchGame.exe -ld3d11 -ldxgi -ld3dcompiler -luser32
if ($LASTEXITCODE) { throw 'bench game compile failed' }
