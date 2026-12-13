# build.ps1 -- build the standalone HolyC front end (hcc).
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

$inc    = Join-Path $here '..\spike\include'
$jitSrc = Join-Path $here '..\spike\src\jit.c'
$src    = Join-Path $here 'hcc.c'

Push-Location $out
try {
  $line = 'call "' + $vcvars + '" >nul && cl /nologo /W4 /O2 /I"' + $inc + '" /Fe:hcc.exe "' + $src + '" "' + $jitSrc + '" /link /SUBSYSTEM:CONSOLE'
  cmd /c $line
  if ($LASTEXITCODE -ne 0) { throw "compile failed with exit code $LASTEXITCODE" }
  Write-Output "built $out\hcc.exe"
}
finally {
  Pop-Location
}