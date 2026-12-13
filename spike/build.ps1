# build.ps1 -- build and run the Phase 0 spike.
# Usage: pwsh -File HolyC\spike\build.ps1
$ErrorActionPreference = 'Stop'

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$out  = Join-Path $here 'build'
New-Item -ItemType Directory -Force -Path $out | Out-Null

$vcvars = $null
$vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
if (Test-Path $vswhere) {
  $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
  if ($vsPath) {
    $candidate = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
    if (Test-Path $candidate) { $vcvars = $candidate }
  }
}
if (-not $vcvars) { throw 'vcvars64.bat not found; install the MSVC x64 C++ tools' }

$inc = Join-Path $here 'include'
$src = @(
  (Join-Path $here 'tests\test_main.c'),
  (Join-Path $here 'src\hcrt.c'),
  (Join-Path $here 'src\jit.c')
) -join '" "'

Push-Location $out
try {
  $line = 'call "' + $vcvars + '" >nul && cl /nologo /W4 /O2 /I"' + $inc + '" /Fe:hcrt_test.exe "' + $src + '" /link /SUBSYSTEM:CONSOLE'
  cmd /c $line
  if ($LASTEXITCODE -ne 0) { throw "compile failed with exit code $LASTEXITCODE" }
  & (Join-Path $out 'hcrt_test.exe')
  exit $LASTEXITCODE
}
finally {
  Pop-Location
}
