# test_bootstrap.ps1 -- Stage 1 -> Stage 2 -> Stage 3 fixed-point verification.
#
#   pwsh -File stage1/test_bootstrap.ps1
#
# Stage 0 is `hcc` (the C99 compiler). It compiles Stage 1 (holyc.HC, written
# in HolyC) to build/stage2.hcb. Stage 2 then compiles the same source to
# build/stage3.hcb. Those two images must be byte-for-byte identical: that is
# the fixed point, and the proof that HolyC compiles HolyC.
#
# Beyond the fixed point, every test program is compiled and run by Stage 2 and
# its output compared with what `hcc` itself produces, so the bootstrap cannot
# agree with itself while both are wrong.
#
# Exit status is 0 only when every check passes. No git commit is performed.
$ErrorActionPreference = 'Stop'

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent $here
$hcc  = Join-Path $root 'hcc\build\hcc.exe'
$src  = Join-Path $here 'holyc.HC'
$out  = Join-Path $root 'build\stage1'

if (-not (Test-Path $hcc)) { throw "missing $hcc -- run hcc/build.ps1 first" }
if (-not (Test-Path $src)) { throw "missing $src" }
New-Item -ItemType Directory -Force -Path $out | Out-Null

$pass = 0
$fail = 0

function Check($name, $actual, $expected) {
  if ($actual -eq $expected) {
    $script:pass++
    Write-Output ("PASS  {0}" -f $name)
  } else {
    $script:fail++
    Write-Output ("FAIL  {0}`n      got:      {1}`n      expected: {2}" -f $name, $actual, $expected)
  }
}

# Run hcc with the given arguments, returning exit code and stdout text.
function Run-Hcc([string[]]$a) {
  $prev = $ErrorActionPreference
  $ErrorActionPreference = 'Continue'
  $out = & $hcc @a 2>&1
  $code = $LASTEXITCODE
  $ErrorActionPreference = $prev
  return @{ Code = $code; Out = (($out | Out-String) -replace "`r", '').Trim() }
}

$stage2 = Join-Path $out 'stage2.hcb'
$stage3 = Join-Path $out 'stage3.hcb'

# ---------------------------------------------------------- 1. Stage 1 -> 2
Write-Output '== Stage 1 compiles itself (Stage 0 -> Stage 1 -> stage2.hcb) =='
$sw = [Diagnostics.Stopwatch]::StartNew()
$r = Run-Hcc @('run', $src, 'compile', $src, '-o', $stage2)
$sw.Stop()
Check 'stage2.hcb is produced' (Test-Path $stage2) $true
Check 'stage2 compile exits 0' $r.Code 0
if ($r.Code -ne 0) { Write-Output $r.Out }
Write-Output ("      stage2 built in {0:N0}s ({1:N0} bytes)" -f $sw.Elapsed.TotalSeconds, (Get-Item $stage2).Length)

# ---------------------------------------------------------- 2. Stage 2 -> 3
Write-Output '== Stage 2 compiles Stage 1 (stage2.hcb -> stage3.hcb) =='
$sw = [Diagnostics.Stopwatch]::StartNew()
$r = Run-Hcc @('run', $src, 'exec', $stage2, '--', 'compile', $src, '-o', $stage3)
$sw.Stop()
Check 'stage3.hcb is produced' (Test-Path $stage3) $true
Check 'stage3 compile exits 0' $r.Code 0
if ($r.Code -ne 0) { Write-Output $r.Out }
Write-Output ("      stage3 built in {0:N0}s ({1:N0} bytes)" -f $sw.Elapsed.TotalSeconds, (Get-Item $stage3).Length)

# --------------------------------------------------- 3. the fixed point
Write-Output '== fixed point: stage2.hcb == stage3.hcb, byte for byte =='
$a = [IO.File]::ReadAllBytes($stage2)
$b = [IO.File]::ReadAllBytes($stage3)
Check 'stage2 and stage3 are the same length' $a.Length $b.Length
$diff = -1
if ($a.Length -eq $b.Length) {
  for ($i = 0; $i -lt $a.Length; $i++) {
    if ($a[$i] -ne $b[$i]) { $diff = $i; break }
  }
}
Check 'stage2 and stage3 are byte-identical' $diff -1
if ($diff -ge 0) {
  Write-Output ("      first difference at byte {0}: stage2=0x{1:x2} stage3=0x{2:x2}" -f $diff, $a[$diff], $b[$diff])
}
Check 'stage2 begins with the HCB1 magic' ([Text.Encoding]::ASCII.GetString($a, 0, 4)) 'HCB1'

