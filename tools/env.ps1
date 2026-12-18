# Dot-source before building:  . .\tools\env.ps1
$env:RUSTUP_HOME = 'D:\TAO-dev\rustup'
$env:CARGO_HOME = 'D:\TAO-dev\cargo'
$llvm = (Get-ChildItem D:\TAO-dev -Directory -Filter 'llvm-mingw-*' | Select-Object -First 1).FullName
$env:Path = "D:\TAO-dev\cargo\bin;$llvm\bin;$env:Path"
$env:CARGO_TARGET_DIR = 'D:\TAO-dev\target'
