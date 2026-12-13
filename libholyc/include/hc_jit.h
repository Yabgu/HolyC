/* hc_jit.h -- x86-64 code generation and execution for HolyC functions.
 *
 * Every JIT-able HolyC function becomes machine code in a CJitArena (from
 * spike/, shared with the Phase 0 work) and is then called directly.
 *
 * Calling convention: generated code uses the HOST ABI internally (Microsoft
 * x64 or SysV), not HolyC's stack convention. That is what makes a call to
 * another compiled function a single `call rax`, and it is why the interpreter
 * can never be called from JIT'd code: JIT-ability is transitive.
 *
 * The emitter never invents globals. All state is in HcJit, and a compile pass
 * is a pure function of the HcProgram's AST, so a REPL can recompile after new
 * definitions arrive by calling HcJitCompile again.
 */
#ifndef HC_JIT_H
#define HC_JIT_H

#include "hc_front.h"
#include "jit.h"

/* Per-function compilation state. */
typedef enum {
  HC_FUN_INTERP = 0,   /* not compiled: the interpreter runs it */
  HC_FUN_JIT = 1       /* emitted into the arena */
} HcJitState;

typedef struct HcJit HcJit;   /* opaque */

/* Lifetime. arena_size <= 0 means 1 MiB. HcJitNew reports failures through
 * HcError() on the program. */
HcJit *HcJitNew(HcProgram *p, I64 arena_size);
void   HcJitFree(HcJit *jit);

/* Discard emitted code and the arena, keeping the program. */
void HcJitReset(HcJit *jit);

/* Classify and emit every function currently in the program, then seal the
 * arena for execution. Idempotent: it first resets. */
void HcJitCompile(HcJit *jit);

/* Lookups valid after HcJitCompile. */
int   HcJitIsCompiled(HcJit *jit, const char *name);
void *HcJitEntryOf(HcJit *jit, const char *name);
I64   HcJitSizeOf(HcJit *jit, const char *name);
int   HcJitStateOf(HcJit *jit, const char *name);   /* HcJitState */

int   HcJitCount(HcJit *jit);
const char *HcJitNameAt(HcJit *jit, int i);
I64   HcJitSizeAt(HcJit *jit, int i);

/* Execute a compiled entry point through the host integer ABI. Up to four
 * arguments (Win64 rcx,rdx,r8,r9 / SysV rdi,rsi,rdx,rcx). */
I64 HcJitCall0(HcJit *jit, const char *name);
I64 HcJitCall2(HcJit *jit, const char *name, I64 a, I64 b);
I64 HcJitCallN(HcJit *jit, const char *name, const I64 *args, int nargs);

/* hcc's `jitinfo`: two lines, "jit:" and "interp:". */
void HcJitReport(HcJit *jit);

/* hcc's `dump <func>`: header plus hex bytes. Returns 0 on success, 1 when the
 * function is not JIT-able. */
int HcJitDump(HcJit *jit, const char *name);

/* Host helpers the emitted code calls. Exported because their absolute
 * addresses are baked into the instruction stream. */
void hc_put_lit(const char *s);
void hc_put_i64(const char *fmt, long long v);
void hc_put_str(const char *fmt, const char *s);
void hc_put_char(const char *fmt, long long v);

#endif /* HC_JIT_H */