# ------------------------------------- 4. Stage 2 reproduces hcc's output
# Every program is compiled by Stage 2 and executed, then compared with what
# `hcc run` prints. `hcc interp` is the reference semantic definition, so the
# check is against the language, not against Stage 1 itself.
Write-Output '== Stage 2 output matches hcc =='

$progs = @(
  @{ Dir = 'tests';    Name = 'hello.HC';            Args = @() },
  @{ Dir = 'tests';    Name = 'fib.HC';              Args = @() },
  @{ Dir = 'tests';    Name = 'core.HC';             Args = @() },
  @{ Dir = 'tests';    Name = 'params.HC';           Args = @() },
  @{ Dir = 'tests';    Name = 'mix.HC';              Args = @() },
  @{ Dir = 'tests';    Name = 'stage0_prep.HC';      Args = @() },
  @{ Dir = 'tests';    Name = 'stage0_ptr_class.HC'; Args = @() },
  @{ Dir = 'tests';    Name = 'stage0_switch.HC';    Args = @() },
  @{ Dir = 'tests';    Name = 'stage0_io.HC';        Args = @('__IO__') },
  @{ Dir = 'examples'; Name = 'gcd.HC';              Args = @() },
  @{ Dir = 'examples'; Name = 'collatz.HC';          Args = @() },
  @{ Dir = 'examples'; Name = 'primes.HC';           Args = @() }
)

foreach ($p in $progs) {
  $path = Join-Path $root ("hcc\{0}\{1}" -f $p.Dir, $p.Name)
  if (-not (Test-Path $path)) { throw "missing test program: $path" }

  # A temp file beside the image, so the I/O test never writes outside the
  # build tree and never depends on the current directory.
  $ioFile = Join-Path $out ("io_{0}.txt" -f ($p.Name -replace '\.HC$', ''))

  $refArgs = @('run', $path)
  $tArgs   = @()
  if ($p.Args.Count -gt 0 -and $p.Args[0] -eq '__IO__') { $tArgs = @($ioFile) }

  $ref = Run-Hcc ($refArgs + $tArgs)
  if ($ref.Code -ne 0) { throw ("hcc run failed for {0}: {1}" -f $p.Name, $ref.Out) }

  # Stage 2: compile, then execute the image the same way hcc would.
  $hcb = Join-Path $out ("{0}.stage2.hcb" -f ($p.Name -replace '\.HC$', ''))
  $c = Run-Hcc @('run', $src, 'exec', $stage2, '--', 'compile', $path, '-o', $hcb)
  if ($c.Code -ne 0) {
    $fail++
    Write-Output ("FAIL  {0}: Stage 2 could not compile it`n      {1}" -f $p.Name, $c.Out)
    continue
  }
  $runArgs = @('run', $src, 'exec', $hcb)
  if ($tArgs.Count -gt 0) { $runArgs += @('--') + $tArgs }
  $got = Run-Hcc $runArgs
  if ($got.Code -ne 0) {
    $fail++
    Write-Output ("FAIL  {0}: the Stage 2 image failed to run`n      {1}" -f $p.Name, $got.Out)
    continue
  }
  Check ("{0} output" -f $p.Name) $got.Out $ref.Out
}

# ---------------------------------- 5. Stage 3 is a working compiler too
# The fixed point says stage3.hcb is the same bytes as stage2.hcb. This proves
# it is also a usable compiler: it builds hello.HC and the result runs.
Write-Output '== stage3.hcb compiles and runs hello.HC =='
$h3 = Join-Path $out 'hello.stage3.hcb'
$r = Run-Hcc @('run', $src, 'exec', $stage3, '--', 'compile', (Join-Path $root 'hcc\tests\hello.HC'), '-o', $h3)
Check 'stage3 compiles hello.HC' $r.Code 0
$e = Run-Hcc @('run', $src, 'exec', $h3)
Check 'stage3-compiled hello runs' $e.Out 'Hello, HolyC!'

# ------------------------------------------------------------ 6. exec
# `exec <input.hcb>` runs an existing image, and `-- args` reach the program.
Write-Output '== exec and program arguments =='
$argvHcb = Join-Path $out 'argv.hcb'
$r = Run-Hcc @('run', $src, 'compile', (Join-Path $root 'hcc\tests\stage0_argv.HC'), '-o', $argvHcb)
Check 'compile stage0_argv.HC' $r.Code 0
$r = Run-Hcc @('run', $src, 'exec', $argvHcb, '--', 'one', 'two three')
Check 'exec passes arguments to Main' ($r.Out -match '(?m)^1=one$') $true
Check 'exec keeps an embedded space' ($r.Out -match '(?m)^2=two three$') $true

Write-Output ''
Write-Output ("{0} passed, {1} failed" -f $pass, $fail)
if ($fail -gt 0) { exit 1 }
