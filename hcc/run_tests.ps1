# run_tests.ps1 -- acceptance tests for hcc.
# Covers: compiled execution, interpreter agreement, parameter mapping,
# JIT classification, lexing the in-repo fixture, and the Stage 1 self-hosting
# bootstrap (HolyC compiling HolyC).
#
#   pwsh -File hcc/run_tests.ps1                  everything
#   pwsh -File hcc/run_tests.ps1 -SkipBootstrap   skip the slow bootstrap
param([switch]$SkipBootstrap)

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

# ----------------------------------------------------- 8. holyshell scripts
# HolyShell links the same libholyc the CLI does, so a script must produce the
# same output in either mode. The shell lives beside hcc.exe.
$shell = Join-Path $here 'build\holyshell.exe'
if (-not (Test-Path $shell)) { throw "missing holyshell: $shell (run build.ps1)" }

function Run-Shell([string[]]$a) {
  $out = & $shell @a 2>&1
  return @{
    Code = $LASTEXITCODE
    Out  = (($out | Out-String) -replace "`r", '').Trim()
  }
}

$s = Run-Shell @((Join-Path $here 'tests\fib.HC'))
Check 'holyshell fib script' $s.Code 0
Check 'holyshell fib matches hcc run' $s.Out (Run-Hcc @('run', (Join-Path $here 'tests\fib.HC'))).Out

$s = Run-Shell @('--interp', (Join-Path $here 'tests\fib.HC'))
Check 'holyshell --interp fib matches hcc interp' $s.Out (Run-Hcc @('interp', (Join-Path $here 'tests\fib.HC'))).Out

$s = Run-Shell @('--jit', (Join-Path $here 'tests\core.HC'))
Same 'holyshell --jit core matches interpreter' $s.Out (Run-Hcc @('interp', (Join-Path $here 'tests\core.HC'))).Out

$s = Run-Shell @((Join-Path $here 'examples\gcd.HC'))
Check 'holyshell gcd example' $s.Out "gcd(1071,462)=21`nlcm(21,6)=42`ngcd(17,5)=1"

# Missing file: a diagnostic on stderr and a non-zero exit, not a crash.
$s = Run-Shell @((Join-Path $here 'tests\does_not_exist.HC'))
Check 'holyshell missing file exits non-zero' ($s.Code -ne 0) $true
Check 'holyshell missing file reports the open failure' ($s.Out -match 'cannot open') $true

# ------------------------------------------------------- 9. holyshell REPL
# Piped sessions are the automated-test path: no prompt, no greeting, and
# definitions, globals, mode switches and :reset all behave as documented.
$session = Join-Path $here '..\holyshell\tests\repl_session.txt'
$expect  = Join-Path $here '..\holyshell\tests\repl_expected.txt'
if (-not (Test-Path $session)) { throw "missing REPL session: $session" }
$piped = ((Get-Content -Raw $session | & $shell) | Out-String) -replace "`r", ''
$piped = $piped.TrimEnd()
$wanted = ((Get-Content -Raw $expect) -replace "`r", '').TrimEnd()
Check 'holyshell piped REPL output' $piped $wanted

# A session-level check that does not depend on the fixture file: functions
# defined interactively are callable, and an expression is echoed.
$inline = @('I64 Sq(I64 n) {', '  return n * n;', '}', 'Sq(9);', ':q') -join "`n"
$inlineOut = (($inline | & $shell) | Out-String) -replace "`r", ''
Check 'holyshell REPL evaluates a defined function' (($inlineOut.Trim()) -eq '81') $true

# Errors are caught, not fatal: the session keeps going after a bad line.
# Note that "1 +" is NOT an error: the next line continues the expression.
$errSession = @('1 + * 2;', '2 + 2;', ':q') -join "`n"
$errOut = (($errSession | & $shell) | Out-String) -replace "`r", ''
Check 'holyshell REPL survives a syntax error' ($errOut -match 'error:') $true
Check 'holyshell REPL keeps running after an error' ($errOut -match '(?m)^4$') $true

# An expression left open on one line continues on the next, and a runtime
# error (not a parse error) is also contained.
$contOut = ((@('1 +', '2 + 2;', ':q') -join "`n" | & $shell) | Out-String) -replace "`r", ''
Check 'holyshell REPL continues an incomplete expression' ($contOut.Trim()) '5'
$runErrOut = ((@('Nope(1);', '2 + 2;', ':q') -join "`n" | & $shell) | Out-String) -replace "`r", ''
Check 'holyshell REPL reports a runtime error' ($runErrOut -match 'runtime error:.*Nope') $true
Check 'holyshell REPL survives a runtime error' ($runErrOut -match '(?m)^4$') $true

# ------------------------------------------------- 10. Stage 0 language surface
# The milestone's promise: `run` (JIT, with clean interpreter fallback) and
# `interp` (the reference interpreter) agree on every program. Each stage0 file
# is checked twice over: identical output in both engines, and an exact match
# against a recorded transcript, so a drift in *both* engines still fails.

# A temp file inside the build tree, so the I/O test never depends on the
# current directory and never writes outside it.
$tmpFile = Join-Path $here 'build\stage0_io_tmp.txt'

