/* stage1/core.HC -- shared state, tables and helpers for the Stage 1
 * self-hosting HolyC compiler.
 *
 * The Unlicense (public domain). No TempleOS code.
 *
 * This file is written in the Stage 0 subset hcc accepts, because hcc is what
 * compiles it the first time. The subset's sharp edges, measured:
 *   - no |= &= ^= <<= >>=        (the Stage 0 lexer has no such tokens)
 *   - no struct-by-value returns (they give wrong answers)
 *   - no body-less prototypes    (a forward *call* is still fine)
 *   - shallow host recursion     (~100 frames; the VM never recurses)
 *   - no global pointer arrays   (Stage 0 mis-lays those out)
 * So every table is one heap block behind a single global pointer, and the
 * bytecode VM uses an explicit frame stack instead of the host stack.
 */

#ifndef STAGE1_CORE_HC
#define STAGE1_CORE_HC

/* ------------------------------------------------------------ type kinds */

#define TY_VOID  0
#define TY_INT   1
#define TY_FLT   2
#define TY_PTR   3
#define TY_ARR   4
#define TY_REC   5

/* -------------------------------------------------------- VM value codes */

#define TC_U8    0
#define TC_I8    1
#define TC_U16   2
#define TC_I16   3
#define TC_U32   4
#define TC_I32   5
#define TC_I64   6
#define TC_F64   7
#define TC_PTR   8

/* ----------------------------------------------------------- token kinds */

#define TK_EOF   0
#define TK_ID    1
#define TK_INT   2
#define TK_FLT   3
#define TK_STR   4
#define TK_CHAR  5
#define TK_P     6

/* punctuation codes */
#define P_LP        1
#define P_RP        2
#define P_LB        3
#define P_RB        4
#define P_LC        5
#define P_RC        6
#define P_SEMI      7
#define P_COMMA     8
#define P_ASSIGN    9
#define P_QUESTION  10
#define P_COLON     11
#define P_PLUS      12
#define P_MINUS     13
#define P_STAR      14
#define P_SLASH     15
#define P_PERCENT   16
#define P_EQ        17
#define P_NE        18
#define P_LT        19
#define P_LE        20
#define P_GT        21
#define P_GE        22
#define P_ANDAND    23
#define P_OROR      24
#define P_NOT       25
#define P_AMP       26
#define P_PIPE      27
#define P_CARET     28
#define P_TILDE     29
#define P_SHL       30
#define P_SHR       31
#define P_INC       32
#define P_DEC       33
#define P_PLUSEQ    34
#define P_MINUSEQ   35
#define P_STAREQ    36
#define P_SLASHEQ   37
#define P_PERCENTEQ 38
#define P_DOT       39
#define P_ARROW     40

/* ----------------------------------------------------------- VM opcodes */

#define OP_HALT      0
#define OP_PUSH      1    /* imm */
#define OP_POP       2
#define OP_DUP       3
#define OP_SWAP      4
#define OP_LADDR     5    /* fp + imm */
#define OP_GADDR     6    /* guest data offset imm */
#define OP_LOAD      7    /* tcode */
#define OP_STORE     8    /* tcode: val=pop, addr=pop, store, push val */
#define OP_ADD       9
#define OP_SUB       10
#define OP_MUL       11
#define OP_DIV       12
#define OP_DIVU      13
#define OP_MOD       14
#define OP_SHL       15
#define OP_SHR       16
#define OP_AND       17
#define OP_OR        18
#define OP_XOR       19
#define OP_NEG       20
#define OP_NOT       21
#define OP_EQ        22
#define OP_NE        23
#define OP_LT        24
#define OP_LE        25
#define OP_GT        26
#define OP_GE        27
#define OP_LTU       28
#define OP_LEU       29
#define OP_GTU       30
#define OP_GEU       31
#define OP_FADD      32
#define OP_FSUB      33
#define OP_FMUL      34
#define OP_FDIV      35
#define OP_FNEG      36
#define OP_FEQ       37
#define OP_FNE       38
#define OP_FLT       39
#define OP_FLE       40
#define OP_FGT       41
#define OP_FGE       42
#define OP_I2F       43
#define OP_F2I       44
#define OP_SX8       45
#define OP_ZX8       46
#define OP_SX16      47
#define OP_ZX16      48
#define OP_SX32      49
#define OP_ZX32      50
#define OP_JMP       51    /* target */
#define OP_JZ        52    /* target */
#define OP_JNZ       53    /* target */
#define OP_CALL      54    /* target, nargs, frame_bytes */
#define OP_RET       55
#define OP_RETV      76    /* return from a U0 function: no value */
#define OP_COMPOUND  56    /* binop, tcode */
#define OP_POSTINC   57    /* step, tcode */
#define OP_PREADD    58    /* step, tcode */
#define OP_BUILTIN   59    /* id, nargs */
#define OP_PLIT      60    /* guest data offset */
#define OP_PVAL      61    /* nargs, then nargs kind words */
#define OP_PRINTV    62    /* kind: print one value (used by PVAL) */
#define OP_SWAP2     63
#define OP_DROP2     64

