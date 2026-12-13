# HolyC as a standalone compiler

Status: Phase 0. Everything below marked "measured" was read out of this tree, not assumed.
Anything unverified is listed in §6.

There are two routes to "HolyC standalone", and this file documents route A.
Route B is a native reimplementation of the language surface, already running:
see [HOLYC.md](HOLYC.md) and `HolyC/hcc/`. Route A is the one that yields a
compiler compatible with TempleOS by construction; route B is the one that
yields a language you can see and run today. They share the JIT arena.

## 1. What exists today

The compiler is 31 `.HC` files plus 2 `.HH` headers, **18,149 lines**, and it is
self-hosting: it builds inside TempleOS from `Compiler/Compiler.PRJ`.

Build order in that `.PRJ` is the architecture:

```
Lex -> CHash/UAsm -> AsmInit/AsmLib/AsmResolve/Asm
    -> OptLib -> PrsExp/PrsVar/CMisc/CMain/PrsStmt
    -> OptPass012/3/4/5/6
    -> BackLib/BackFA/BackFB/BackA/BackB/BackC -> OptPass789A
```

Three facts shape every decision below.

**(a) There is no AST.** The parser emits intermediate codes as it parses.
`PrsExp.HC:15 PrsAddOp` calls `ICAdd(cc, IC_ADD, ...)` inline. So the only
durable representation between front end and back end is the `IC_*` list.

**(b) The IC list is x86-shaped, not portable.** `CompilerA.HH:20-237` defines it,
and it contains `IC_ENTER`, `IC_ADD_RSP`, `IC_PUSH_REGS`, `IC_SET_RBP`,
`IC_GET_RAX`, `IC_IN_U8`/`IC_OUT_U8`, `IC_RDTSC`, `IC_CLFLUSH`, `IC_CARRY`
and `IC_ASM`. That is a stack machine that has already committed to the target.

**(c) The back end is an instruction encoder, not an IR consumer.**
`BackLib.HC:17 ICU8`, `:22 ICRex`, `:136 ICModr1`, `:282 ICSlashOp` emit raw
x86-64 bytes per instruction, drawing on the assembler tables in
`Asm.HC`/`UAsm.HC`/`OpCodes.DD`.

### JIT vs AOT today

| | JIT (`#ifjit`) | AOT (`#if AOT` / `CCF_AOT_COMPILE`) |
|---|---|---|
| destination | `MAlloc(..., Fs->code_heap)` | `CAOT` buffer -> `CBinFile` + patch table |
| addressing | absolute; `CmpFixUpJITAsm` resolves against `g_lb->addr + tmpaot->buf` (`CMain.HC:174-233`) | relocatable, fixed up at load |
| output | memory, called immediately | `.BIN.Z` via `FileWrite` (`CMain.HC:534-556`) |
| alignment | max 8 (`Asm.HC:964`) | module `max_align_bits` |

JIT entry points (`CMain.HC`): `ExePutS:571`, `ExePrint:605`, `ExeFile:614`,
`RunFile:625`, `StreamExePrint:673`. Statement-level execution goes through
`ExeCmdLine`, and `#exe {}` blocks run during compilation via `CCF_EXE_BLK`.

So "the JIT" is not a separate subsystem. It is AOT that writes into a heap
arena instead of a file, plus a call through a function pointer.

## 2. The seam, measured

Census over `Compiler/*.HC|HH`, subtracting everything the compiler defines
itself, keeping only symbols with bodies in `Kernel/` or `Adam/`:

**66 core host symbols**, plus 9 DolDoc entry points used only for `#help_*`
emission. Counts are call sites in `Compiler/`.

- string/format (12): `StrCmp:19 PrintWarn:16 PrintErr:8 MStrPrint:5 StrPrintJoin:4
  StrPrint:2 StrIMatch:2 LstMatch:2 StrOcc:1 StrCpy:1 Print:1 GetStr:1`
- memory (9): `CAlloc:72 MemCpy:48 MAlloc:43 StrNew:24 MSize2:23 MemSet:10
  MAllocIdent:2 MemSetI64:1 AStrNew:1`
- queue/list (9): `QueIns:16 QueRem:10 QueInit:9 LinkedLstDel:8 QueDel:3
  LinkedLstSize:3 QueVectU8Put:1 QueVectU8Get:1 QueVectU8Del:1`
- bit ops (7): `Bsf:25 Bsr:22 SwapI64:15 Bts:15 Btr:10 LBts:5 LBtr:5`
- hash (7): `HashFind:14 HashTableNew:5 HashTableDel:3 HashSingleTableFind:2
  HashDel:2 HashTypeNum:1 HashAddAfter:1`