$stage0 = @(
  @{ File = 'stage0_prep.HC';      Args = @() },
  @{ File = 'stage0_ptr_class.HC'; Args = @() },
  @{ File = 'stage0_switch.HC';    Args = @() },
  @{ File = 'stage0_io.HC';        Args = @($tmpFile) }
)

foreach ($t in $stage0) {
  $path = Join-Path $here "tests\$($t.File)"
  $run    = Run-Hcc (@('run', $path) + $t.Args)
  $interp = Run-Hcc (@('interp', $path) + $t.Args)

  Same $t.File $run.Out $interp.Out
  Check "$($t.File) exits 0" $run.Code 0
  Check "$($t.File) interpreter exits 0" $interp.Code 0

  # Recorded transcript: catch a change that moves both engines together.
  $expectPath = Join-Path $here ("tests\$($t.File -replace '\.HC$', '.expected.txt')")
  if (Test-Path $expectPath) {
    $want = ((Get-Content -Raw $expectPath) -replace "`r", '').TrimEnd()
    Check "$($t.File) output" $run.Out $want
  }
}

# switch/case/dft is a core control construct, so it must compile natively.
$info = (Run-Hcc @('jitinfo', (Join-Path $here 'tests\stage0_switch.HC'))).Out
Check 'stage0_switch compiles natively' ($info -match 'interp: \(none\)') $true

# Pointers, classes and arrays are beyond the integer-slot backend, so those
# functions are interpreted: the documented fallback, whose output the checks
# above already prove identical to compiled code.
$info = (Run-Hcc @('jitinfo', (Join-Path $here 'tests\stage0_ptr_class.HC'))).Out
Check 'stage0_ptr_class falls back to interpreter' ($info -match 'interp:.*Main') $true

# ------------------------------------------------------- 11. argv and Exit
# Main(argc, argv) receives the file name as argv[0] and each extra argument
# after it, in both engines; Exit(code) ends the program with that code.
$argFile = Join-Path $here 'tests\stage0_argv.HC'
if (-not (Test-Path $argFile)) { throw "missing argv test: $argFile" }

$r = Run-Hcc @('run', $argFile, 'one', 'two three')
Check 'argv argc' (Lines $r.Out)[0] 'argc=3'
Check 'argv[0] names the script' ($r.Out -match 'argv0_has_hc=1') $true
Check 'argv[1]' ($r.Out -match '(?m)^1=one$') $true
Check 'argv[2] keeps its embedded space' ($r.Out -match '(?m)^2=two three$') $true
Same 'argv' $r.Out (Run-Hcc @('interp', $argFile, 'one', 'two three')).Out

$r = Run-Hcc @('run', $argFile)
Check 'argv with no extra arguments' (Lines $r.Out)[0] 'argc=1'

$r = Run-Hcc @('run', $argFile, '--exit', '3')
Check 'Exit(3) under run' $r.Code 3
$r = Run-Hcc @('interp', $argFile, '--exit', '3')
Check 'Exit(3) under interp' $r.Code 3

# ------------------------------------------------- 12. preprocessor guards
# #include resolves beside the including file, so the fixture works from any
# working directory (ctest runs from the build tree). Cycles and missing
# targets are diagnostics, not hangs.
$prep = Run-Hcc @('run', (Join-Path $here 'tests\stage0_prep.HC'))
Check 'include resolves beside the includer' ($prep.Out -match 'greet=included!') $true
Check 'include cycle is reported' ((Run-Hcc @('lex', (Join-Path $here 'tests\pp_cycle.HC'))).Out -match 'include cycle') $true
Check 'missing include is reported' ((Run-Hcc @('lex', (Join-Path $here 'tests\pp_missing.HC'))).Out -match 'cannot find') $true

# ------------------------------------------- 13. Stage 1 self-hosting bootstrap
# `stage1/holyc.HC` is a HolyC compiler written in HolyC. `stage1/test_bootstrap.ps1`
# checks the whole chain: Stage 0 (hcc) compiles Stage 1 to stage2.hcb, Stage 2
# compiles the same source to stage3.hcb, and those two images must be identical
# byte for byte. It also requires Stage 2 to reproduce hcc's own output for every
# sample program. That is the milestone-5 gate, so it runs here too; -SkipBootstrap
# is for iterating on the C side without paying for the deep computation.
if (-not $SkipBootstrap) {
  $boot = Join-Path $here '..\stage1\test_bootstrap.ps1'
  if (-not (Test-Path $boot)) { throw "missing bootstrap script: $boot" }
  Write-Output ''
  Write-Output '== Stage 1 bootstrap (stage1/test_bootstrap.ps1) =='
  $prev = $ErrorActionPreference
  $ErrorActionPreference = 'Continue'
  $bootOut = & pwsh -NoProfile -File $boot 2>&1
  $bootCode = $LASTEXITCODE
  $ErrorActionPreference = $prev
  foreach ($line in ($bootOut | Out-String) -split "`n" | Where-Object { $_ -match '^(PASS|FAIL|==|\s+stage)' }) {
    Write-Output $line.TrimEnd()
  }
  $last = ($bootOut | Out-String) -split "`n" | Where-Object { $_ -match 'passed, .* failed' }
  if ($last) { Write-Output $last.Trim() }
  Check 'Stage 1 bootstrap' $bootCode 0
}

Write-Output ''
Write-Output ("{0} passed, {1} failed" -f $pass, $fail)
if ($fail -gt 0) { exit 1 }
