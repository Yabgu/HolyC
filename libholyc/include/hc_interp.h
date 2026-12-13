/* hc_interp.h -- the reference interpreter: values, scopes, builtins.
 *
 * The interpreter is the semantic definition of the subset. The JIT is
 * optimised against it and the tests assert the two agree. It runs directly on
 * the AST in an HcProgram, so it needs no compilation step at all.
 *
 * Memory model: every variable, array element and class instance lives in real
 * host memory, so a pointer value is a genuine address. That is what makes
 * `&x`, `p[i]`, `ptr->field` and passing a U8 * to a runtime builtin mean the
 * same thing here as in compiled code.
 *
 * Globals live in the HcInterp, not in the HcProgram: two sessions can share
 * one parse, and HcInterpReset clears state without discarding the AST.
 */
#ifndef HC_INTERP_H
#define HC_INTERP_H

#include "hc_front.h"

typedef enum { V_INT = 0, V_FLT, V_STR, V_PTR, V_VOID } HcVk;

typedef struct HcVal {
  HcVk  k;
  I64   i;      /* integer, or a pointer's host address */
  double f;
  char *s;      /* V_STR: the same address as i; kept for simple callers */
  HcType *type; /* static type where known (pointer scaling, sizeof) */
} HcVal;

typedef struct HcInterp HcInterp;   /* opaque: scope chain and control state */

/* Lifetime. HcInterpNew takes the program it will evaluate; the interpreter
 * must not outlive it. */
HcInterp *HcInterpNew(HcProgram *p);
void      HcInterpFree(HcInterp *in);

/* Drop every global binding and local frame, keeping the program. */
void HcInterpReset(HcInterp *in);

/* Recursion limit; the default is 2000 nested calls. */
void HcInterpSetMaxDepth(HcInterp *in, int depth);

/* Command-line arguments for Main(argc, argv). Copied into host memory and
 * kept until the next call. argv[0] is the program name. */
void HcInterpSetArgs(HcInterp *in, int argc, char **argv);

/* Native-call escape. When set, every call to a user function first asks the
 * hook; returning non-zero means the hook produced `out` (typically by calling
 * compiled code) and the interpreter must not run the body. This is how a
 * shell makes `:mode jit` mean something for top-level statements, which only
 * the interpreter can execute. */
typedef int (*HcNativeCallFn)(void *ctx, Fun *f, const HcVal *args, int argc,
                              HcVal *out);
void HcInterpSetNativeHook(HcInterp *in, HcNativeCallFn fn, void *ctx);

/* Restore a sane state after a caught error (see HC_TRY): pop to globals,
 * clear control flow and recursion depth. Globals are kept. */
void HcInterpRecover(HcInterp *in);

/* REPL semantics: execute a chain of top-level statements, echoing the value of
 * any bare expression statement that produced one. A top-level `return` ends
 * the chain; a stray `break`/`continue` is reported. Returns 1 if a top-level
 * return ended the chain. */
int HcInterpEvalTopLevel(HcInterp *in, St *s);

/* Evaluation. `out` receives the value (V_VOID when there is none) and may be
 * NULL. Errors go through HcError() on the program. */
HcVal HcInterpEvalExpr(HcInterp *in, Ex *e);

/* Execute one statement / a statement chain. Control transfers (return/break)
 * are consumed at the nearest enclosing construct; a stray `break` outside a
 * loop is reported. */
void HcInterpExecStmt(HcInterp *in, St *s);
void HcInterpExecList(HcInterp *in, St *s);

/* Call a user function by node, with already-evaluated arguments. */
HcVal HcInterpCallFun(HcInterp *in, Fun *f, const HcVal *args, int argc);

/* hcc's `interp` driver: Main() or Main(argc, argv) if defined, else the
 * top-level statements. Returns 0 on success. */
int HcInterpRunProgram(HcInterp *in, HcProgram *p);

/* Globals. Returns V_VOID and clears *found when the name is unbound. */
HcVal HcInterpGetGlobal(HcInterp *in, const char *name, int *found);

/* Define the program's top-level globals (once) so a call into Main sees them
 * initialised. HcInterpRunProgram does this itself; a caller that invokes Main
 * directly wants to call it first. */
void HcInterpInitGlobals(HcInterp *in, HcProgram *p);

/* Values. */
HcVal HcValInt(I64 i);
HcVal HcValFlt(double f);
HcVal HcValStr(char *s);
HcVal HcValPtr(void *p, HcType *t);
HcVal HcValVoid(void);
int   HcValTruthy(HcVal v);
I64   HcValToI64(HcVal v);
double HcValToF64(HcVal v);
const char *HcValTypeName(HcVal v);

/* The Print builtin's formatter: `n` values, values[0] carrying the format. */
void HcPrintVals(const HcVal *v, int n);

/* Format `n` values against `fmt` into a freshly allocated NUL-terminated
 * string (malloc'd; the caller frees). Used by StrPrint and MStrPrint. */
char *HcFormat(const char *fmt, const HcVal *v, int n);

/* Print one value the way a REPL echoes a result: "%lld\n", "%g\n", "%s\n",
 * nothing at all for V_VOID. */
void HcValPrintLine(HcVal v);

/* Is `name` one of the builtins the interpreter provides (Print, Abs, ...)? */
int HcIsBuiltin(const char *name);

#endif /* HC_INTERP_H */
