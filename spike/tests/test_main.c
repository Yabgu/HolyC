/* test_main.c -- Phase 0 acceptance tests for hcrt + jit.
 *
 * These prove two things the extraction plan depends on:
 *   1. the measured host API subset can be implemented on a plain host, and
 *   2. the JIT's absolute-address code model works on that host.
 */
#include "hcrt.h"
#include "jit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass = 0, g_fail = 0;

#define CHECK(c, m) \
  do { if (c) g_pass++; else { g_fail++; printf("FAIL  %s  (%s:%d)\n", m, __FILE__, __LINE__); } } while (0)

#define CHECK_EQ(g, w, m) \
  do { long long _g = (long long)(g), _w = (long long)(w); \
       if (_g == _w) g_pass++; \
       else { g_fail++; printf("FAIL  %s  got %lld want %lld  (%s:%d)\n", \
                               m, _g, _w, __FILE__, __LINE__); } } while (0)

typedef struct CNode { struct CNode *next, *last; I64 v; } CNode;

static volatile I64 g_abs_value = 0x1122334455667788LL;

static void test_memory(void) {
  U8 *p, *q, *s;
  p = MAlloc(100, NULL);
  CHECK(p != NULL, "MAlloc returns memory");
  CHECK_EQ(MSize2(p), 100, "MSize2 reports the requested size");
  MemSet(p, 0xAB, 100);
  CHECK_EQ(p[0], 0xAB, "MemSet writes");
  CHECK_EQ(p[99], 0xAB, "MemSet covers the whole chunk");

  q = CAlloc(64, NULL);
  CHECK(q != NULL, "CAlloc returns memory");
  CHECK_EQ(q[0], 0, "CAlloc zeroes");
  CHECK_EQ(MSize2(q), 64, "CAlloc MSize2");

  s = StrNew((U8 *)"hello");
  CHECK_EQ(StrLen(s), 5, "StrNew length");
  CHECK_EQ(StrCmp(s, (U8 *)"hello"), 0, "StrNew content");

  Free(p);
  Free(q);
  Free(s);
}

static void test_queue(void) {
  CNode head, n1, n2, n3;
  U8 **lst = NULL, **n;
  U8 ***tail = &lst;
  I64 i;

  QueInit((U8 *)&head);
  CHECK(head.next == &head && head.last == &head, "QueInit self-links");

  n1.v = 1; n2.v = 2; n3.v = 3;
  QueIns((U8 *)&n1, (U8 *)&head);
  QueIns((U8 *)&n2, (U8 *)&n1);
  QueIns((U8 *)&n3, (U8 *)&n2);

  CHECK(head.next == &n1 && n1.next == &n2 && n2.next == &n3 && n3.next == &head,
        "QueIns links forward");
  CHECK(head.last == &n3 && n3.last == &n2 && n1.last == &head,
        "QueIns links backward");

  QueRem((U8 *)&n2);
  CHECK(n1.next == &n3 && n3.last == &n1, "QueRem unlinks");

  for (i = 0; i < 3; i++) {
    n = (U8 **)MAlloc(32, NULL);
    CHECK(n != NULL, "LinkedLst node alloc");
    *n = NULL;
    *tail = n;
    tail = (U8 ***)n;   /* this node's next field is the new tail slot */
  }
  CHECK_EQ(LinkedLstSize(lst), 96, "LinkedLstSize sums MSize2 over nodes");
  LinkedLstDel(lst);
}

static void test_string(void) {
  U8 buf[256];
  U8 *m, *av[2];
  U8 jbuf[64];

  StrPrint(buf, (U8 *)"%d-%s", (I64)42, (U8 *)"x");
  CHECK_EQ(StrCmp(buf, (U8 *)"42-x"), 0, "StrPrint");

  CatPrint(buf, (U8 *)"!%X", (I64)255);
  CHECK_EQ(StrCmp(buf, (U8 *)"42-x!FF"), 0, "CatPrint appends");

  m = MStrPrint((U8 *)"%s/%d", "dir", (I64)7);
  CHECK(m != NULL && strcmp((char *)m, "dir/7") == 0, "MStrPrint allocates");
  Free(m);

  av[0] = (U8 *)"a";
  av[1] = (U8 *)"b";
  StrPrintJoin(jbuf, (U8 *)"%s+%s", 2, av);
  CHECK_EQ(StrCmp(jbuf, (U8 *)"a+b"), 0, "StrPrintJoin substitutes %s");

  CHECK_EQ(StrIMatch((U8 *)"Hello", (U8 *)"hELLO"), 0, "StrIMatch");
  CHECK_EQ(StrOcc((U8 *)"banana", 'a'), 3, "StrOcc");
}

