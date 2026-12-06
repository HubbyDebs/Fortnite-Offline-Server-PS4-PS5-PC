# Builds ios/fnredir.dylib (arm64-apple-ios11.0) using portable Zig in ../tools/zig-*
param(
  [string]$DefaultTarget = "http://192.168.1.222:5595"
)
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Split-Path -Parent (Split-Path -Parent $here)
$zigDir = Get-ChildItem (Join-Path $repo "tools") -Directory -Filter "zig-*" | Select-Object -First 1
if (-not $zigDir) { throw "Zig not found under $repo\tools\zig-*" }
$zig = Join-Path $zigDir.FullName "zig.exe"
$out = Join-Path (Split-Path -Parent $here) "fnredir.dylib"

& $zig cc `
  -target aarch64-ios.11.0 `
  -O2 -fPIC -fno-stack-protector -shared `
  "-DFNREDIR_DEFAULT_TARGET=\`"$DefaultTarget\`"" `
  "-Wl,-install_name,@executable_path/Frameworks/fnredir.dylib" `
  (Join-Path $here "fnredir.c") `
  (Join-Path $here "stubs\libSystem.B.tbd") `
  (Join-Path $here "stubs\libobjc.A.tbd") `
  (Join-Path $here "stubs\Foundation.tbd") `
  -o $out

if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE" }
Write-Host "Built $out ($((Get-Item $out).Length) bytes)"
