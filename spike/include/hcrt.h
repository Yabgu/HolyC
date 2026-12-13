/* hcrt.h -- host runtime for a standalone HolyC compiler.
 *
 * Phase 0. Implements the subset of the TempleOS kernel API that
 * Compiler/ sources actually calls, with HolyC-compatible names and argument
 * order. Measured surface: see docs/PLAN.md section 2.
 *
 * Two deliberate deviations from HolyC, both forced by C:
 *   1. HolyC default arguments (mem_task=NULL) are dropped. C callers must
 *      pass every argument. The transpiler will emit them.
 *   2. A few signatures are simplified (HashFind). Each is marked ADAPTED.
 */
#ifndef HCRT_H
#define HCRT_H

#include <stddef.h>
#include <stdint.h>

typedef int8_t   I8;
typedef uint8_t  U8;
typedef int16_t  I16;
typedef uint16_t U16;
typedef int32_t  I32;
typedef uint32_t U32;
typedef int64_t  I64;
typedef uint64_t U64;
typedef double   F64;
typedef int      Bool;

#define TRUE  1
#define FALSE 0

#ifndef NULL
#define NULL ((void *)0)
#endif

/* ------------------------------------------------------------------ */
/* HolyC layout types                                                  */
/* ------------------------------------------------------------------ */

/* Intrusive queue head/node: next at offset 0, last at offset 8.
 * Same layout HolyC assumes, so QueIns/QueRem work on raw U8*. */
typedef struct CQue {
  struct CQue *next, *last;
} CQue;

typedef struct CTask     CTask;      /* opaque; allocator ignores it */
typedef struct CHeapCtrl CHeapCtrl;

/* ------------------------------------------------------------------ */
/* memory                                                              */
/* ------------------------------------------------------------------ */

U8  *MAlloc(I64 size, CTask *mem_task);   /* uninitialised */
U8  *CAlloc(I64 size, CTask *mem_task);   /* zeroed */
U8  *StrNew(U8 *src);                     /* exact-length copy */
U8  *AStrNew(U8 *src);                    /* same, separate symbol */
U8  *MAllocIdent(U8 *src, CTask *mem_task); /* copy chunk, preserving MSize2 */
void Free(U8 *addr);
I64  MSize2(U8 *addr);                    /* size of an allocated chunk */

void MemCpy(U8 *dst, U8 *src, I64 cnt);
void MemSet(U8 *dst, I64 val, I64 cnt);
void MemSetI64(U8 *dst, I64 val, I64 cnt);

/* ------------------------------------------------------------------ */
/* queues and linked lists (intrusive, next/last at offset 0)          */
/* ------------------------------------------------------------------ */

void QueInit(U8 *head);
void QueIns(U8 *entry, U8 *pred);
void QueRem(U8 *entry);
void QueDel(CQue *head, Bool querem);

I64  LinkedLstSize(U8 **_lst);   /* sums MSize2 over nodes */
void LinkedLstDel(U8 **_lst);    /* Free()s every node */

/* ------------------------------------------------------------------ */
/* strings and formatting                                              */
/* ------------------------------------------------------------------ */

I64  StrLen(U8 *st);
I64  StrCmp(U8 *s1, U8 *s2);
I64  StrIMatch(U8 *s1, U8 *s2);
I64  StrOcc(U8 *st, U8 ch);
U8  *StrCpy(U8 *dst, U8 *src);

U8  *StrPrint(U8 *dst, U8 *fmt, ...);        /* writes into caller buffer */
U8  *CatPrint(U8 *dst, U8 *fmt, ...);        /* appends at end of dst */
U8  *MStrPrint(U8 *fmt, ...);                /* allocates */
U8  *StrPrintJoin(U8 *dst, U8 *fmt, I64 argc, U8 **argv);
void Print(U8 *fmt, ...);
void PrintWarn(U8 *fmt, ...);
void PrintErr(U8 *fmt, ...);

/* ------------------------------------------------------------------ */
/* files and paths                                                     */
/* ------------------------------------------------------------------ */

U8  *FileRead(U8 *filename, I64 *_size, I64 *_attr);
I64  FileWrite(U8 *filename, U8 *fbuf, I64 size);
U8  *ExtDft(U8 *name, U8 *dft);   /* append ".dft" if no extension */
U8  *ExtChg(U8 *name, U8 *ext);   /* replace extension */
U8  *FileNameAbs(U8 *name);       /* absolute path */
Bool DirFile(U8 *name);           /* TRUE if the file exists */

/* ------------------------------------------------------------------ */
/* hashing                                                             */
/* ------------------------------------------------------------------ */

typedef struct CHashGeneric {
  struct CHashGeneric *next, *last;
  U8   type;
  U8   _pad[7];
  U8  *str;
  I64  use_cnt;
} CHashGeneric;

typedef struct CHashTable {
  CHashGeneric *next, *last;
  I64 mask;
  CHashGeneric **table;
} CHashTable;

CHashTable   *HashTableNew(I64 size, CTask *mem_task);
void          HashTableDel(CHashTable *table);
CHashGeneric *HashFind(CHashTable *table, U8 *str);        /* ADAPTED */
CHashGeneric *HashTableAdd(CHashTable *table, U8 *str, I64 type); /* test helper */
void          HashDel(CHashGeneric *tmph);
I64           HashTypeNum(CHashGeneric *tmph);

/* ------------------------------------------------------------------ */
/* bit and math helpers used by the compiler                           */
/* ------------------------------------------------------------------ */

I64 Bsf(I64 val);   /* index of lowest set bit  */
I64 Bsr(I64 val);   /* index of highest set bit */
I64 Bts(I64 *val, I64 bit);
I64 Btr(I64 *val, I64 bit);
void SwapI64(I64 *a, I64 *b);

I64 MinI64(I64 a, I64 b);
I64 MaxI64(I64 a, I64 b);
I64 ClampI64(I64 v, I64 lo, I64 hi);
I64 CeilU64(U64 v);

#endif /* HCRT_H */