static void test_hash(void) {
  CHashTable *t = HashTableNew(16, NULL);
  CHashGeneric *h;

  CHECK(t != NULL, "HashTableNew");
  HashTableAdd(t, (U8 *)"alpha", 1);
  h = HashTableAdd(t, (U8 *)"beta", 2);
  CHECK(h != NULL, "HashTableAdd");

  CHECK_EQ(HashTypeNum(HashFind(t, (U8 *)"beta")), 2, "HashFind hits");
  CHECK(HashFind(t, (U8 *)"gamma") == NULL, "HashFind misses");
  HashTableDel(t);
}

static void test_file(void) {
  const char *tmp = getenv("TEMP");
  char path[512];
  I64  n, sz = 0;
  U8  *r, *e;

#ifdef _WIN32
  if (!tmp) tmp = getenv("TMP");
  if (!tmp) tmp = ".";
  snprintf(path, sizeof(path), "%s\\holyc_phase0_test.txt", tmp);
#else
  if (!tmp) tmp = getenv("TMPDIR");
  if (!tmp) tmp = "/tmp";
  snprintf(path, sizeof(path), "%s/holyc_phase0_test.txt", tmp);
#endif

  n = FileWrite((U8 *)path, (U8 *)"holyc\n", 6);
  CHECK_EQ(n, 6, "FileWrite writes all bytes");
  CHECK(DirFile((U8 *)path), "DirFile sees the file");

  r = FileRead((U8 *)path, &sz, NULL);
  CHECK(r != NULL, "FileRead returns a buffer");
  CHECK_EQ(sz, 6, "FileRead reports size");
  CHECK(r && memcmp(r, "holyc\n", 6) == 0, "FileRead roundtrip content");
  Free(r);

  e = ExtDft((U8 *)"abc", (U8 *)"HC");
  CHECK_EQ(StrCmp(e, (U8 *)"abc.HC"), 0, "ExtDft appends when missing");
  Free(e);

  e = ExtDft((U8 *)"abc.TXT", (U8 *)"HC");
  CHECK_EQ(StrCmp(e, (U8 *)"abc.TXT"), 0, "ExtDft leaves existing extension");
  Free(e);

  e = ExtChg((U8 *)"a.b.c", (U8 *)"Z");
  CHECK_EQ(StrCmp(e, (U8 *)"a.b.Z"), 0, "ExtChg replaces last extension");
  Free(e);
}

static void test_bits(void) {
  I64 v = 0;

  CHECK_EQ(Bsf(0x100), 8, "Bsf");
  CHECK_EQ(Bsr(0x81), 7, "Bsr");
  CHECK_EQ(Bts(&v, 40), 0, "Bts returns previous bit");
  CHECK_EQ(v & ((I64)1 << 40), (I64)1 << 40, "Bts sets the bit");
  CHECK_EQ(Btr(&v, 40), 1, "Btr returns previous bit");
  CHECK_EQ(v, 0, "Btr clears the bit");
  CHECK_EQ(MinI64(3, -2), -2, "MinI64");
  CHECK_EQ(MaxI64(3, -2), 3, "MaxI64");
  CHECK_EQ(ClampI64(99, 0, 10), 10, "ClampI64");
  CHECK_EQ(CeilU64(100), 128, "CeilU64");
}

static void test_jit(void) {
  CJitArena a, b;
  U8 *f;
  Bool ok;

  CHECK(JitArenaOpen(&a, 1 << 20, NULL), "arena opens");

  f = JitEmitRetImm(&a, 0x1234567890LL);
  JitArenaSeal(&a);
  CHECK_EQ(JitCall0(f), 0x1234567890LL, "mov rax,imm64; ret executes");

  f = JitEmitAdd2(&a);
  JitArenaSeal(&a);
  CHECK_EQ(JitCall2(f, 20, 22), 42, "two-argument add executes");

  /* The compiler's JIT mode embeds absolute addresses (CmpFixUpJITAsm). */
  f = JitEmitLoadAbs(&a, (I64)&g_abs_value);
  JitArenaSeal(&a);
  CHECK_EQ(JitCall0(f), 0x1122334455667788LL,
           "absolute-addressed load returns the live global");

  printf("INFO  arena base %p size %lld used %lld\n",
         (void *)a.base, (long long)a.size, (long long)a.used);
  JitArenaClose(&a);

  /* Does the OS honour a fixed base? This decides the LLVM strategy. */
  {
    void *want = (void *)(U64)0x0000000200000000ULL;
    ok = JitArenaOpen(&b, 1 << 20, want);
    if (!ok) {
      printf("INFO  fixed-base reservation REFUSED\n");
      g_pass++;   /* refusal is a valid answer, not a test failure */
    } else {
      int honoured = (b.base == (U8 *)want);
      printf("INFO  fixed-base reservation %s (asked %p, got %p)\n",
             honoured ? "HONOURED" : "MOVED", want, (void *)b.base);
      g_pass++;
      JitArenaClose(&b);
    }
  }
}

int main(void) {
  printf("HolyC Phase 0 spike -- hcrt + jit\n\n");

  test_memory();
  test_queue();
  test_string();
  test_hash();
  test_file();
  test_bits();
  test_jit();

  printf("\n%d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
