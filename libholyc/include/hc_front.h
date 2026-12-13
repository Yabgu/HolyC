/* hc_front.h -- the HolyC front end: tokens, types, lexer, preprocessor,
 * parser, AST, diagnostics.
 *
 * This is the whole language surface of libholyc. A caller that only wants to
 * lex or parse needs nothing else from the library.
 *
 * All compiler state lives in a single HcProgram. There are no file-scope
 * mutable globals anywhere in libholyc, so several programs can be open at
 * once and a REPL can reset by dropping the arena the AST lives in.
 *
 * Stage 0 surface (the subset a compiler written in HolyC needs):
 *   - preprocessor: #define / #undef / #ifdef / #ifndef / #else / #endif,
 *     #include "file" relative to the including file, with cycle/depth guards
 *   - switch / case / dft: (HolyC's spelling of default:)
 *   - globals, arrays, pointers, class / struct / union with computed layout
 *   - sizeof(Type), sizeof expr, C-style casts
 *   - typed loads and stores for U8..I64/U64/F64 and pointers
 *
 * Grounded in the real definitions:
 *   token kinds      Kernel/KernelA.HH:2079-2122  (TK_IDENT, TK_STR, ...)
 *   keywords         Compiler/CompilerA.HH:239-283
 *   implicit Print   Demo/Define.HC  ("%S %S?","ST_EXIT","ST_YES_NO";)
 *
 * Implemented subset is documented in docs/HOLYC.md. Anything outside it is
 * reported as an error with a line number, never silently mis-run.
 */
#ifndef HC_FRONT_H
#define HC_FRONT_H

#include <setjmp.h>
#include <stddef.h>

#include "hcrt.h"

/* die()-style termination: MSVC spells the attribute __declspec, GCC and
 * Clang spell it __attribute__. Without it, -Wreturn-type cannot see that
 * every switch arm is covered. */
#if defined(_MSC_VER)
#  define HC_NORETURN __declspec(noreturn)
#elif defined(__GNUC__)
#  define HC_NORETURN __attribute__((noreturn))
#else
#  define HC_NORETURN
#endif

/* ------------------------------------------------------------------ */
/* tokens                                                              */
/* ------------------------------------------------------------------ */

typedef enum {
  T_EOF = 0, T_IDENT, T_INT, T_FLT, T_STR, T_CHAR,
  T_LP, T_RP, T_LB, T_RB, T_LC, T_RC,
  T_SEMI, T_COMMA, T_ASSIGN, T_QUESTION, T_COLON,
  T_PLUS, T_MINUS, T_STAR, T_SLASH, T_PERCENT,
  T_EQ, T_NE, T_LT, T_LE, T_GT, T_GE,
  T_ANDAND, T_OROR, T_NOT, T_AMP, T_PIPE, T_CARET, T_TILDE,
  T_SHL, T_SHR, T_INC, T_DEC,
  T_PLUSEQ, T_MINUSEQ, T_STAREQ, T_SLASHEQ, T_PERCENTEQ,
  T_DOT, T_ARROW, T_DCOLON
} Tk;

typedef struct Token {
  Tk   kind;
  int  line;
  I64  i;
  double f;
  char *s;
} Token;

/* ------------------------------------------------------------------ */
/* types                                                               */
/* ------------------------------------------------------------------ */

typedef enum { TY_VOID = 0, TY_INT, TY_FLT, TY_PTR, TY_ARRAY, TY_STRUCT } TyKind;

typedef struct HcType HcType;

/* One class/struct/union member. `offset` is computed when the type is
 * completed; a union member is always at 0. */
typedef struct HcField {
  char   *name;
  HcType *type;
  int     offset;
} HcField;

struct HcType {
  TyKind  k;
  const char *name;      /* "I64", "Node"; NULL for a pointer/array */
  int     size;          /* bytes, complete types only */
  int     align;         /* power of two, >= 1 */
  int     sign;          /* TY_INT: 1 signed, 0 unsigned */
  int     is_union;      /* TY_STRUCT: union rather than struct/class */
  int     complete;      /* layout computed; 0 while a class body is parsed */
  HcType *base;          /* TY_PTR / TY_ARRAY element type */
  I64     nelem;         /* TY_ARRAY */
  HcField *fields;       /* TY_STRUCT */
  int     nfields;
  HcType *next;          /* program's list of named or interned types */
};

/* ------------------------------------------------------------------ */
/* AST                                                                 */
/* ------------------------------------------------------------------ */

