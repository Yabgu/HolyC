# run_tests.ps1 -- acceptance tests for hcc.
# Covers: compiled execution, interpreter agreement, parameter mapping,
# JIT classification, and lexing the in-repo fixture.
$ErrorActionPreference = 'Stop'

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$hcc  = Join-Path $here 'build\hcc.exe'
if (-not (Test-Path $hcc)) { & (Join-Path $here 'build.ps1') | Out-Null }

$pass = 0
$fail = 0

function Check($name, $actual, $expected) {
  if ($actual -eq $expected) {
    $script:pass++
    Write-Output ("PASS  {0}" -f $name)
  } else {
    $script:fail++
    Write-Output ("FAIL  {0}`n      got:      {1}`n      expected: {2}" -f $name, ($actual -join '|'), ($expected -join '|'))
  }
}

function Run-Hcc([string[]]$a) {
  $out = & $hcc @a 2>&1
  return @{
    Code = $LASTEXITCODE
    Out  = (($out | Out-String) -replace "`r", '').Trim()
  }
}

function Lines($text) {
  if ([string]::IsNullOrEmpty($text)) { return @() }
  return @($text -split "`n" | Where-Object { $_ -ne '' })
}

function Same($name, $a, $b) {
  Check "$name (compiled == interpreted)" $a $b
}

# ---------------------------------------------------------------- 1. basics
$r = Run-Hcc @('run', (Join-Path $here 'tests\hello.HC'))
Check 'run hello.HC' $r.Out 'Hello, HolyC!'
Same 'hello' $r.Out (Run-Hcc @('interp', (Join-Path $here 'tests\hello.HC'))).Out

# ------------------------------------------------------- 2. compiled recursion
$run   = Run-Hcc @('run', (Join-Path $here 'tests\fib.HC'))
$interp = Run-Hcc @('interp', (Join-Path $here 'tests\fib.HC'))
$lines = Lines $run.Out
Check 'fib line count' $lines.Count 10
Check 'fib(0)' $lines[0] 'Fib(0)=0'
Check 'fib(9)' $lines[9] 'Fib(9)=34'
Same 'fib' $run.Out $interp.Out

$info = (Run-Hcc @('jitinfo', (Join-Path $here 'tests\fib.HC'))).Out
Check 'fib is fully compiled' ($info -match 'jit:.*Fib\(') $true
Check 'fib needs no interpreter' ($info -match 'interp: \(none\)') $true

# ---------------------------------------- 3. float functions fall back cleanly
$run   = Run-Hcc @('run', (Join-Path $here 'tests\core.HC'))
$interp = Run-Hcc @('interp', (Join-Path $here 'tests\core.HC'))
$lines = Lines $run.Out
Check 'while sum' $lines[0] 'sum=10'
Check 'do-while' $lines[1] 'after do-while sum=7'
Check 'if/float/char' $lines[2] 'sqrt-ish ok: holy 97 3.000000'
Check 'hex/char/string' $lines[3] 'FF H holy'
Same 'float fallback' $run.Out $interp.Out
$info = (Run-Hcc @('jitinfo', (Join-Path $here 'tests\core.HC'))).Out
Check 'F64 function is interpreted' ($info -match 'interp:.*Main') $true

# ------------------------------------------------- 4. parameter-mapping regression
$run = Run-Hcc @('run', (Join-Path $here 'tests\params.HC'))
Check 'params: each slot gets its own argument' $run.Out '10 3 7'
Same 'params' $run.Out (Run-Hcc @('interp', (Join-Path $here 'tests\params.HC'))).Out
foreach ($case in @(@('First',10,3,10), @('Second',10,3,3), @('Sub',10,3,7))) {
  $r = Run-Hcc @('jit', (Join-Path $here 'tests\params.HC'), $case[0], "$($case[1])", "$($case[2])")
  if ($r.Out -match '= (-?\d+)') { $got = [int64]$Matches[1] } else { $got = 'no result' }
  Check ("jit {0}({1},{2})" -f $case[0], $case[1], $case[2]) $got $case[3]
  Remove-Variable -Name Matches -ErrorAction SilentlyContinue
}

# ------------------------------------------------------------- 5. examples
$examples = @(
  @{ File = 'gcd.HC';     Expect = "gcd(1071,462)=21`nlcm(21,6)=42`ngcd(17,5)=1" },
  @{ File = 'collatz.HC'; Expect = "steps(1)=0`nsteps(2)=1`nsteps(3)=7`nsteps(4)=2`nsteps(5)=5`nsteps(6)=8`nsteps(7)=16`nsteps(8)=3`nsteps(9)=19`nsteps(10)=6" },
  @{ File = 'primes.HC';  Expect = 'primes below 100: 25' }
)
foreach ($ex in $examples) {
  $path = Join-Path $here "examples\$($ex.File)"
  $run = Run-Hcc @('run', $path)
  Same $ex.File $run.Out (Run-Hcc @('interp', $path)).Out
  Check ("{0} output" -f $ex.File) $run.Out $ex.Expect
  $info = (Run-Hcc @('jitinfo', $path)).Out
  Check ("{0} compiles" -f $ex.File) ($info -match 'interp: \(none\)') $true
}

# ------------------------------------------------------- 6. arithmetic agreement
$run = Run-Hcc @('run', (Join-Path $here 'tests\mix.HC'))
Check 'interpreted Mix(7,3)' $run.Out 'Mix(7,3)=51'
Same 'mix' $run.Out (Run-Hcc @('interp', (Join-Path $here 'tests\mix.HC'))).Out
foreach ($pair in @(@(7,3), @(12,5), @(9,4), @(100,7))) {
  $a = $pair[0]; $b = $pair[1]
  $expected = ($a * $b + [int]($a / $b)) - ($a % $b) + ($a -shl 2) + ($b -shr 1)
  if ($a -lt $b) { $expected++ }
  if ($a -eq $b) { $expected++ }
  $r = Run-Hcc @('jit', (Join-Path $here 'tests\mix.HC'), 'Mix', "$a", "$b")
  if ($r.Out -match '= (-?\d+)') { $got = [int64]$Matches[1] } else { $got = 'no result' }
  Check ("jit Mix({0},{1})" -f $a, $b) $got $expected
  Remove-Variable -Name Matches -ErrorAction SilentlyContinue
}

# --------------------------------------------------------------- 7. lexer
# In-repo fixture: no dependency on a TempleOS checkout. Covers both comment
# forms, hex/binary/float/char/multi-char/string literals, keywords, the
# operator set, and #define/#include tokens.
$fixture = Join-Path $here 'tests\lex_fixture.HC'
if (-not (Test-Path $fixture)) { throw "missing lexer fixture: $fixture" }
$r = Run-Hcc @('lex', $fixture)
Check 'lex tests/lex_fixture.HC tokenizes' ($r.Out -match '\d+ tokens') $true
Check 'lex fixture hides block-comment sentinel' ($r.Out -match 'block_sentinel_AAA') $false
Check 'lex fixture hides line-comment sentinel' ($r.Out -match 'line_sentinel_BBB') $false
Check 'lex fixture keeps keywords' ($r.Out -match '\bclass\b' -and $r.Out -match '\bswitch\b' -and $r.Out -match '\bcase\b') $true
Check 'lex fixture keeps multi-char constant' ($r.Out -match 'CHAR') $true

Write-Output ''
Write-Output ("{0} passed, {1} failed" -f $pass, $fail)
if ($fail -gt 0) { exit 1 }