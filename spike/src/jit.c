/* jit.c -- executable arena for JIT'd HolyC code.
 *
 * Phase 0 goal: prove the model the compiler actually relies on, namely
 *   (1) code lives at a known absolute address,
 *   (2) absolute addresses can be embedded into the instruction stream, and
 *   (3) a reserved fixed base is obtainable from the OS.
 * (3) is what decides between the two LLVM absolute-addressing strategies in
 * docs/PLAN.md section 5.
 */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "jit.h"

#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

Bool JitArenaOpen(CJitArena *a, I64 size, void *preferred) {
  if (!a || size <= 0) return FALSE;
  memset(a, 0, sizeof(*a));
#ifdef _WIN32
  {
    void *p = VirtualAlloc(preferred, (SIZE_T)size,
                           MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!p && preferred)
      p = VirtualAlloc(NULL, (SIZE_T)size,
                       MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!p) return FALSE;
    a->base  = (U8 *)p;
    a->size  = size;
    a->used  = 0;
    a->owned = TRUE;
    return TRUE;
  }
#else
  {
    void *p = mmap(preferred, (size_t)size, PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return FALSE;
    a->base  = (U8 *)p;
    a->size  = size;
    a->used  = 0;
    a->owned = TRUE;
    return TRUE;
  }
#endif
}

U8 *JitArenaAlloc(CJitArena *a, I64 size, I64 align) {
  I64 off, start;
  if (!a || !a->base || size <= 0) return NULL;
  if (align < 1) align = 1;
  off   = (a->used + (align - 1)) & ~(align - 1);
  start = off;
  if (start + size > a->size) return NULL;
  a->used = start + size;
  memset(a->base + start, 0, (size_t)size);
  return a->base + start;
}

void JitArenaSeal(CJitArena *a) {
  if (!a || !a->base) return;
#ifdef _WIN32
  FlushInstructionCache(GetCurrentProcess(), a->base, (SIZE_T)a->used);
#else
  __builtin___clear_cache((char *)a->base, (char *)a->base + a->used);
#endif
}

void JitArenaClose(CJitArena *a) {
  if (!a || !a->base) return;
#ifdef _WIN32
  VirtualFree(a->base, 0, MEM_RELEASE);
#else
  munmap(a->base, (size_t)a->size);
#endif
  memset(a, 0, sizeof(*a));
}

I64 JitCall0(void *fn) {
  return ((I64 (*)(void))fn)();
}

I64 JitCall2(void *fn, I64 a, I64 b) {
  return ((I64 (*)(I64, I64))fn)(a, b);
}

/* mov rax, imm64 ; ret */
U8 *JitEmitRetImm(CJitArena *a, I64 imm) {
  U8 *p = JitArenaAlloc(a, 16, 16);
  I64 k = 0;
  if (!p) return NULL;
  p[k++] = 0x48;
  p[k++] = 0xB8;
  memcpy(p + k, &imm, 8);
  k += 8;
  p[k++] = 0xC3;
  return p;
}

/* lea rax,[arg1+arg2] ; ret
 * Microsoft x64 passes the first two integers in rcx,rdx;
 * SysV passes them in rdi,rsi. */
U8 *JitEmitAdd2(CJitArena *a) {
  U8 *p = JitArenaAlloc(a, 16, 16);
  I64 k = 0;
  if (!p) return NULL;
  p[k++] = 0x48;
  p[k++] = 0x8D;
  p[k++] = 0x04;
#ifdef _WIN32
  p[k++] = 0x11;   /* [rcx+rdx] */
#else
  p[k++] = 0x37;   /* [rdi+rsi] */
#endif
  p[k++] = 0xC3;
  return p;
}

/* mov rax,[abs64] ; ret */
U8 *JitEmitLoadAbs(CJitArena *a, I64 abs_addr) {
  U8 *p = JitArenaAlloc(a, 16, 16);
  I64 k = 0;
  if (!p) return NULL;
  p[k++] = 0x48;
  p[k++] = 0xA1;
  memcpy(p + k, &abs_addr, 8);
  k += 8;
  p[k++] = 0xC3;
  return p;
}
