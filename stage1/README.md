# Stage 1 — HolyC compiling HolyC

`stage1/` is a HolyC compiler **written in HolyC**. The Stage 0 compiler
(`hcc`, C99) compiles it; from then on it compiles itself.

```
hcc run stage1/holyc.HC compile <input.HC> -o <output.hcb>
hcc run stage1/holyc.HC run     <input.HC> [-- args...]
hcc run stage1/holyc.HC exec    <input.hcb> [-- args...]
```

Everything here is under The Unlicense. No TempleOS code was copied; the
TempleOS `Compiler/*.HC` sources were read for language semantics only, and
nothing depends on them.

## The fixed point

```
Stage 0 (hcc, C99)      compiles stage1/holyc.HC  ->  build/stage2.hcb
Stage 2 (stage2.hcb)    compiles stage1/holyc.HC  ->  build/stage3.hcb
                        stage2.hcb == stage3.hcb, byte for byte
```

That equality is the claim of the milestone: the compiler's output, compiled by
itself, is identical to the output the bootstrap produced. Two independent runs
of the same source also produce identical bytes, because the format carries no
host addresses, no timestamps and no hash-order dependence.

Measured on this machine (MSVC 14.52, x64):

```
stage2 built by hcc          88 s    942,610 bytes
stage3 built by stage2     2,072 s   942,610 bytes   (identical)
```

Stage 3 is slow because it is a bytecode VM running *inside* the Stage 0
interpreter, which is itself an AST walker: three levels of interpretation over
a 4,770-line compiler. The result is what matters, not the wall clock.

## The `.hcb` format

Little-endian, no padding, no host pointers:

```
"HCB1"            magic
I64 entry         code index of Main (0 when absent)
I64 ncode         number of code words
I64 ndata         bytes of the data image
I64 code[ncode]   the program
U8  data[ndata]   strings and globals
```

A guest pointer is an offset into one flat guest address space (data image,
heap, stack), so the image runs unchanged on Windows and Linux and two builds of
the same source are byte-identical.

## What Stage 1 supports

The Stage 0 language surface, which is everything `hcc` itself accepts:

- **Preprocessor**: `#define` (object-like, and flag macros), `#undef`,
  `#ifdef`/`#ifndef`/`#else`/`#endif` with nesting, `#include "file"` resolved
  beside the includer, `#error`.
- **Types**: `U0 I0 U8 I8 U16 I16 U32 I32 U64 I64 F64 Bool char`, pointers,
  arrays (including multi-dimensional), `class`/`struct`/`union` with C
  alignment, `sizeof` of a type or an object, C-style casts.
- **Globals**: scalars, arrays and records with constant initialisers.
- **Functions**: up to 16 parameters, recursion, forward and mutual calls.
- **Statements**: `if`/`else`, `while`, `do`/`while`, `for`, `switch`/`case`/`dft`
  with fall-through and a default anywhere, `break`, `continue`, `return`, and
  the implicit string `Print` statement.
- **Operators**: the full C set `hcc` implements, with `+= -= *= /= %=`,
  pre/post `++`/`--`, `&&`/`||` short-circuiting, and the pointer forms.
- **Builtins**: `MAlloc CAlloc Free MemCpy MemSet StrLen StrCmp StrCpy StrNew
  StrPrint MStrPrint FileRead FileWrite DirFile Exit Abs Sqrt ToI64 ToF64
  ToUpper`.

Not supported, because Stage 0 does not support them either: `goto`, `try`,
`asm`, function-like macros, `#if` with expressions, prototypes, variadic
functions, and float *code generation* in the JIT (Stage 1 uses its own VM, so
`F64` works everywhere).

## How it is put together

| file | holds |
| --- | --- |
| `core.HC` | state, string pool, type and symbol tables, emit helpers, `.hcb` data image |
| `pp.HC` | preprocessor: macros, conditionals, includes |
| `lex.HC` | lexer: tokens, interned identifiers, literals |
| `cg.HC` | parser and code generator: one pass, no AST |
| `vm.HC` | bytecode VM, builtins, `.hcb` reader/writer |
| `holyc.HC` | the command line |

The whole thing is one translation unit by `#include`, because the Stage 0
dialect needs every class declared before use and rejects body-less prototypes.

Two design points are forced by the subset and are worth knowing:

- **No AST.** Declarations and statements are parsed and emitted in one pass,
  the way TempleOS's own compiler works. An AST would need struct-by-value
  returns and deeper host recursion than Stage 0 allows.
- **One value stack.** An `F64` travels as its IEEE bits in an 8-byte cell, so
  there is a single value stack and the VM needs no second stack for doubles.

Every guest call is worth exactly one stack slot, even for a `U0` function: a
call to a function defined later is compiled before its return type is known, so
uniform arity is what keeps the value stack balanced.

## Running the verification

```
pwsh -File stage1/test_bootstrap.ps1        # the whole chain, 24 checks
pwsh -File hcc/run_tests.ps1                # includes it; -SkipBootstrap skips
ctest --test-dir build                      # stage1_self_compile,
                                            # stage1_fixed_point,
                                            # stage2_differential
```

`test_bootstrap.ps1` checks four things: Stage 1 compiles itself, Stage 2
compiles it again with an identical result, Stage 2 reproduces `hcc`'s output
for all eleven sample programs, and Stage 3 is a working compiler in its own
right. The differential check compares against `hcc`, not against Stage 1, so
two copies of the same bug cannot pass.
