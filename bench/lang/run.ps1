# C++ vs Rust: identical capture loop, alternating runs, same animated screen content.
# Run: powershell -ExecutionPolicy Bypass -File bench\lang\run.ps1 [-Runs 5] [-Seconds 20]
param([int]$Runs = 5, [int]$Seconds = 20)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent | Split-Path -Parent
. "$root\tools\env.ps1"
$cpp = "$PSScriptRoot\cpp\capbench.exe"
$rs = "$env:CARGO_TARGET_DIR\release\capbench.exe"
clang++ -O2 -std=c++20 -static -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 "$PSScriptRoot\cpp\capbench.cpp" -o $cpp -ld3d11 -ldxgi -ldwmapi -luser32 -lgdi32 -lpsapi
cargo build --release --quiet --manifest-path "$PSScriptRoot\rust\Cargo.toml"

$anim = Start-Process $cpp -ArgumentList '--animate' -PassThru
Start-Sleep 2
$rows = @()
try {
    for ($i = 1; $i -le $Runs; $i++) {
        $order = if ($i % 2) { @($cpp, $rs) } else { @($rs, $cpp) }   # alternate to cancel thermal drift
        foreach ($exe in $order) { $rows += (& $exe $Seconds | ConvertFrom-Json); Write-Host ($rows[-1] | ConvertTo-Json -Compress) }
    }
    $start = @{}
    foreach ($p in @(@('cpp', $cpp), @('rust', $rs))) {
        $t = 1..5 | ForEach-Object { (Measure-Command { & $p[1] 0 | Out-Null }).TotalMilliseconds }
        $start[$p[0]] = ($t | Measure-Object -Average).Average
    }
} finally { Stop-Process -Id $anim.Id -ErrorAction SilentlyContinue }

$gpu = (Get-CimInstance Win32_VideoController | Where-Object CurrentRefreshRate | ForEach-Object { "$($_.Name) @ $($_.CurrentRefreshRate) Hz" }) -join '; '
$cpu = (Get-CimInstance Win32_Processor).Name
$out = @("# C++ vs Rust capture-loop benchmark", "", "Date: $(Get-Date -Format 'yyyy-MM-dd HH:mm')  ", "CPU: $cpu  ", "GPU/display: $gpu  ",
    "Loop: Desktop Duplication (primary monitor) -> D3D11 VideoProcessor BGRA->NV12 1920x1080. $Runs alternating runs x $Seconds s each, animated window updating every refresh.  ",
    "Toolchains: clang++ (llvm-mingw) -O2 static; rustc (gnullvm) opt-level 3 + LTO. Same LLVM backend and linker.", "",
    "| | C++ | Rust |", "|---|---|---|")
$m = @{}
foreach ($l in 'cpp', 'rust') {
    $r = $rows | Where-Object lang -eq $l
    $f = ($r | Measure-Object frames -Sum).Sum; $c = ($r | Measure-Object loop_cpu_ms -Sum).Sum
    $per = $r | ForEach-Object { $_.loop_cpu_ms / [math]::Max(1, $_.frames) }
    $m[$l] = [ordered]@{
        fps = $f / ($Runs * $Seconds); cpu_per_frame_us = 1000 * $c / $f
        cpu_pf_min = 1000 * ($per | Measure-Object -Minimum).Minimum; cpu_pf_max = 1000 * ($per | Measure-Object -Maximum).Maximum
        cpu_pct = 100 * $c / ($Runs * $Seconds * 1000) / [Environment]::ProcessorCount
        init = ($r | Measure-Object init_cpu_ms -Average).Average
        ws = ($r | Measure-Object peak_ws_kb -Average).Average / 1024; priv = ($r | Measure-Object private_kb -Average).Average / 1024
    }
}
$size = @{ cpp = (Get-Item $cpp).Length / 1KB; rust = (Get-Item $rs).Length / 1KB }
$out += "| Captured FPS (avg) | {0:N0} | {1:N0} |" -f $m.cpp.fps, $m.rust.fps
$out += "| CPU per frame, loop only (us) | {0:N1} (runs {1:N1}-{2:N1}) | {3:N1} (runs {4:N1}-{5:N1}) |" -f $m.cpp.cpu_per_frame_us, $m.cpp.cpu_pf_min, $m.cpp.cpu_pf_max, $m.rust.cpu_per_frame_us, $m.rust.cpu_pf_min, $m.rust.cpu_pf_max
$out += "| CPU % of whole machine | {0:N2}% | {1:N2}% |" -f $m.cpp.cpu_pct, $m.rust.cpu_pct
$out += "| Init CPU (device + duplication setup, ms) | {0:N0} | {1:N0} |" -f $m.cpp.init, $m.rust.init
$out += "| Cold start to exit, wall (ms) | {0:N0} | {1:N0} |" -f $start.cpp, $start.rust
$out += "| Peak working set (MB) | {0:N1} | {1:N1} |" -f $m.cpp.ws, $m.rust.ws
$out += "| Private memory (MB) | {0:N1} | {1:N1} |" -f $m.cpp.priv, $m.rust.priv
$out += "| Binary size (KB, static) | {0:N0} | {1:N0} |" -f $size.cpp, $size.rust
$out += "", "Raw runs:", '```'
$out += $rows | ForEach-Object { $_ | ConvertTo-Json -Compress }
$out += '```'
$out | Set-Content "$PSScriptRoot\results.md" -Encoding utf8
$out[7..16] -join "`n"
