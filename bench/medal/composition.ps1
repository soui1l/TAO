# Where does a screen recorder's FPS cost come from? Same synthetic game, phases:
#   baseline | duplication only (no GPU work) | baseline | full TAO | baseline
# If "duplication only" already costs most of TAO's FPS loss, the cost is Windows compositing the game for the
# duplicator (independent flip disabled), not TAO's conversion/encoding.
#   powershell -ExecutionPolicy Bypass -File bench\medal\composition.ps1 [-Seconds 25] [-Rounds 2]
param([int]$Seconds = 25, [int]$Rounds = 2, [int]$Warmup = 45)
$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
. "$root\tools\env.ps1"
$cap = "$root\bench\lang\cpp\capbench.exe"
clang++ -O2 -std=c++20 -static -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 "$root\bench\lang\cpp\capbench.cpp" -o $cap -ld3d11 -ldxgi -ldwmapi -luser32 -lgdi32 -lpsapi
Add-Type -Namespace W -Name U -MemberDefinition '[DllImport("user32.dll")] public static extern IntPtr FindWindow(string c, string n); [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);'
$freq = [Diagnostics.Stopwatch]::Frequency
$bin = "$root\build\frames-comp.bin"
$g = Start-Process "$root\build\TaoBenchGame.exe" -ArgumentList $bin, 256 -PassThru
Start-Sleep $Warmup
$ph = @()
function Mark($name, [scriptblock]$run) { $t0 = [Diagnostics.Stopwatch]::GetTimestamp(); & $run; $script:ph += [pscustomobject]@{ name = $name; t0 = $t0; t1 = [Diagnostics.Stopwatch]::GetTimestamp() } }
Mark 'baseline' { Start-Sleep $Seconds }
for ($r = 0; $r -lt $Rounds; $r++) {
    # Hidden: a console window over the game would itself force composition and inflate this phase.
    $p = Start-Process $cap -ArgumentList '--duponly', ($Seconds + 6) -WindowStyle Hidden -PassThru; Start-Sleep 3
    Mark 'duplication only' { Start-Sleep $Seconds }; $p.WaitForExit(15000) | Out-Null; Start-Sleep 2
    Mark 'baseline' { Start-Sleep $Seconds }
    $p = Start-Process "$root\dist\tone-deaf.exe" -ArgumentList '--bench', ($Seconds + 6), "$root\build\comp-tao.json" -PassThru; Start-Sleep 4
    Mark 'full TAO' { Start-Sleep $Seconds }; $p.WaitForExit(30000) | Out-Null; Start-Sleep 2
    Mark 'baseline' { Start-Sleep $Seconds }
}
while (($h = [W.U]::FindWindow('TaoBenchGame', [NullString]::Value)) -ne [IntPtr]::Zero) { [W.U]::PostMessage($h, 0x10, 0, 0) | Out-Null; Start-Sleep -Milliseconds 700 }
$g.WaitForExit(10000) | Out-Null
$b = [IO.File]::ReadAllBytes($bin); $s = New-Object 'long[]' ($b.Length / 8); [Buffer]::BlockCopy($b, 0, $s, 0, $b.Length)
function Fps($t0, $t1) { $n = 0; foreach ($x in $s) { if ($x -ge $t0 -and $x -le $t1) { $n++ } }; $n / (($t1 - $t0) / $freq) }
$out = @("| Phase | Game FPS | Cost vs neighbouring baselines |", "|---|---|---|")
for ($i = 0; $i -lt $ph.Count; $i++) {
    $f = Fps $ph[$i].t0 $ph[$i].t1; $cost = '-'
    if ($ph[$i].name -ne 'baseline') { $base = ((Fps $ph[$i - 1].t0 $ph[$i - 1].t1) + (Fps $ph[$i + 1].t0 $ph[$i + 1].t1)) / 2; $cost = '{0:N1}%' -f (100 * (1 - $f / $base)) }
    $out += "| {0} | {1:N1} | {2} |" -f $ph[$i].name, $f, $cost
}
$out | Set-Content "$PSScriptRoot\composition-$(Get-Date -Format 'yyyyMMdd-HHmm').md" -Encoding utf8
$out -join "`n"
