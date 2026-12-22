# "/update <exe>" replaces a tone deaf outside the install folder: waits for it to close, keeps its settings, starts the
# new one, and leaves the install folder alone. Uses small stand-in programs, so no real tone deaf is opened or closed.
# Run: powershell -ExecutionPolicy Bypass -File tests\update-copy.ps1
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot)
. .\tools\env.ps1
$t = "$PWD\build\update-test"; Remove-Item $t -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force "$t\src", "$t\assets", "$t\build", "$t\my copy" | Out-Null
Copy-Item src\setup.cpp, src\setup.rc, src\setup.manifest, src\version.h "$t\src"; Copy-Item assets\tone-deaf.ico "$t\assets"
# the stand-in: writes "<name>.txt" next to itself, then stays open for the given time
[IO.File]::WriteAllText("$t\stub.cpp", '#include <windows.h>
#include <string>
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    wchar_t p[MAX_PATH]; GetModuleFileNameW(nullptr, p, MAX_PATH); std::wstring d(p); d.resize(d.rfind(92) + 1);
    CloseHandle(CreateFileW((d + NAME + L".txt").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr));
    Sleep(MS);
    CloseHandle(CreateFileW((d + NAME + L"-closed.txt").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr));
}')
$f = '-O2','-static','-mwindows','-municode','-DUNICODE','-D_UNICODE','-D_WIN32_WINNT=0x0A00'
clang++ @f '-DNAME=L\"old\"' '-DMS=3000' "$t\stub.cpp" -o "$t\my copy\my tone deaf.exe"; if ($LASTEXITCODE) { throw 'stub' }
clang++ @f '-DNAME=L\"new\"' '-DMS=100' "$t\stub.cpp" -o "$t\build\payload.exe"; if ($LASTEXITCODE) { throw 'stub' }
Push-Location $t
x86_64-w64-mingw32-windres src\setup.rc -O coff -o build\setup.res.o; if ($LASTEXITCODE) { throw 'windres' }
clang++ @f -std=c++20 src\setup.cpp build\setup.res.o -o setup.exe -lole32 -lshell32 -luuid -ladvapi32; if ($LASTEXITCODE) { throw 'setup' }
Pop-Location
$c = "$t\my copy"; $exe = "$c\my tone deaf.exe"; $inst = "$env:LOCALAPPDATA\Programs\tone-deaf\tone-deaf.exe"
$before = (Get-FileHash $inst -ErrorAction SilentlyContinue).Hash
'mine' | Set-Content "$c\tone-deaf.ini"
$bad = 0; function Check($ok, $what) { if ($ok) { "PASS $what" } else { "FAIL $what"; $script:bad++ } }
Start-Process $exe; Start-Sleep -Milliseconds 500
$p = Start-Process "$t\setup.exe" -ArgumentList '/update', "`"$exe`"" -PassThru -Wait
Start-Sleep 1
Check ($p.ExitCode -eq 0) 'setup says it worked'
Check (Test-Path "$c\old-closed.txt") 'the old one closed by itself, it was not killed'
Check ((Get-FileHash $exe).Hash -eq (Get-FileHash "$t\build\payload.exe").Hash) 'the exe was replaced in place, under its own name'
Check (Test-Path "$c\new.txt") 'the new one was started'
Check ((Get-Content "$c\tone-deaf.ini") -eq 'mine') 'settings were kept'
Check (-not (Get-ChildItem $c -Filter *.new)) 'nothing left behind'
Check ((Get-FileHash $inst -ErrorAction SilentlyContinue).Hash -eq $before) 'the installed copy was not touched'
$p = Start-Process "$t\setup.exe" -ArgumentList '/S', '/update', "`"$t\missing\tone-deaf.exe`"" -PassThru -Wait
Check ($p.ExitCode -eq 2 -and -not (Test-Path "$t\missing")) 'a path that does not exist is refused'
Check ((Get-FileHash $inst -ErrorAction SilentlyContinue).Hash -eq $before) 'and does not turn into a normal install'
exit $bad