- math (7): `MinI64:9 ToI64:4 ToF64:4 MaxI64:2 ToUpper:1 ClampI64:1 CeilU64:1`
- file/path (6): `ExtDft:7 FileRead:4 FileNameAbs:2 FileWrite:1 ExtChg:1 DirFile:1`
- link/job (4): `Call:9 SysSymImportsResolve:4 ExeCmdLine:3 PutSrcLink:2`
- preprocessor (3): `DefineLstLoad:14 DefineMatch:4 DefineSub:2`
- sort (2): `QSortI64:2 QSort:1`
- DolDoc (9, docs only): `DocNew DocDel DocPrint DocWrite DocLoad DocSize
  DocBinsValidate Doc2PlainText DocPutLine`

Four of these are kernel-internal in a way that needs real thought rather than a
shim: `Call:9` (invokes a JIT'd function pointer), `ExeCmdLine:3` (re-enters the
compiler on generated text), `SysSymImportsResolve:4` (resolves an `import` to a
symbol by name), and `PutSrcLink:2` (records address->source-line for the
debugger). Everything else is a leaf utility.

### Task state

`Fs` is the current-task pointer (`KernelA.HH:3271 class CTask`). Fields the
compiler touches, with use counts:

```
last_cc 15   code_heap 13   hash_table 5   answer 4      except_ch 4
answer_time 3  catch_except 3  next_cc 3   answer_type 2  new_answer 2
task_flags 2   last_fun 1
```

`code_heap` is the compile-time arena: `CTask` declares
`CHeapCtrl *code_heap,*data_heap` (`KernelA.HH:3279`), and 13 sites allocate
from it — including the JIT code buffer itself (`CMain.HC:124`).

Globals: `blkdev.tmp_filename` (4), and nothing else outside the compiler.

### Header surface

The compiler's *own* core types live in the kernel header, not in `Compiler/`:
`CCmpCtrl`, `CIntermediateCode`, `CHashClass`, `CHashFun`, `CCodeMisc`,
`CAOT`, `CLexHashTableContext` are all declared in `Kernel/KernelA.HH`
(3,907 lines). Types come free by including the headers; implementations do not.
Splitting those declarations out is a task item, not a risk.

## 3. Target architecture

```
hclang   Lex + Prs* + OptPass*        -> IC list            (portable-ish mid end)
hcrt     MAlloc/Que/Hash/Str/File/...  -> host runtime       (replaces the 48)
codegen  x86 legacy (BackA/B/C/FA/FB) | LLVM (new)          (selectable)
jit      arena + executable mapping    -> call               (replaces code_heap)
```

Proposed layout:

```
HolyC/
  docs/PLAN.md          this file
  hcrt/                 host runtime, C99, no kernel
  jit/                  executable arena, portable
  cli/                  hcc front-end driver
  backend_x86/          existing BackA/B/C, transpiled HolyC
  backend_llvm/         IC -> LLVM IR lowering
  tests/
```

The compiler sources stay where they are until the bootstrap question (§6) is
settled. No files are moved in Phase 0.

## 4. Phases and exit criteria

**P0 — substrate (done).** `hcrt` implements the measured subset with
HolyC-compatible signatures; `jit` proves the arena model. Exit: builds and
tests pass on the host, absolute-addressed code runs.

Result (MSVC 14.52, x64, Windows): 50/50 checks pass at `/W4` with no
warnings. Four things were demonstrated, not assumed:

- `mov rax,imm64; ret` emitted into the arena executes and returns the value.
- a two-argument function executes under the host integer ABI.
- `mov rax,[abs64]; ret` returns the live value of a host global, i.e. the
  absolute addressing that `CmpFixUpJITAsm` relies on works unmodified.
- `VirtualAlloc` **honoured** a fixed base of `0x200000000` (twice, same run
  and a repeat), which is what makes the LLVM static-relocation strategy in
  section 5.1 viable rather than theoretical.

Not covered by P0, deliberately: `Call`, `ExeCmdLine`, `SysSymImportsResolve`,
`PutSrcLink`, DolDoc, exceptions. Those are not leaves (see section 2).

**P1 — type split.** Move compiler types out of `KernelA.HH` into
`Compiler/CompilerB.HH`. Exit: `Compiler.PRJ` still builds inside TempleOS.

**P2 — bootstrap.** Get `hclang` self-sustaining on the host (§6, the real gate).

**P3 — legacy back end end to end.** Compile hello-world, JIT it, run it. Exit:
`ExePrint`-equivalent works without a kernel.

**P4 — LLVM back end behind a flag.** Exit: hello-world on both backends,
byte-identical observable behaviour on a test corpus; `BackA/B/C` retained.

**P5 — decide on deletion.** Only when LLVM passes the whole `Adam/` tree.

## 5. LLVM

### Why IC cannot be handed to LLVM