/* builtin ids */
#define BI_MALLOC    0
#define BI_CALLOC    1
#define BI_FREE      2
#define BI_MEMCPY    3
#define BI_MEMSET    4
#define BI_STRLEN    5
#define BI_STRCMP    6
#define BI_STRCPY    7
#define BI_STRNEW    8
#define BI_STRPRINT  9
#define BI_MSTRPRINT 10
#define BI_FILEREAD  11
#define BI_FILEWRITE 12
#define BI_DIRFILE   13
#define BI_EXIT      14
#define BI_ABS       15
#define BI_SQRT      16
#define BI_TOI64     17
#define BI_TOF64     18
#define BI_TOUPPER   19
#define BI_PUTCHARS  20
#define BI_PRINT     21

/* print value kinds */
#define VK_INT 0
#define VK_FLT 1
#define VK_STR 2

/* symbol kinds */
#define SY_GLOBAL 0
#define SY_FUNC   1
#define SY_CONST  2
#define SY_TYPE   3

/* --------------------------------------------------------------- limits */

#define MAX_TOK     262144
#define MAX_TYPES   8192
#define MAX_FLDS    65536
#define MAX_SYMS    65536
#define MAX_LOCALS  4096
#define MAX_STR     (1 << 21)
#define MAX_SORD    (1 << 18)
#define MAX_CODE    524288
#define MAX_DATA    (1 << 21)
#define MAX_MACROS  2048
#define MAX_INC     24
#define MAX_PATCH   65536
#define MAX_CALLFIX 65536
#define MAX_LIT     16384
#define MAX_FLT     16384
#define MAX_SRC     (1 << 22)
#define FR_SCRATCH  64

/* ------------------------------------------------------ table structures */

class Tok
{
  I64 kind;
  I64 val;
  I64 off;
  I64 line;
};

class Ty
{
  I64 kind;
  I64 size;
  I64 align;
  I64 sign;
  I64 base;
  I64 nelem;
  I64 fld0;
  I64 nfld;
  I64 isun;
};

class Fld
{
  I64 name;
  I64 nlen;
  I64 type;
  I64 off;
};

class Sym
{
  I64 kind;
  I64 name;
  I64 nlen;
  I64 type;
  I64 off;
  I64 size;
  I64 nparams;
  I64 done;
};

class Macro
{
  I64 name;
  I64 nlen;
  I64 body;
  I64 blen;
  I64 flag;
};

/* A growable byte buffer; the preprocessor and the .hcb writer both use it. */
class Buf
{
  U8 *p;
  I64 n;
  I64 cap;
};

/* --------------------------------------------------------------- globals */

U8  *g_src;
I64  g_srclen;

Tok *g_tok;
I64  g_ntok;
I64  g_tpos;

Ty  *g_ty;
I64  g_nty;

Fld *g_fld;
I64  g_nfld;

Sym *g_sym;
I64  g_nsym;

Macro *g_mac;
I64  g_nmac;

