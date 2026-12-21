# TAO vs Medal, side by side: same machine, same synthetic game, same session, matched recording settings.
# Sequence: warm-up, B, then per round: TAO screen, B, [TAO game, B], [Medal, B]   (B = baseline, nothing recording)
# Each recorder phase is compared with the mean of the two baselines around it, which cancels laptop thermal drift.
# Measures: game FPS / 1% low / stutters (from the game's own frame timestamps) and each recorder's CPU, RAM and
# GPU (3D + video-encode engines, Windows "GPU Engine" counters), summed over ALL of its processes.
#   powershell -ExecutionPolicy Bypass -File bench\medal\run.ps1 [-Seconds 30] [-Rounds 2] [-Warmup 60] [-SkipMedal] [-GameCapture]
#       [-Ini "codec=hevc;width=1280;height=720;video_kbps=6300;seconds=15"]   (tone-deaf.ini overrides for both TAO copies)
#       [-Monitor 2]   (display the game runs on and TAO records: 1 = main, then the others left to right)
# Medal must be closed before starting, with "Screen Recording On App Start" ON and the game's monitor selected.
# Validity: a TAO phase whose own report shows the wrong source or too few frames is marked INVALID and left out of the
# summary; a phase whose two baselines differ by more than 5% FPS (you used the PC, thermal jump) is marked NOISY.
param([int]$Seconds = 30, [int]$Rounds = 2, [int]$Warmup = 60, [int]$Iterations = 256, [switch]$SkipMedal, [int]$MedalWaitSeconds = 120,
      [switch]$GameCapture, [string]$Ini = '', [int]$Monitor = 1)
