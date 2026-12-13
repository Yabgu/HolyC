# HolyC, standalone

`hcc` compiles HolyC to x86-64 machine code and runs it, on a plain host, with
**no TempleOS kernel, no Adam, no DolDoc**. It also contains an interpreter, used
as the reference implementation and as the fallback for functions the code
generator does not cover.

It is a **native reimplementation of the language surface**, not the TempleOS
compiler ported. See "Relationship to the real compiler" at the end.

```
hcc run <file.HC>                 compile every eligible function, run Main
hcc interp <file.HC>              run the same program through the interpreter
hcc lex <file.HC>                 dump the token stream
hcc jit <file.HC> <fn> <a> <b>    compile, then call I64 fn(I64,I64) directly
hcc jitinfo <file.HC>             which functions compiled, and their sizes
hcc dump <file.HC> <fn>           hex dump of a compiled function
```

`run` and `interp` must agree. The test suite runs every example both ways and
compares the output; that differential check is what keeps the code generator
honest.

## Verified numbers

On this machine (MSVC 14.52, x64):

```
$ hcc jitinfo tests/fib.HC
jit: Main(123B) Fib(235B)  total 358B in 1048576B arena
interp: (none)

Fib(30)=832040   compiled: 24 ms    interpreted: 2924 ms    ~122x
```

`examples/gcd.HC` compiles to 733 bytes across three functions. The suite is
35 checks, all passing, including compiled-vs-interpreted equality on fib,
params, mix, gcd, collatz and primes.

## What gets compiled

Whole functions, not expressions:

- parameters (up to 4), locals, comma declarations, initialisers
- `=` and `+= -= *= /= %=`, pre/post `++` `--`
- `if`/`else`, `while`, `do`/`while`, `for`, blocks, `return`, `break`, `continue`
- calls to other compiled functions, including recursion
- print statements, lowered at compile time (see below)
- integer arithmetic, bit operations, shifts, comparisons, short-circuit `&&`/`||`

Syntax is unchanged HolyC: `U0`, `I64`, `F64`, `Bool`, `TRUE`/`FALSE`/`NULL`,
`0x`/`0b` literals, `'c'`, implicit print, `$...$` strings, `//` and `/* */`.

## What falls back, and says so

- Any `F64` in a function's parameters or locals. Floats are not in the integer
  backend, so the function is interpreted. `jitinfo` names it.
- Anything that calls a non-compiled function. JIT-ability is **transitive**
  because generated code uses the host ABI and cannot call the interpreter.
- More than 4 parameters, arrays, member access, `switch`, `asm`, and the rest
  of the unsupported list below.

There is no silent fallback: `jitinfo` reports exactly which functions compiled
and which did not, and `hcc jit` refuses rather than guessing.

## How the code is generated

Per function:

```
push rbp
mov rbp,rsp
sub rsp,frame          ; frame = 16-aligned, >= 32 bytes shadow space
mov [rbp-8*n],argreg   ; params 0..3 from rcx/rdx/r8/r9 (or rdi/rsi/rdx/rcx)
...body...
mov rsp,rbp ; pop rbp ; ret
```

- A local at slot *n* lives at `[rbp - 8*(n+1)]`; slots are numbered in
  declaration order.
- Expressions evaluate into `rax`. A binary operator spills its left operand to
  a scratch slot, evaluates the right, and loads the left into `rcx` — so the
  machine stack is never disturbed and every `call` stays 16-byte aligned.
- Control flow uses labels with `rel32` back-patching.
- Calls emit `mov rax, imm64; call rax`; the imm64 is patched once every entry
  address is known, so recursive and mutually-recursive calls work.

Opcodes actually emitted (all verified by execution, not by inspection):

```
mov rax,imm64        48 B8 <8 bytes>
mov [rbp+d32],rcx    48 89 8D <d32>
mov rax,[rbp+d32]    48 8B 85 <d32>
add/sub/imul         48 01 C8 / 48 29 C1 / 48 0F AF C1
xchg + cqo + idiv    48 91 / 48 99 / 48 F7 F9
cmp + setcc + movzx  48 39 C1 / 0F 9x C0 / 48 0F B6 C0
test + jz/jnz        48 85 C0 / 0F 84 / 0F 85
```

## Printing without varargs

A print statement is split at compile time. Each literal run becomes a pointer
to constant data and each conversion becomes one host call:

```c
"Fib(%d)=%d\n", i, Fib(i);
```

becomes

```
hc_put_lit("Fib(")
hc_put_i64("%lld", i)          ; value in rdx (win) / rsi (sysv)
hc_put_lit(")=")
hc_put_i64("%lld", Fib(i))
hc_put_lit("\n")
```

No variadic calls appear in generated code, which keeps the emitter simple and
the ABI rules narrow.

## What is *not* supported yet

This list is the work remaining, not a footnote:

- Classes, structs, unions, member access (`.` and `->` are lexed, not parsed)
- Pointers beyond `*` in a declarator: no `*p`, `&x`, indexing, or arrays
- `switch`/`case`/`dft`, `goto`, `try`/`catch`, `#exe`, `asm {}`
- Preprocessor: `#...` lines are skipped, **not** expanded. No `#define`,
  `#include`, `#ifjit`/`#ifdef`
- Floats in the code generator (they run, interpreted)
- Default arguments, overloading, `public`, `import`, `lastclass`
- Stock `Demo/*.HC` files: most need arrays, classes or `switch`, so none runs
  unmodified yet. The examples in `hcc/examples/` are integer programs in HolyC
  syntax, chosen to be fully compiled.

Anything unsupported produces an error with a line number. Nothing is silently
accepted and run wrong.

## Shape of the implementation

`libholyc/` is a static library of three modules over one state struct:

| file | holds |
| --- | --- |
| `hc_front.h/.c` | tokens, lexer, parser, AST, bump arena, diagnostics |
| `hc_interp.h/.c` | values, scopes, builtins, the reference interpreter |
| `hc_jit.h/.c` | the x86-64 emitter, ABI mapping, arena, execution |

All compiler state lives in one `HcProgram` (AST, strings, diagnostics) plus
one `HcInterp` (globals) and one `HcJit` (arena and emitted code). There is no
mutable file-scope state in the library, so two sessions can share a process
and a shell can reset by dropping the arena the AST lives in. Errors are
reported through `HcError()`, which longjmps to an armed `HC_TRY` trap or
exits(1) when there is none -- that is what lets a REPL survive a typo and the
CLI stay a one-shot program.

The emitter writes raw bytes with no assembler and no external toolchain. The
library is C99 and depends only on libc (plus the host's `VirtualAlloc`/
`mmap`), which is what makes it plausible to embed in a small environment; it
has not been built for TempleOS itself, and the arena does not come from
TempleOS heaps.

`hcc/hcc_main.c` is the CLI over it and `holyshell/main.c` is the REPL and
script runner. Both are drivers: neither contains language logic.

## Relationship to the real compiler

**Track A — port the real compiler** (`Compiler/*.HC`, 18,149 lines). No AST,
x86-shaped IR, 66 host symbols from the kernel. Blocked on bootstrap. See
`docs/PLAN.md`.

**Track B — reimplement the language** (`hcc`, this file). Running today, with
differential tests against its own interpreter.

`hcc` does not produce `.BIN.Z` and does not run `Adam/`. It is the language
itself: compiled, executable, inspectable.