U8  *g_str;
I64  g_nstr;
I64  g_nsord;
I64 *g_soff;
I64 *g_hnext;
I64 *g_htab;
I64  g_hcap;

I64 *g_code;
I64  g_ncode;

U8  *g_data;
I64  g_ndata;

I64 *g_patch;
I64  g_npatch;

/* break and continue fixups, kept apart so loops nest without interleaving */
I64 *g_bfix;
I64  g_nbfix;
I64 *g_cfix;
I64  g_ncfix;

/* symbol lookup: chained hash table, so a name is found in constant time
 * instead of a linear scan. Parsing a 10k-line source makes millions of
 * lookups, which is the difference between minutes and hours. */
I64 *g_symtab;          /* bucket -> symbol index, -1 when empty */
I64 *g_symnext;         /* symbol -> next symbol in its bucket */

/* literals already in the image: pool offset, length, data offset */
I64 *g_litp;
I64 *g_litl;
I64 *g_litd;
I64  g_nlit;

/* call sites to patch once every function has an entry */
I64 *g_callat;
I64 *g_callsy;
I64  g_ncall;

F64 *g_fconst;
I64  g_nfconst;

/* type indices */
I64 g_t_void;
I64 g_t_i8;
I64 g_t_u8;
I64 g_t_i16;
I64 g_t_u16;
I64 g_t_i32;
I64 g_t_u32;
I64 g_t_i64;
I64 g_t_u64;
I64 g_t_f64;
I64 g_t_bool;
I64 g_t_char;
I64 g_t_pstr;

/* locals of the function being compiled */
I64 *g_lname;
I64 *g_lnlen;
I64 *g_ltype;
I64 *g_loff;
I64  g_nloc;
I64  g_frameoff;

/* the function being emitted */
I64  g_curret;
I64  g_curfunc;
I64  g_nparams;
I64  g_labels[256];
I64  g_nlabels;

/* compiler state */
I64  g_line;
I64  g_errcount;

/* keyword ids, interned once by KwInit so keyword tests are integer compares */
I64 g_kw_u0;
I64 g_kw_i0;
I64 g_kw_u8;
I64 g_kw_i8;
I64 g_kw_u16;
I64 g_kw_i16;
I64 g_kw_u32;
I64 g_kw_i32;
I64 g_kw_u64;
I64 g_kw_i64;
I64 g_kw_f64;
I64 g_kw_bool;
I64 g_kw_char;
I64 g_kw_class;
I64 g_kw_struct;
I64 g_kw_union;
I64 g_kw_sizeof;
I64 g_kw_if;
I64 g_kw_else;
I64 g_kw_while;
I64 g_kw_do;
I64 g_kw_for;
I64 g_kw_switch;
I64 g_kw_case;
I64 g_kw_dft;
I64 g_kw_break;
I64 g_kw_continue;
I64 g_kw_return;
I64 g_kw_MAlloc;
I64 g_kw_CAlloc;
I64 g_kw_Free;
I64 g_kw_MemCpy;
I64 g_kw_MemSet;
I64 g_kw_StrLen;
I64 g_kw_StrCmp;
I64 g_kw_StrCpy;
I64 g_kw_StrNew;
I64 g_kw_StrPrint;
I64 g_kw_MStrPrint;
I64 g_kw_FileRead;
I64 g_kw_FileWrite;
I64 g_kw_DirFile;
I64 g_kw_Exit;
I64 g_kw_Abs;
I64 g_kw_Sqrt;
I64 g_kw_ToI64;
I64 g_kw_ToF64;
I64 g_kw_ToUpper;
I64 g_kw_PutChars;
I64 g_kw_Print;