`IC_GET_RAX`, `IC_SET_RBP`, `IC_PUSH_REGS`, `IC_ENTER`, `IC_ADD_RSP`,
`IC_IN_U8`, `IC_CLFLUSH`, `IC_CARRY` are register- and flag-level. LLVM IR has
no carry flag and no programmer-visible stack pointer. You cannot translate
these without either inline asm or restructuring the operation.

That splits the opcode set roughly three ways:

- **Direct** (majority): `IC_IMM_I64`, `IC_IMM_F64`, `IC_MOV`, `IC_LEA`,
  `IC_DEREF*`, `IC_ADD/SUB/MUL/DIV/MOD`, `IC_AND/OR/XOR/NOT`, `IC_*_EQU`,
  `IC_SHL/SHR`, `IC_CMP`, `IC_BR_*`, `IC_JMP`, `IC_LABEL`, `IC_SUB_CALL`,
  `IC_CALL*`, `IC_RET`, `IC_RETURN_VAL`, `IC_SWITCH`, `IC_SIZEOF`,
  `IC_TO_I64/TO_F64/TO_BOOL`. These lower mechanically; the per-op
  `ic_class`/`raw_type`/`ptr_stars_cnt` gives LLVM the integer width
  (`i8/i16/i32/i64`) or `double`, which is the whole type-recovery problem
  solved for free because the compiler already computed it.
- **Intrinsic**: `IC_SQRT/SIN/COS/TAN/ATAN`, `IC_SWAP_*`, `IC_BSF/BSR`,
  `IC_RDTSC`, `IC_CLFLUSH` -> LLVM intrinsics or `llvm.x86.*`.
- **Keep the legacy back end**: `IC_ASM`, `IC_GET_RAX`/`SET_RAX`,
  `IC_GET_RSP`/`SET_RSP`, `IC_IN_*`/`IC_OUT_*`, `IC_CARRY`/`IC_BR_CARRY`.
  Function-level fallback: if a function's IC list contains any of these,
  compile that function with `BackA/B/C`. This is why keeping the old back end
  is not nostalgia, it is the compatibility story.

### Four blockers, in severity order

1. **Absolute addressing.** JIT mode bakes real addresses into code. LLVM wants
   a relocatable or explicitly-addressed module. Two options: reserve a fixed
   arena address and emit with `relocation-model=static`, or rewrite every
   symbol reference as `module_base_global + offset`. Option 2 is better and is
   also the right fix for the existing JIT.
2. **ABI.** HolyC is not SysV (`IC_SUB_CALL`, `KW_ARGPOP`/`KW_NOARGPOP`,
   `interrupt`, `haserr`). Do **not** try to reproduce it in IR. Define a
   private convention, generate all call sites, and expose host functions to
   the JIT as absolute symbols in the ORC `JITDylib`. Binary compatibility with
   existing `.BIN.Z` is out of scope and should stay out.
3. **`asm {}`.** HolyC asm is a statement *and* an expression, can define
   labels and jump targets, and exposes `RAX` to surrounding expressions.
   LLVM inline asm covers a strict subset. Covered by the function-level
   fallback above.
4. **Debug info.** `KDbg` maps addresses to HolyC source lines through the
   compiler's own tables and `PutSrcLink` (`Kernel/FunSeg.HC`). LLVM DI is a
   different model. Replacing the back end means replacing the debug story.

### Runtime for the JIT

ORC `LLJIT`, one module per function or per `#exe` block, memory manager backed
by the same arena as `jit/`. Statement-at-a-time compilation (which is how
`ExeCmdLine` and `#exe` already work) is a natural fit; the only care needed is
that compiling a function can trigger compilation (`StreamExePrint` feeds
output back into the lexer).

## 6. Unverified, and what would settle it

- **Fixed-address reservation** — SETTLED by P0: honoured on Windows x64 at
  `0x200000000`. The `relocation-model=static` option is therefore the first
  one to try; the base-global rewrite stays as the portable fallback.
- **Bootstrap.** No HolyC compiler runs on the host today. P2 needs either
  (a) a HolyC->C transpile of the 18k lines, (b) extracting `Compiler.BIN`
  behaviour under a TempleOS VM to cross-check, or (c) a self-host inside
  TempleOS producing a host-portable artifact. This is the largest unknown and
  it is *not* an LLVM problem.
- **`#exe` re-entrancy under ORC** — believed fine, not tested.
- **Whether the OS honours a fixed base** — SETTLED by P0 (see section 4).
- **Whether the JIT IC stream is per-function or per-statement.** Observed as
  per-function `CAOT` records joined by `CmpJoin` (`CMain.HC:35`) but not
  proven for nested `#exe`.

## 7. Explicit non-goals

- No binary compatibility with TempleOS `.BIN.Z` or the TempleOS kernel.
- No attempt to run the existing `Adam/` GUI on a host.
- `BackA/B/C/FA/FB` are not deleted in any phase covered here.
