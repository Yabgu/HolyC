# HolyC standalone compiler — extraction work

Two tracks live here. Both aim at the same thing: HolyC as its own language,
on a plain host, with no TempleOS underneath.

**Track B — `hcc` (works today).** A native HolyC compiler: lexer, parser,
function-level x86-64 JIT, and an interpreter as the reference/fallback.
No kernel, no Adam, no DolDoc.
See [docs/HOLYC.md](docs/HOLYC.md).

```
pwsh -File HolyC\hcc\build.ps1      # build
pwsh -File HolyC\hcc\run_tests.ps1  # 35 acceptance checks
```

```
$ HolyC\hcc\build\hcc.exe run HolyC\hcc\tests\fib.HC
Fib(0)=0
...
Fib(9)=34

$ HolyC\hcc\build\hcc.exe jitinfo HolyC\hcc\tests\fib.HC
jit: Main(123B) Fib(235B)  total 358B in 1048576B arena
interp: (none)
```

`run` compiles the program and executes machine code. `interp` runs the same
program through the interpreter; the tests assert the two produce identical
output. Fib(30) is ~122x faster compiled than interpreted on this machine.

**Track A — port the real compiler.** The TempleOS compiler is 18,149 lines of
HolyC with no AST and an x86-shaped IR. Its blocker is bootstrap. The measured
kernel dependency (66 host symbols), the phase plan, and the LLVM analysis are
in [docs/PLAN.md](docs/PLAN.md).

The Phase 0 spike under `spike/` proves the substrate Track A needs: a host
runtime implementing the measured API, and an executable arena with the same
absolute-address model the existing JIT uses. 50/50 checks pass; `hcc` reuses
that arena.

## Layout

```
HolyC/
  docs/HOLYC.md     the standalone language, code generation, limits (Track B)
  docs/PLAN.md      extraction plan, measured seam, LLVM analysis (Track A)
  hcc/hcc.c         the whole compiler + JIT, single file
  hcc/examples/     integer programs, fully compiled: gcd, collatz, primes
  hcc/tests/        hello, fib, core (floats), params, mix
  hcc/build.ps1     build
  hcc/run_tests.ps1 35 checks incl. compiled == interpreted
  spike/include/    hcrt.h, jit.h
  spike/src/        hcrt.c, jit.c
  spike/tests/      test_main.c
  spike/build.ps1   build + run
```

Nothing in `Compiler/` has been modified. The TempleOS tree builds as before.

## Which track to grow

`hcc` is a reimplementation: fast, verifiable, not byte-compatible with
TempleOS. Track A is the real compiler: compatible by construction, gated on
bootstrap. They can share the JIT arena and the runtime, and `hcc` is the
oracle you can test Track A against.