U0 KwInit()
{
  g_kw_u0 = StrInternZ("U0");
  g_kw_i0 = StrInternZ("I0");
  g_kw_u8 = StrInternZ("U8");
  g_kw_i8 = StrInternZ("I8");
  g_kw_u16 = StrInternZ("U16");
  g_kw_i16 = StrInternZ("I16");
  g_kw_u32 = StrInternZ("U32");
  g_kw_i32 = StrInternZ("I32");
  g_kw_u64 = StrInternZ("U64");
  g_kw_i64 = StrInternZ("I64");
  g_kw_f64 = StrInternZ("F64");
  g_kw_bool = StrInternZ("Bool");
  g_kw_char = StrInternZ("char");
  g_kw_class = StrInternZ("class");
  g_kw_struct = StrInternZ("struct");
  g_kw_union = StrInternZ("union");
  g_kw_sizeof = StrInternZ("sizeof");
  g_kw_if = StrInternZ("if");
  g_kw_else = StrInternZ("else");
  g_kw_while = StrInternZ("while");
  g_kw_do = StrInternZ("do");
  g_kw_for = StrInternZ("for");
  g_kw_switch = StrInternZ("switch");
  g_kw_case = StrInternZ("case");
  g_kw_dft = StrInternZ("dft");
  g_kw_break = StrInternZ("break");
  g_kw_continue = StrInternZ("continue");
  g_kw_return = StrInternZ("return");
  g_kw_MAlloc = StrInternZ("MAlloc");
  g_kw_CAlloc = StrInternZ("CAlloc");
  g_kw_Free = StrInternZ("Free");
  g_kw_MemCpy = StrInternZ("MemCpy");
  g_kw_MemSet = StrInternZ("MemSet");
  g_kw_StrLen = StrInternZ("StrLen");
  g_kw_StrCmp = StrInternZ("StrCmp");
  g_kw_StrCpy = StrInternZ("StrCpy");
  g_kw_StrNew = StrInternZ("StrNew");
  g_kw_StrPrint = StrInternZ("StrPrint");
  g_kw_MStrPrint = StrInternZ("MStrPrint");
  g_kw_FileRead = StrInternZ("FileRead");
  g_kw_FileWrite = StrInternZ("FileWrite");
  g_kw_DirFile = StrInternZ("DirFile");
  g_kw_Exit = StrInternZ("Exit");
  g_kw_Abs = StrInternZ("Abs");
  g_kw_Sqrt = StrInternZ("Sqrt");
  g_kw_ToI64 = StrInternZ("ToI64");
  g_kw_ToF64 = StrInternZ("ToF64");
  g_kw_ToUpper = StrInternZ("ToUpper");
  g_kw_PutChars = StrInternZ("PutChars");
  g_kw_Print = StrInternZ("Print");
}

/* result of the last expression parse */
I64  g_extype;
I64  g_exaddr;

/* ---------------------------------------------------------------- error */

U0 ErrLine(I64 line, U8 *msg)
{
  Print("stage1: line %d: %s\n", line, msg);
  g_errcount = g_errcount + 1;
  if (g_errcount > 20) {
    Print("stage1: too many errors\n");
    Exit(1);
  }
}

U0 FatalMsg(U8 *msg)
{
  Print("stage1: %s\n", msg);
  Exit(1);
}

I64 AlignUp(I64 x, I64 a)
{
  if (a <= 1) return x;
  return ((x + a - 1) / a) * a;
}

/* ------------------------------------------------------------- buffers */

U0 BufInit(Buf *b, I64 cap)
{
  if (cap < 16) cap = 16;
  b->p = MAlloc(cap);
  b->n = 0;
  b->cap = cap;
  b->p[0] = 0;
}

U0 BufGrow(Buf *b, I64 need)
{
  U8 *grown;
  I64 cap;
  I64 i;
  if (b->n + need + 1 <= b->cap) return;
  cap = b->cap;
  while (cap < b->n + need + 1) cap = cap * 2;
  grown = MAlloc(cap);
  for (i = 0; i < b->n; i++) grown[i] = b->p[i];
  Free(b->p);
  b->p = grown;
  b->cap = cap;
}

U0 BufPut(Buf *b, U8 *s, I64 n)
{
  I64 i;
  if (n <= 0) return;
  BufGrow(b, n);
  for (i = 0; i < n; i++) b->p[b->n + i] = s[i];
  b->n = b->n + n;
  b->p[b->n] = 0;
}