typedef enum {
  E_INT, E_FLT, E_STR, E_CHAR, E_ID, E_BIN, E_UN,
  E_CALL, E_ASSIGN, E_PREINC, E_PREDEC, E_POSTINC, E_POSTDEC,
  /* Stage 0 */
  E_INDEX,     /* l[r]           */
  E_MEMBER,    /* l . s          */
  E_ARROW,     /* l -> s         */
  E_DEREF,     /* *l             */
  E_ADDR,      /* &l             */
  E_CAST,      /* (type)l        */
  E_SIZEOF,    /* sizeof(type) when `type` is set, sizeof l otherwise */
  E_TERNARY,   /* l ? r : c      */
  E_INIT       /* { a, b, c }    */
} Ek;

typedef struct Ex {
  Ek   k;
  int  line;
  I64  i;
  double f;
  char *s;           /* name, field name or operator */
  HcType *type;      /* E_CAST / E_SIZEOF target type */
  struct Ex *l, *r;
  struct Ex *c;      /* E_TERNARY else-branch */
  struct Ex *args;   /* call arguments */
  struct Ex *next;   /* list link */
} Ex;

typedef enum {
  S_BLOCK, S_EXPR, S_DECL, S_IF, S_WHILE, S_FOR, S_DO,
  S_RETURN, S_BREAK, S_CONTINUE, S_PRINT,
  S_SWITCH,    /* e = selector, cases = S_CASE chain */
  S_CASE       /* e = value (NULL for default), body = statements */
} Sk;

typedef struct St {
  Sk   k;
  int  line;
  char *name;
  HcType *type;
  Ex  *e, *e2, *e3;
  struct St *body, *els, *init, *step, *next;
  struct St *cases;    /* S_SWITCH: case chain; S_CASE: body statements */
} St;

typedef struct Fun {
  char *name;
  HcType *ret;       /* declared return type; void for a U0 function */
  char **params;
  HcType **param_types;
  int    nparams;
  St    *body;
  struct Fun *next;
} Fun;

/* ------------------------------------------------------------------ */
/* preprocessor state (private to hc_front.c)                          */
/* ------------------------------------------------------------------ */

struct HcMacro;

/* ------------------------------------------------------------------ */
/* program state                                                       */
/* ------------------------------------------------------------------ */

/* One bump-arena block. Every AST node and every identifier string a parse
 * produces lives in the arena, so a reset is "drop the blocks". */
typedef struct HcBlock {
  struct HcBlock *next;
  size_t cap, used;
} HcBlock;

#define HC_ERRMSG 320

typedef struct HcProgram {
  /* tokens for the most recent HcLex call */
  Token *tok;
  int    ntok, tpos;

  /* arena: AST nodes, names, read-in source, types */
  HcBlock *blocks;
  size_t   arena_bytes;
  int      arena_nblocks;

  /* parsed program: functions newest-first, top-level statements in order */
  Fun  *funs;
  St   *top;
  St  **top_tail;

  /* types: named class/struct/union declarations, plus interned pointers */
  HcType *types;
  HcType *ptr_types;
  HcType *prim[16];
  int     nprim;

  /* preprocessor macros, reset by every HcLex */
  struct HcMacro *macros;

  /* diagnostics */
  const char *file;
  int         cur_line;
  int         in_parse;     /* a parser is running: err_at_eof is meaningful */
  int         err_at_eof;   /* last error was raised at end of input */
  int         err_line;
  int         err_count;
  char        err_msg[HC_ERRMSG];
  const char *err_prefix;   /* printed as "<prefix>: <message>" */

  /* error trapping: see HC_TRY. The jmp_buf lives behind a pointer because an
   * embedded one would force 16-byte alignment on this struct and pad it. */
  void *err_trap;           /* jmp_buf *, allocated on first HC_TRY */
  int   err_active;
} HcProgram;

/* Program lifetime. HcProgramNew never returns NULL; HcProgramFree accepts
 * NULL. HcProgramReset drops the tokens, the AST, every string and every
 * macro, keeping the error and diagnostic settings. */
HcProgram *HcProgramNew(void);
void       HcProgramFree(HcProgram *p);
void       HcProgramReset(HcProgram *p);

/* Printed before every uncaught diagnostic, e.g. "hcc: line 3: ...". */
void HcProgramSetErrorPrefix(HcProgram *p, const char *prefix);

/* ------------------------------------------------------------------ */
/* arena                                                              */
/* ------------------------------------------------------------------ */

