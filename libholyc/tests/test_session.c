/* test_session.c -- libholyc holds no shared mutable state.
 *
 * The point of moving hcc's file-scope tables into HcProgram/HcInterp/HcJit is
 * that two independent sessions can live in one process without interfering.
 * This test proves it the only way that counts: run two programs at the same
 * time, interleaved, and check each one's answers are its own.
 *
 * Checks:
 *   1. two programs lex and parse independently
 *   2. two interpreters keep separate globals
 *   3. two JITs emit into separate arenas and return separate results
 *   4. a reset on one session leaves the other's AST and globals intact
 *   5. a caught parse error in one session does not disturb the other
 *   6. an HcProgram can be reset and reused, and function lookup still works
 */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <stdio.h>
#include <string.h>

#include "hc_front.h"
#include "hc_interp.h"
#include "hc_jit.h"

static int g_pass = 0, g_fail = 0;

static void check(const char *what, int ok) {
  if (ok) { g_pass++; printf("PASS  %s\n", what); }
  else    { g_fail++; printf("FAIL  %s\n", what); }
}

static void check_int(const char *what, I64 got, I64 want) {
  if (got == want) { g_pass++; printf("PASS  %s\n", what); }
  else { g_fail++; printf("FAIL  %s: got %lld, want %lld\n", what,
                          (long long)got, (long long)want); }
}

/* Program A: defines Triple and a global-free Main. */
static const char *kSrcA =
  "I64 Triple(I64 n) { return n * 3; }\n"
  "U0 Main() { \"A\\n\"; }\n";

/* Program B: same function name, different body, plus its own global. */
static const char *kSrcB =
  "I64 Triple(I64 n) { return n * 7; }\n"
  "I64 base = 100;\n"
  "U0 Main() { \"B\\n\"; }\n";

int main(void) {
  HcProgram *pa = HcProgramNew();
  HcProgram *pb = HcProgramNew();
  HcInterp  *ia;
  HcInterp  *ib;
  HcJit     *ja;
  HcJit     *jb;

  HcProgramSetErrorPrefix(pa, "sessionA");
  HcProgramSetErrorPrefix(pb, "sessionB");

  /* 1. parse both ---------------------------------------------------- */
  HcLoad(pa, kSrcA, "A.HC", NULL);
  HcLoad(pb, kSrcB, "B.HC", NULL);
  check("A parsed its own function", HcFindFun(pa, "Triple") != NULL);
  check("B parsed its own function", HcFindFun(pb, "Triple") != NULL);
  check("A and B hold different Fun nodes",
        HcFindFun(pa, "Triple") != HcFindFun(pb, "Triple"));
  check("A has no top-level statements", pa->top == NULL);
  check("B has its own top-level statements", pb->top != NULL);

  /* 2. two interpreters, separate globals ---------------------------- */
  ia = HcInterpNew(pa);
  ib = HcInterpNew(pb);

  {
    /* B declares 'base' at top level; A has no such name. */
    HcInterpExecList(ib, pb->top);
  }
  {
    int found_a = 0, found_b = 0;
    HcVal va = HcInterpGetGlobal(ia, "base", &found_a);
    HcVal vb = HcInterpGetGlobal(ib, "base", &found_b);
    (void)va;
    check("A's globals do not contain B's 'base'", found_a == 0);
    check("B's globals do contain 'base'", found_b == 1);
    check_int("B's 'base' is 100", HcValToI64(vb), 100);
  }

  /* 3. two JITs, separate arenas ------------------------------------- */
  ja = HcJitNew(pa, 1 << 16);
  jb = HcJitNew(pb, 1 << 16);
  HcJitCompile(ja);
  HcJitCompile(jb);

  check("A compiled Triple", HcJitIsCompiled(ja, "Triple"));
  check("B compiled Triple", HcJitIsCompiled(jb, "Triple"));
  check("A and B emitted into different arenas",
        HcJitEntryOf(ja, "Triple") != HcJitEntryOf(jb, "Triple"));
  check_int("A's Triple(5) = 15", HcJitCall2(ja, "Triple", 5, 0), 15);
  check_int("B's Triple(5) = 35", HcJitCall2(jb, "Triple", 5, 0), 35);
  check_int("A's Triple(5) still 15 after B ran", HcJitCall2(ja, "Triple", 5, 0), 15);

  /* 4. resetting A leaves B intact ----------------------------------- */
  HcProgramReset(pa);
  HcInterpReset(ia);
  HcJitReset(ja);
  check("A forgot its functions", HcFindFun(pa, "Triple") == NULL);
  check("B kept its function", HcFindFun(pb, "Triple") != NULL);
  check("B can still call Triple", HcJitIsCompiled(jb, "Triple"));
  check_int("B's Triple(2) = 14 after A reset", HcJitCall2(jb, "Triple", 2, 0), 14);
  {
    int found = 0;
    HcVal v = HcInterpGetGlobal(ib, "base", &found);
    check("B kept its global after A reset", found == 1);
    check_int("B's global is still 100", HcValToI64(v), 100);
  }

  /* 5. a caught error in A does not disturb B ------------------------ */
  if (HC_TRY(pa) == 0) {
    HcLoad(pa, "I64 Broken(I64 n) { return n * ; }\n", "bad.HC", NULL);
    HcErrorLeave(pa);
    check("A's bad input should have raised", 0);
  } else {
    HcErrorLeave(pa);
    check("A caught its own parse error", pa->err_msg[0] != 0);
  }
  check("A has no Broken function", HcFindFun(pa, "Broken") == NULL);
  check("B still parses and calls", HcFindFun(pb, "Triple") != NULL);
  check_int("B's Triple(3) = 21 after A's error", HcJitCall2(jb, "Triple", 3, 0), 21);

  /* 6. A is reusable after the reset and error ----------------------- */
  if (HC_TRY(pa) == 0) {
    HcLoad(pa, "I64 Twice(I64 n) { return n + n; }\n", "A2.HC", NULL);
    HcErrorLeave(pa);
  } else {
    HcErrorLeave(pa);
    check("A reloads cleanly", 0);
  }
  check("A has Twice after reload", HcFindFun(pa, "Twice") != NULL);
  check("A still has no Triple", HcFindFun(pa, "Triple") == NULL);
  HcJitCompile(ja);
  check_int("A's reloaded Twice(9) = 18", HcJitCall2(ja, "Twice", 9, 0), 18);

  HcJitFree(ja);
  HcJitFree(jb);
  HcInterpFree(ia);
  HcInterpFree(ib);
  HcProgramFree(pa);
  HcProgramFree(pb);

  printf("\n%d passed, %d failed\n", g_pass, g_fail);
  return g_fail == 0 ? 0 : 1;
}