U0 BufChar(Buf *b, I64 c)
{
  U8 c8;
  c8 = (U8)c;
  BufPut(b, &c8, 1);
}

U0 BufStr(Buf *b, U8 *s)
{
  I64 i;
  i = 0;
  while (s[i]) i++;
  BufPut(b, s, i);
}

U0 BufReset(Buf *b)
{
  b->n = 0;
  if (b->p) b->p[0] = 0;
}

/* ------------------------------------------------------- string pool */

I64 HashBytes(U8 *s, I64 n)
{
  I64 h;
  I64 i;
  h = 1469598103934665603;
  i = 0;
  while (i < n) {
    h = h ^ (I64)s[i];
    h = h * 1099511628211;
    i++;
  }
  return h;
}

U0 StrInit()
{
  g_nstr = 0;
  g_nsord = 0;
  g_str = MAlloc(MAX_STR);
  g_str[0] = 0;
  g_soff = MAlloc(sizeof(I64) * MAX_SORD);
  g_hnext = MAlloc(sizeof(I64) * MAX_SORD);
  g_hcap = 131072;
  /* CAlloc zeroes natively and a bucket of 0 means empty, with an ordinal
   * stored as ordinal+1. A fill loop here would run inside the VM and cost
   * tens of seconds of pure startup, so it is deliberately not used. */
  g_htab = CAlloc(sizeof(I64) * g_hcap);
}

I64 StrIntern(U8 *s, I64 n)
{
  I64 j;
  I64 off;
  I64 b;
  I64 ord;
  I64 o2;
  I64 ok;

  b = HashBytes(s, n) & (g_hcap - 1);
  ord = g_htab[b];
  while (ord != 0) {
    o2 = g_soff[ord - 1];
    ok = 1;
    j = 0;
    while (j < n) {
      if (g_str[o2 + j] != s[j]) { ok = 0; break; }
      j++;
    }
    if (ok && g_str[o2 + n] == 0) return o2;
    ord = g_hnext[ord - 1];
  }

  if (g_nsord >= MAX_SORD) FatalMsg("string pool overflow");
  if (g_nstr + n + 1 > MAX_STR) FatalMsg("string pool overflow");
  for (j = 0; j < n; j++) g_str[g_nstr + j] = s[j];
  g_str[g_nstr + n] = 0;
  off = g_nstr;
  g_nstr = g_nstr + n + 1;
  g_soff[g_nsord] = off;
  g_hnext[g_nsord] = g_htab[b];
  g_htab[b] = g_nsord + 1;
  g_nsord = g_nsord + 1;
  return off;
}

I64 StrInternZ(U8 *s)
{
  I64 n;
  n = 0;
  while (s[n]) n++;
  return StrIntern(s, n);
}

I64 StrLenAt(I64 off)
{
  I64 n;
  n = 0;
  while (g_str[off + n]) n++;
  return n;
}

I64 StrEqAt(I64 a, I64 b)
{
  I64 i;
  i = 0;
  while (g_str[a + i] && g_str[b + i]) {
    if (g_str[a + i] != g_str[b + i]) return 0;
    i++;
  }
  return g_str[a + i] == g_str[b + i];
}

I64 StrEqStr(I64 off, I64 nlen, U8 *s)
{
  I64 i;
  i = 0;
  while (i < nlen) {
    if (s[i] == 0) return 0;
    if (g_str[off + i] != s[i]) return 0;
    i++;
  }
  return s[i] == 0;
}

/* --------------------------------------------------------------- types */

I64 TyNew(I64 kind, I64 size, I64 align, I64 sign)
{
  I64 t;
  if (g_nty >= MAX_TYPES) FatalMsg("too many types");
  t = g_nty;
  g_nty = g_nty + 1;
  g_ty[t].kind = kind;
  g_ty[t].size = size;
  g_ty[t].align = align;
  g_ty[t].sign = sign;
  g_ty[t].base = -1;
  g_ty[t].nelem = 0;
  g_ty[t].fld0 = -1;
  g_ty[t].nfld = 0;
  g_ty[t].isun = 0;
  return t;
}