void *HcAlloc(HcProgram *p, size_t n);                     /* zeroed */
char *HcStrDup(HcProgram *p, const char *s);
char *HcStrNDup(HcProgram *p, const char *s, size_t n);

/* Read a whole file into the arena, NUL-terminated. Raises on failure. */
char *HcReadFile(HcProgram *p, const char *path);

/* Is `addr` inside one of the program's arena blocks? The interpreter uses
 * this to tell a real pointer (a string literal, or any AST-owned string) from
 * a wild one, so a bad dereference is a catchable error instead of a crash. */
int HcAddrInArena(const HcProgram *p, const void *addr);

/* ------------------------------------------------------------------ */
/* types                                                              */
/* ------------------------------------------------------------------ */

/* A primitive by name: "U0" "I0" "U8" "I8" ... "I64" "U64" "F64" "Bool"
 * "char". Returns NULL when the name is not a primitive. Results are cached
 * in the program, so the pointer is stable for the program's lifetime. */
HcType *HcTypePrim(HcProgram *p, const char *name);

/* A declared class/struct/union by name, NULL if there is none. */
HcType *HcTypeNamed(HcProgram *p, const char *name);

/* Interned pointer-to-base; the same base always yields the same HcType. */
HcType *HcTypePtr(HcProgram *p, HcType *base);

/* A fresh array type (not interned: element counts are per declaration). */
HcType *HcTypeArray(HcProgram *p, HcType *base, I64 n);

/* The member `name` of a struct/union type, NULL if absent. */
HcField *HcTypeField(HcType *t, const char *name);

/* Array-of-T decays to pointer-to-T; every other type is returned as is. */
HcType *HcTypeDecay(HcType *t);

int HcTypeIsVoid(const HcType *t);   /* NULL counts as void */
int HcTypeIsInt(const HcType *t);    /* TY_INT */
int HcTypeIsPtr(const HcType *t);    /* TY_PTR or TY_ARRAY */

/* ------------------------------------------------------------------ */
/* errors                                                             */
/* ------------------------------------------------------------------ */
/*
 * HcError() formats a diagnostic like die() did and then either longjmps to
 * the innermost HC_TRY, or writes it to stderr and exits(1) when no trap is
 * armed. A consumer that wants to survive a bad parse (a REPL, a test driver)
 * arms a trap; a one-shot CLI need not.
 *
 *   if (HC_TRY(p) == 0) { HcLex(p, src, file); HcParse(p, file, NULL); }
 *   else               { p->err_msg, p->err_line are set }
 *   HcErrorLeave(p);
 *
 * A trap does not nest: HC_TRY replaces any previous handler in p.
 */
void         HcErrorEnter(HcProgram *p);
void         HcErrorLeave(HcProgram *p);
HC_NORETURN void HcError(HcProgram *p, const char *fmt, ...);

/* The trap buffer HC_TRY needs; valid only between HcErrorEnter and
 * HcErrorLeave. */
jmp_buf *HcErrorTrap(HcProgram *p);

#define HC_TRY(p) (HcErrorEnter(p), setjmp(*HcErrorTrap(p)))

/* ------------------------------------------------------------------ */
/* lexer                                                              */
/* ------------------------------------------------------------------ */

/* Preprocess `src` (macros, conditionals, includes) and lex the result into
 * p->tok, replacing any previous token stream. The tokens themselves are
 * transient; AST built from them is not. `filename` anchors #include
 * resolution: an included name is looked up beside it first. */
void HcLex(HcProgram *p, const char *src, const char *filename);

int          HcTokenCount(const HcProgram *p);
const Token *HcTokenAt(const HcProgram *p, int i);
const char  *HcTokenName(Tk k);

/* ------------------------------------------------------------------ */
/* parser                                                             */
/* ------------------------------------------------------------------ */

/* Parse p->tok, appending functions to p->funs and top-level statements to
 * p->top. When first_new_top is non-NULL it receives the first statement this
 * call added (NULL if the input declared only functions or classes). */
Fun *HcParse(HcProgram *p, const char *filename, St **first_new_top);

/* Lex + parse in one step. */
Fun *HcLoad(HcProgram *p, const char *src, const char *filename,
            St **first_new_top);

Fun *HcFindFun(HcProgram *p, const char *name);

/* Brace balance of a snippet, ignoring string and char constants, both comment
 * forms, "$...$" strings, and preprocessor lines. 0 means balanced, positive
 * means that many unclosed braces. Used by readers that accept multi-line
 * input. */
int HcBraceDepth(const char *text);

#endif /* HC_FRONT_H */
