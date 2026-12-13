# build.ps1 -- build hcc and holyshell against libholyc, with MSVC at /W4.
#
#   pwsh -File hcc/build.ps1
#
# Outputs hcc/build/hcc.exe and hcc/build/holyshell.exe. Sources come from
# libholyc/ (the library), spike/src (hcrt + the executable arena) and
# hcc/hcc_main.c. No TempleOS checkout, no assembler.
$ErrorActionPreference = 'Stop'

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent $here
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

$inc = @(
  (Join-Path $root 'libholyc\include'),
  (Join-Path $root 'spike\include')
)
$incArgs = ($inc | ForEach-Object { '/I"' + $_ + '"' }) -join ' '

$lib = @(
  (Join-Path $root 'libholyc\src\hc_front.c'),
  (Join-Path $root 'libholyc\src\hc_interp.c'),
  (Join-Path $root 'libholyc\src\hc_jit.c'),
  (Join-Path $root 'spike\src\hcrt.c'),
  (Join-Path $root 'spike\src\jit.c')
)

$targets = @(
  @{ Exe = 'hcc.exe';       Main = (Join-Path $here 'hcc_main.c') },
  @{ Exe = 'holyshell.exe'; Main = (Join-Path $root 'holyshell\main.c') }
)

Push-Location $out
try {
  foreach ($t in $targets) {
    $srcs = (@($t.Main) + $lib | ForEach-Object { '"' + $_ + '"' }) -join ' '
    $line = 'call "' + $vcvars + '" >nul && cl /nologo /W4 /O2 ' + $incArgs +
            ' /Fe:' + $t.Exe + ' ' + $srcs + ' /link /SUBSYSTEM:CONSOLE'
    cmd /c $line
    if ($LASTEXITCODE -ne 0) { throw "compile of $($t.Exe) failed with exit code $LASTEXITCODE" }
    Write-Output ("built {0}" -f (Join-Path $out $t.Exe))
  }
}
finally {
  Pop-Location
}