I64 TyPtr(I64 base)
{
  I64 t;
  I64 i;
  i = 0;
  while (i < g_nty) {
    if (g_ty[i].kind == TY_PTR && g_ty[i].base == base) return i;
    i++;
  }
  t = TyNew(TY_PTR, 8, 8, 0);
  g_ty[t].base = base;
  return t;
}

I64 TyArr(I64 base, I64 n)
{
  I64 t;
  if (n < 0) n = 0;
  t = TyNew(TY_ARR, g_ty[base].size * n, g_ty[base].align, 0);
  g_ty[t].base = base;
  g_ty[t].nelem = n;
  return t;
}

I64 TyDecay(I64 t)
{
  if (t < 0) return t;
  if (g_ty[t].kind == TY_ARR) return TyPtr(g_ty[t].base);
  return t;
}

I64 TyIsPtr(I64 t)
{
  if (t < 0) return 0;
  if (g_ty[t].kind == TY_PTR) return 1;
  if (g_ty[t].kind == TY_ARR) return 1;
  return 0;
}

I64 TyIsFlt(I64 t)
{
  if (t < 0) return 0;
  return g_ty[t].kind == TY_FLT;
}

I64 TyIsInt(I64 t)
{
  if (t < 0) return 0;
  return g_ty[t].kind == TY_INT;
}

I64 TySize(I64 t)
{
  if (t < 0) return 8;
  if (g_ty[t].kind == TY_VOID) return 8;
  return g_ty[t].size;
}

I64 TyAlign(I64 t)
{
  if (t < 0) return 8;
  if (g_ty[t].align < 1) return 1;
  return g_ty[t].align;
}

/* byte size of one pointee, for pointer arithmetic */
I64 TyElem(I64 t)
{
  I64 b;
  if (t < 0) return 1;
  if (g_ty[t].kind == TY_PTR || g_ty[t].kind == TY_ARR) {
    b = g_ty[t].base;
    if (b >= 0 && g_ty[b].size > 0) return g_ty[b].size;
    return 1;
  }
  return 1;
}

I64 TyUnsigned(I64 t)
{
  if (t < 0) return 0;
  if (g_ty[t].kind != TY_INT) return 0;
  return g_ty[t].sign == 0;
}

/* the VM value code for a type */
I64 TyCode(I64 t)
{
  I64 sz;
  if (t < 0) return TC_I64;
  if (g_ty[t].kind == TY_FLT) return TC_F64;
  if (g_ty[t].kind == TY_PTR || g_ty[t].kind == TY_ARR) return TC_PTR;
  if (g_ty[t].kind != TY_INT) return TC_I64;
  sz = g_ty[t].size;
  if (sz == 1) { if (g_ty[t].sign) return TC_I8; return TC_U8; }
  if (sz == 2) { if (g_ty[t].sign) return TC_I16; return TC_U16; }
  if (sz == 4) { if (g_ty[t].sign) return TC_I32; return TC_U32; }
  return TC_I64;
}

I64 TyFieldIdx(I64 t, I64 name)
{
  I64 i;
  I64 f;
  if (t < 0) return -1;
  if (g_ty[t].kind != TY_REC) return -1;
  i = 0;
  while (i < g_ty[t].nfld) {
    f = g_ty[t].fld0 + i;
    if (StrEqAt(g_fld[f].name, name)) return f;
    i++;
  }
  return -1;
}

/* ------------------------------------------------------------- symbols */

#define SYM_BUCKETS 8192

U0 SymInit()
{
  /* Zeroed buckets mean empty here too; a symbol is stored as index+1, for the
   * same reason: no fill loop inside the VM. */
  g_symtab = CAlloc(sizeof(I64) * SYM_BUCKETS);
  g_symnext = CAlloc(sizeof(I64) * MAX_SYMS);
}

I64 SymBucket(I64 name, I64 nlen)
{
  I64 b;
  b = HashBytes(g_str + name, nlen) & (SYM_BUCKETS - 1);
  return b;
}

