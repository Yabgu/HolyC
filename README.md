# HolyC standalone compiler — extraction work

Two tracks live here. Both aim at the same thing: HolyC as its own language,
on a plain host, with no TempleOS underneath.

**Track B — `hcc` (works today).** A native HolyC compiler: lexer, parser,
function-level x86-64 JIT, and an interpreter as the reference/fallback, built
as a reusable C99 library (`libholyc`) behind a CLI and a shell.
No kernel, no Adam, no DolDoc.
See [docs/HOLYC.md](docs/HOLYC.md).

```
pwsh -File HolyC\hcc\build.ps1      # build hcc + holyshell
pwsh -File HolyC\hcc\run_tests.ps1  # 53 acceptance checks
```

```
$ HolyC\hcc\build\hcc.exe run HolyC\hcc\tests\fib.HC
Fib(0)=0
...
Fib(9)=34

$ HolyC\hcc\build\hcc.exe jitinfo HolyC\hcc\tests\fib.HC
jit: Main(298B) Fib(235B)  total 533B in 1048576B arena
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
  docs/HOLYC.md      the standalone language, code generation, limits (Track B)
  docs/PLAN.md       extraction plan, measured seam, LLVM analysis (Track A)
  libholyc/include/  hc_front.h, hc_interp.h, hc_jit.h -- the reusable library
  libholyc/src/      hc_front.c, hc_interp.c, hc_jit.c
  hcc/hcc_main.c     the CLI: run, interp, lex, jit, jitinfo, dump
  hcc/examples/      integer programs, fully compiled: gcd, collatz, primes
  hcc/tests/         hello, fib, core (floats), params, mix
  hcc/build.ps1      build hcc + holyshell (MSVC /W4)
  hcc/run_tests.ps1  53 checks incl. compiled == interpreted and the REPL
  holyshell/main.c   the REPL and script runner
  holyshell/tests/   a scripted session and its expected output
  spike/include/     hcrt.h, jit.h
  spike/src/         hcrt.c, jit.c
  spike/tests/       test_main.c
  spike/build.ps1    build + run
```

`libholyc` is a static library holding the front end, the interpreter and the
JIT, with `hcrt` and the executable arena linked in from `spike/`. Both `hcc`
and `holyshell` are thin drivers over it. Build either way:

```
cmake -S . -B build && cmake --build build && ctest --test-dir build
```

Nothing in `Compiler/` has been modified. The TempleOS tree builds as before.

## Self-hosting: `stage1/`

`stage1/` is a HolyC compiler written in HolyC, compiled first by `hcc` and
then by itself:

```
hcc run stage1/holyc.HC compile <input.HC> -o <output.hcb>
hcc run stage1/holyc.HC run     <input.HC> [-- args...]
hcc run stage1/holyc.HC exec    <input.hcb> [-- args...]
```

Stage 2 (the image Stage 0 builds from it) compiles the same source to Stage 3,
and the two images are **byte-for-byte identical** -- the fixed point that says
HolyC compiles HolyC. Stage 2 also reproduces `hcc`'s output for every sample
program. See [stage1/README.md](stage1/README.md).

```
pwsh -File stage1/test_bootstrap.ps1   # 24 checks, ~40 minutes
pwsh -File hcc/run_tests.ps1           # the whole suite, incl. the bootstrap
```

## Which track to grow

`hcc` is a reimplementation: fast, verifiable, not byte-compatible with
TempleOS. Track A is the real compiler: compatible by construction, gated on
bootstrap. They can share the JIT arena and the runtime, and `hcc` is the
oracle you can test Track A against.