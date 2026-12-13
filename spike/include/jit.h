/* jit.h -- executable arena for JIT'd HolyC code.
 *
 * Replaces Fs->code_heap as the destination for compiled code. The compiler's
 * JIT mode bakes absolute addresses into the instruction stream
 * (CMain.HC:174 CmpFixUpJITAsm), so the arena must be executable-on-write and
 * its base address must be observable to the code generator.
 */
#ifndef JIT_H
#define JIT_H

#include "hcrt.h"

typedef struct CJitArena {
  U8  *base;
  I64  size;
  I64  used;
  Bool owned;
} CJitArena;

/* Reserve and commit an executable arena.
 * preferred == NULL lets the OS choose; otherwise it is a hint (0 if honoured).
 * Returns TRUE on success. */
Bool JitArenaOpen(CJitArena *a, I64 size, void *preferred);

/* Allocate `size` bytes at `align`, returning an absolute pointer. */
U8 *JitArenaAlloc(CJitArena *a, I64 size, I64 align);

/* Make written bytes visible to the instruction fetch. Call before executing. */
void JitArenaSeal(CJitArena *a);

void JitArenaClose(CJitArena *a);

/* Call a JIT'd entry point using the host integer ABI. */
I64 JitCall0(void *fn);
I64 JitCall2(void *fn, I64 a, I64 b);

/* Minimal x86-64 emission used by the Phase 0 tests. Each writes a complete
 * function and returns its entry address. */
U8 *JitEmitRetImm(CJitArena *a, I64 imm);            /* mov rax,imm64; ret       */
U8 *JitEmitAdd2(CJitArena *a);                       /* adds the two int args    */
U8 *JitEmitLoadAbs(CJitArena *a, I64 abs_addr);      /* mov rax,[abs64]; ret     */

#endif /* JIT_H */