I64 SymNew(I64 kind, I64 name, I64 nlen)
{
  I64 s;
  I64 b;
  if (g_nsym >= MAX_SYMS) FatalMsg("too many symbols");
  s = g_nsym;
  g_nsym = g_nsym + 1;
  g_sym[s].kind = kind;
  g_sym[s].name = name;
  g_sym[s].nlen = nlen;
  g_sym[s].type = -1;
  g_sym[s].off = 0;
  g_sym[s].size = 0;
  g_sym[s].nparams = 0;
  g_sym[s].done = 0;
  b = SymBucket(name, nlen);
  g_symnext[s] = g_symtab[b];
  g_symtab[b] = s + 1;
  return s;
}

I64 SymFind(I64 name, I64 nlen)
{
  I64 s;
  s = g_symtab[SymBucket(name, nlen)];
  while (s != 0) {
    if (g_sym[s - 1].nlen == nlen && StrEqAt(g_sym[s - 1].name, name)) return s - 1;
    s = g_symnext[s - 1];
  }
  return -1;
}

/* ------------------------------------------------------------- emitters */

U0 Emit(I64 w)
{
  if (g_ncode >= MAX_CODE) FatalMsg("code overflow");
  g_code[g_ncode] = w;
  g_ncode = g_ncode + 1;
}

U0 Emit2(I64 op, I64 a)
{
  Emit(op);
  Emit(a);
}

U0 Emit3(I64 op, I64 a, I64 b)
{
  Emit(op);
  Emit(a);
  Emit(b);
}

/* Emit a jump and return its target word index, to patch later. */
I64 JumpAt(I64 op)
{
  I64 at;
  Emit(op);
  Emit(0);
  at = g_ncode - 1;
  return at;
}

U0 PatchAt(I64 at, I64 target)
{
  g_code[at] = target;
}

U0 PatchPush(I64 at)
{
  if (g_npatch >= MAX_PATCH) FatalMsg("too many pending jumps");
  g_patch[g_npatch] = at;
  g_npatch = g_npatch + 1;
}

/* break/continue fixups: emit a placeholder jump and remember where */
U0 BreakJump()
{
  if (g_nbfix >= MAX_PATCH) FatalMsg("too many breaks");
  Emit(OP_JMP);
  Emit(0);
  g_bfix[g_nbfix] = g_ncode - 1;
  g_nbfix = g_nbfix + 1;
}

U0 ContJump()
{
  if (g_ncfix >= MAX_PATCH) FatalMsg("too many continues");
  Emit(OP_JMP);
  Emit(0);
  g_cfix[g_ncfix] = g_ncode - 1;
  g_ncfix = g_ncfix + 1;
}

U0 PatchToList(I64 *list, I64 *pn, I64 mark, I64 target)
{
  while (*pn > mark) {
    *pn = *pn - 1;
    g_code[list[*pn]] = target;
  }
}

/* Patch every jump recorded since `mark` to point at `target`. Breakable
 * constructs nest LIFO, so a mark plus a stack is all this needs. */
U0 PatchFrom(I64 mark, I64 target)
{
  while (g_npatch > mark) {
    g_npatch = g_npatch - 1;
    g_code[g_patch[g_npatch]] = target;
  }
}

I64 MarkNow()
{
  return g_npatch;
}

/* --------------------------------------------------------------- data */

I64 DataReserve(I64 n, I64 align)
{
  I64 off;
  off = AlignUp(g_ndata, align);
  if (off + n > MAX_DATA) FatalMsg("data image overflow");
  g_ndata = off + n;
  return off;
}

U0 DataSet8(I64 off, I64 v)
{
  g_data[off + 0] = (U8)(v & 255);
  g_data[off + 1] = (U8)((v >> 8) & 255);
  g_data[off + 2] = (U8)((v >> 16) & 255);
  g_data[off + 3] = (U8)((v >> 24) & 255);
  g_data[off + 4] = (U8)((v >> 32) & 255);
  g_data[off + 5] = (U8)((v >> 40) & 255);
  g_data[off + 6] = (U8)((v >> 48) & 255);
  g_data[off + 7] = (U8)((v >> 56) & 255);
}