$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$build = "$root\build"; $game = "$build\TaoBenchGame.exe"
$medalExe = "$env:LOCALAPPDATA\Medal\Medal.exe"; $medalDir = "$env:LOCALAPPDATA\Medal\"
Add-Type -Namespace W -Name U -MemberDefinition @'
[DllImport("user32.dll")] public static extern IntPtr FindWindow(string c, string n);
[DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
[DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
[DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
[DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
public delegate bool EnumProc(IntPtr h, IntPtr l);
[DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc f, IntPtr l);
public static int MinimizeWindowsOf(uint[] pids) {
    int n = 0;
    EnumWindows((h, l) => { uint p; GetWindowThreadProcessId(h, out p);
        if (IsWindowVisible(h) && System.Array.IndexOf(pids, p) >= 0) { ShowWindow(h, 6); n++; } return true; }, IntPtr.Zero);
    return n;
}
'@
# TAO reads tone-deaf.ini next to its exe, so each mode gets its own copy: screen capture, and game capture with the bench game opted in.
function New-TaoCopy([string]$dir, [string]$games) {
    New-Item -ItemType Directory -Force $dir | Out-Null
    Copy-Item "$root\dist\tone-deaf.exe" $dir -Force
    $lines = @(Get-Content "$root\dist\tone-deaf.ini" | Where-Object { $_ -notmatch '^\[GameCapture\]|^games=|^monitor=' }) -replace '^\[Recording\]$', "[Recording]`r`nmonitor=$Monitor"
    foreach ($kv in ($Ini -split ';' | Where-Object { $_ })) { $k, $v = $kv -split '=', 2; $lines = $lines -replace "^$k=.*", "$k=$v" }
    ($lines + '[GameCapture]', "games=$games") | Set-Content "$dir\tone-deaf.ini" -Encoding ascii
    Remove-Item "$dir\tao.log" -ErrorAction SilentlyContinue
    "$dir\tone-deaf.exe"
}
$tao = New-TaoCopy "$build\bench-screen" ''
$taoGame = New-TaoCopy "$build\bench-game" 'TaoBenchGame.exe'
Remove-Item "$build\bench-tao*.json" -ErrorAction SilentlyContinue
$cores = [Environment]::ProcessorCount
$freq = [Diagnostics.Stopwatch]::Frequency

function Get-AppProcs([string]$app) {
    if ($app -eq 'tao') { Get-Process TAO -ErrorAction SilentlyContinue }
    elseif ($app -eq 'medal') { Get-Process | Where-Object { $_.Path -and $_.Path.StartsWith($medalDir, 'OrdinalIgnoreCase') } }
}
function Get-GpuByPid {
    $r = @{}
    foreach ($s in (Get-Counter '\GPU Engine(*)\Utilization Percentage' -ErrorAction SilentlyContinue).CounterSamples) {
        if ($s.InstanceName -match 'pid_(\d+)_.*engtype_(.+)$') {
            $p = [int]$Matches[1]; $e = $Matches[2]
            if (-not $r[$p]) { $r[$p] = @{} }
            $r[$p][$e] = [double]$r[$p][$e] + $s.CookedValue
        }
    }
    $r
}
function Measure-Phase([string]$name, [string]$app, [int]$round) {
    $start = [Diagnostics.Stopwatch]::GetTimestamp()
    $cpu0 = @{}; foreach ($p in (Get-AppProcs $app)) { try { $cpu0[$p.Id] = $p.TotalProcessorTime.TotalMilliseconds } catch {} }
    $samples = @(); $deadline = (Get-Date).AddSeconds($Seconds)
    while ((Get-Date) -lt $deadline) {
        $gpu = Get-GpuByPid
        $procs = @(Get-AppProcs $app)
        $g3d = 0; $genc = 0
        foreach ($p in $procs) { if ($gpu[$p.Id]) { $g3d += [double]$gpu[$p.Id]['3D']; $genc += [double]$gpu[$p.Id]['VideoEncode'] } }
        $samples += [pscustomobject]@{
            private_mb = ($procs | Measure-Object PrivateMemorySize64 -Sum).Sum / 1MB
            ws_mb = ($procs | Measure-Object WorkingSet64 -Sum).Sum / 1MB
            gpu3d = $g3d; gpuenc = $genc; nproc = $procs.Count
        }
        Start-Sleep -Milliseconds 500
    }
    $end = [Diagnostics.Stopwatch]::GetTimestamp()
    $cpu = 0; foreach ($p in (Get-AppProcs $app)) { try { $cpu += $p.TotalProcessorTime.TotalMilliseconds - [double]$cpu0[$p.Id] } catch {} }
    $wall = ($end - $start) / $freq * 1000
    $avg = { param($k) if ($samples) { ($samples | Measure-Object $k -Average).Average } else { 0 } }
    [pscustomobject]@{
        phase = $name; app = $app; round = $round; t0 = $start; t1 = $end
        cpu_pct = if ($app) { 100 * $cpu / $wall / $cores } else { 0 }
        private_mb = & $avg 'private_mb'; ws_mb = & $avg 'ws_mb'; gpu3d = & $avg 'gpu3d'; gpuenc = & $avg 'gpuenc'
        procs = if ($samples) { ($samples | Measure-Object nproc -Maximum).Maximum } else { 0 }
    }
}
function Get-FrameStats($stamps, $t0, $t1) {
    $ft = New-Object System.Collections.Generic.List[double]
    for ($i = 1; $i -lt $stamps.Count; $i++) { if ($stamps[$i - 1] -ge $t0 -and $stamps[$i] -le $t1) { $ft.Add(($stamps[$i] - $stamps[$i - 1]) * 1000.0 / $freq) } }
    $sorted = $ft.ToArray(); [Array]::Sort($sorted)
    $med = $sorted[[int]($sorted.Count / 2)]
    $worst = $sorted[[int]($sorted.Count * 0.99)..($sorted.Count - 1)]
    [pscustomobject]@{
        fps = 1000 * $ft.Count / ($ft | Measure-Object -Sum).Sum
        low1 = 1000 / ($worst | Measure-Object -Average).Average
        max_ms = $sorted[-1]
        stutters = @($ft | Where-Object { $_ -gt [Math]::Max(2.5 * $med, $med + 8) }).Count   # >2.5x median frame time and >8 ms extra
    }
}
function Stop-Game { while (($h = [W.U]::FindWindow('TaoBenchGame', [NullString]::Value)) -ne [IntPtr]::Zero) { [W.U]::PostMessage($h, 0x10, 0, 0) | Out-Null; Start-Sleep -Milliseconds 700 } }

if (-not (Test-Path $game)) { throw "build the synthetic game first (see docs\BENCHMARKS.md)" }
Get-Process TAO, TaoBenchGame -ErrorAction SilentlyContinue | Stop-Process -Force
if (-not $SkipMedal -and (Get-AppProcs 'medal')) { throw "Medal is running: close it first (tray icon > Quit) so baselines are clean." }

$bin = "$build\frames.bin"; Remove-Item $bin -ErrorAction SilentlyContinue
$g = Start-Process $game -ArgumentList $bin, $Iterations, $Monitor -PassThru
Write-Host "warm-up $Warmup s (lets the laptop reach thermal steady state)"; Start-Sleep $Warmup
$phases = @()
$phases += Measure-Phase 'baseline' $null 0
$medalNote = 'skipped'
for ($r = 1; $r -le $Rounds; $r++) {
    Write-Host "round $r - TAO screen capture"
    $t = Start-Process $tao -ArgumentList '--bench', ($Seconds + 12), "$build\bench-tao-screen-$r.json" -PassThru
    Start-Sleep 6
    $phases += Measure-Phase 'TAO screen' 'tao' $r
    $t.WaitForExit(30000) | Out-Null; Start-Sleep 3
    $phases += Measure-Phase 'baseline' $null $r
    if ($GameCapture) {
        Write-Host "round $r - TAO game capture"
        $t = Start-Process $taoGame -ArgumentList '--bench', ($Seconds + 12), "$build\bench-tao-game-$r.json" -PassThru
        Start-Sleep 6
        $phases += Measure-Phase 'TAO game' 'tao' $r
        $t.WaitForExit(30000) | Out-Null; Start-Sleep 3
        $phases += Measure-Phase 'baseline' $null $r
    }
    if ($SkipMedal) { continue }
    Write-Host "round $r - Medal (waiting for its encoder)"
    Start-Process $medalExe | Out-Null
    $deadline = (Get-Date).AddSeconds($MedalWaitSeconds); $encoding = $false
    while ((Get-Date) -lt $deadline -and -not $encoding) {
        Start-Sleep 3
        $gpu = Get-GpuByPid
        foreach ($p in (Get-AppProcs 'medal')) { if ($gpu[$p.Id] -and [double]$gpu[$p.Id]['VideoEncode'] -gt 0.5) { $encoding = $true } }
    }
    $null = [W.U]::MinimizeWindowsOf([uint32[]]@((Get-AppProcs 'medal').Id))   # don't let Medal's window cover the game
    $medalNote = if ($encoding) { 'recording (verified: its processes use the GPU video encoder)' } else { 'NOT recording (never used the video encoder): Medal row = Medal idle' }
    Write-Host "Medal: $medalNote"
    Start-Sleep 8
    $phases += Measure-Phase 'Medal' 'medal' $r
    Get-AppProcs 'medal' | Stop-Process -Force -ErrorAction SilentlyContinue   # the harness started it, the harness stops it
    Start-Sleep 5
    $phases += Measure-Phase 'baseline' $null $r
}
Stop-Game; $g.WaitForExit(10000) | Out-Null
$b = [IO.File]::ReadAllBytes($bin); $stamps = New-Object 'long[]' ($b.Length / 8); [Buffer]::BlockCopy($b, 0, $stamps, 0, $b.Length)

# per-phase rows + cost vs surrounding baselines
$taoFps = [int](Select-String -Path "$build\bench-screen\tone-deaf.ini" -Pattern '^fps=(\d+)').Matches[0].Groups[1].Value
$rows = @()
for ($i = 0; $i -lt $phases.Count; $i++) {
    $p = $phases[$i]; $f = Get-FrameStats $stamps $p.t0 $p.t1
    $row = [ordered]@{ phase = $p.phase; round = $p.round; fps = $f.fps; low1 = $f.low1; max_ms = $f.max_ms; stutters = $f.stutters
        cpu = $p.cpu_pct; priv = $p.private_mb; ws = $p.ws_mb; gpu3d = $p.gpu3d; gpuenc = $p.gpuenc; procs = $p.procs; fps_cost = $null; low_cost = $null }
    if ($p.app) {
        $before = Get-FrameStats $stamps $phases[$i - 1].t0 $phases[$i - 1].t1; $after = Get-FrameStats $stamps $phases[$i + 1].t0 $phases[$i + 1].t1
        $row.fps_cost = 100 * (1 - $f.fps / (($before.fps + $after.fps) / 2))
        $row.low_cost = 100 * (1 - $f.low1 / (($before.low1 + $after.low1) / 2))
        $row.base_stutters = ($before.stutters + $after.stutters) / 2
        $row.flag = if ([Math]::Abs($before.fps - $after.fps) / [Math]::Max($before.fps, $after.fps) -gt 0.05) { 'NOISY' } else { 'ok' }
        if ($p.app -eq 'tao') {  # TAO's own report for this phase must match what the phase claims to measure
            $j = Get-Content "$build\bench-tao-$(($p.phase -split ' ')[1])-$($p.round).json" -Raw -ErrorAction SilentlyContinue | ConvertFrom-Json
            $want = ($p.phase -split ' ')[1]
            if (-not $j) { $row.flag = 'INVALID (no TAO report)' }
            elseif ($j.source -ne $want) { $row.flag = "INVALID (TAO recorded the $($j.source))" }
            elseif ($j.frames + $j.dropped -lt 0.9 * $j.seconds * $taoFps) { $row.flag = "INVALID (only $($j.frames + $j.dropped) frames: screen not changing?)" }
        }
    }
    $rows += [pscustomobject]$row
}
$ini = Get-Content "$build\bench-screen\tone-deaf.ini" | Where-Object { $_ -match '^(seconds|fps|width|height|video_kbps|codec|system|mic)=' }
$gpuName = (Get-CimInstance Win32_VideoController | Where-Object CurrentRefreshRate | ForEach-Object { "$($_.Name) ($($_.CurrentHorizontalResolution)x$($_.CurrentVerticalResolution) @ $($_.CurrentRefreshRate) Hz)" }) -join '; '
$out = @("# TAO vs Medal - side-by-side run", "",
    "- Date: $(Get-Date -Format 'yyyy-MM-dd HH:mm')",
    "- CPU: $((Get-CimInstance Win32_Processor).Name), $cores threads; RAM $([math]::Round((Get-CimInstance Win32_ComputerSystem).TotalPhysicalMemory/1GB)) GB",
    "- GPUs: $gpuName",
    "- Windows: $((Get-CimInstance Win32_OperatingSystem).Caption) build $((Get-CimInstance Win32_OperatingSystem).BuildNumber)",
    "- Game: TaoBenchGame, D3D11 borderless fullscreen on display $Monitor, uncapped (tearing), GPU-bound (shader iterations $Iterations)",
    "- TAO: $($ini -join ', ')",
    "- Medal: $medalNote; recorder $((Get-Content "$env:LOCALAPPDATA\Medal\version.json" -Raw | ConvertFrom-Json).RecorderHandler2Version)",
    "- $Warmup s warm-up, then $Rounds rounds; each phase $Seconds s. Cost = vs mean of the baselines just before and after.", "",
    "## Summary (mean over rounds)", "",
    "| Recorder | Game FPS cost | 1% low cost | Stutters (base -> rec) | CPU % of machine | RAM private MB | Working set MB | GPU 3D % | GPU encoder % | Processes |",
    "|---|---|---|---|---|---|---|---|---|---|")
foreach ($name in 'TAO screen', 'TAO game', 'Medal') {
    $s = @($rows | Where-Object { $_.phase -eq $name -and $_.flag -notlike 'INVALID*' }); if (-not $s) { continue }
    $m = { param($k) ($s | Measure-Object $k -Average).Average }
    $out += "| {0} | {1:N1}% | {2:N1}% | {3:N1} -> {4:N1} | {5:N2} | {6:N0} | {7:N0} | {8:N2} | {9:N2} | {10:N0} |" -f $name, (& $m fps_cost), (& $m low_cost), (& $m base_stutters), (& $m stutters), (& $m cpu), (& $m priv), (& $m ws), (& $m gpu3d), (& $m gpuenc), (& $m procs)
}
$out += "", "## Every phase", "", "| Phase | Round | Game FPS | 1% low | Max frame ms | Stutters | FPS cost | CPU % | Private MB | WS MB | GPU 3D % | GPU enc % | Procs | Valid |", "|---|---|---|---|---|---|---|---|---|---|---|---|---|---|"
foreach ($r in $rows) {
    $out += "| {0} | {1} | {2:N1} | {3:N1} | {4:N1} | {5} | {6} | {7:N2} | {8:N0} | {9:N0} | {10:N2} | {11:N2} | {12} | {13} |" -f $r.phase, $r.round, $r.fps, $r.low1, $r.max_ms, $r.stutters,
        $(if ($null -ne $r.fps_cost) { '{0:N1}%' -f $r.fps_cost } else { '-' }), $r.cpu, $r.priv, $r.ws, $r.gpu3d, $r.gpuenc, $r.procs, $(if ($r.flag) { $r.flag } else { '-' })
}
$out += "", "TAO self-reports (a TAO game row only counts if its report says source game):"
foreach ($j in Get-ChildItem "$build\bench-tao-*.json") { $out += "- $($j.BaseName): ``$((Get-Content $j.FullName -Raw).Trim())``" }
$file = "$PSScriptRoot\results-$(Get-Date -Format 'yyyyMMdd-HHmm').md"
$out | Set-Content $file -Encoding utf8
$out -join "`n"; "`nsaved $file"