/* Copy a pool string (plus a NUL) into the image, interning by text. The
 * same literal is stored once, so the image is stable run to run. */
I64 LitData(I64 pooloff, I64 len)
{
  I64 i;
  I64 off;
  i = 0;
  while (i < g_nlit) {
    if (g_litp[i] == pooloff && g_litl[i] == len) return g_litd[i];
    i++;
  }
  off = AlignUp(g_ndata, 8);
  if (off + len + 1 > MAX_DATA) FatalMsg("data image overflow");
  for (i = 0; i < len; i++) g_data[off + i] = g_str[pooloff + i];
  g_data[off + len] = 0;
  g_ndata = off + len + 1;
  if (g_nlit >= MAX_LIT) FatalMsg("too many literals");
  g_litp[g_nlit] = pooloff;
  g_litl[g_nlit] = len;
  g_litd[g_nlit] = off;
  g_nlit = g_nlit + 1;
  return off;
}

/* ---------------------------------------------------------- allocation */

U0 Stage1Alloc()
{
  g_tok = MAlloc(sizeof(Tok) * MAX_TOK);
  g_ty = MAlloc(sizeof(Ty) * MAX_TYPES);
  g_fld = MAlloc(sizeof(Fld) * MAX_FLDS);
  g_sym = MAlloc(sizeof(Sym) * MAX_SYMS);
  g_mac = MAlloc(sizeof(Macro) * MAX_MACROS);
  g_code = MAlloc(8 * MAX_CODE);
  g_data = MAlloc(MAX_DATA);
  g_patch = MAlloc(8 * MAX_PATCH);
  g_bfix = MAlloc(8 * MAX_PATCH);
  g_cfix = MAlloc(8 * MAX_PATCH);
  g_nbfix = 0;
  g_ncfix = 0;
  g_litp = MAlloc(8 * MAX_LIT);
  g_litl = MAlloc(8 * MAX_LIT);
  g_litd = MAlloc(8 * MAX_LIT);
  g_callat = MAlloc(8 * MAX_CALLFIX);
  g_callsy = MAlloc(8 * MAX_CALLFIX);
  g_fconst = MAlloc(8 * MAX_FLT);
  g_lname = MAlloc(8 * MAX_LOCALS);
  g_lnlen = MAlloc(8 * MAX_LOCALS);
  g_ltype = MAlloc(8 * MAX_LOCALS);
  g_loff = MAlloc(8 * MAX_LOCALS);
  g_nty = 0;
  g_nfld = 0;
  g_nsym = 0;
  g_nmac = 0;
  g_ncode = 0;
  g_ndata = 0;
  g_npatch = 0;
  g_nlit = 0;
  g_ncall = 0;
  g_nfconst = 0;
  g_nloc = 0;
  g_frameoff = 0;
  g_errcount = 0;
  g_nty = 0;
  /* the string pool must exist before anything interns a name */
  StrInit();
  SymInit();
}

U0 TyInit()
{
  g_t_void = TyNew(TY_VOID, 8, 8, 1);
  g_t_i8 = TyNew(TY_INT, 1, 1, 1);
  g_t_u8 = TyNew(TY_INT, 1, 1, 0);
  g_t_i16 = TyNew(TY_INT, 2, 2, 1);
  g_t_u16 = TyNew(TY_INT, 2, 2, 0);
  g_t_i32 = TyNew(TY_INT, 4, 4, 1);
  g_t_u32 = TyNew(TY_INT, 4, 4, 0);
  g_t_i64 = TyNew(TY_INT, 8, 8, 1);
  g_t_u64 = TyNew(TY_INT, 8, 8, 0);
  g_t_f64 = TyNew(TY_FLT, 8, 8, 1);
  g_t_bool = TyNew(TY_INT, 1, 1, 0);
  g_t_char = TyNew(TY_INT, 1, 1, 1);
  g_t_pstr = TyPtr(g_t_u8);
}

#endif /* STAGE1_CORE_HC */
