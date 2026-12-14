/* stage1/cg.HC -- parser and code generator.
 *
 * The Unlicense (public domain). No TempleOS code.
 *
 * One pass: declarations and statements are parsed and emitted straight into
 * bytecode, with no AST. A value is one 8-byte stack cell; an F64 travels as
 * its IEEE bits, so there is a single value stack and the VM needs no separate
 * float stack.
 *
 * Frame layout of a guest function, offsets from fp:
 *     fp + 8*i      parameter i          (8 bytes each, whatever its type)
 *     fp + local    locals, then compiler scratch slots
 * Pointers to locals are guest offsets, so &x is a real address as far as the
 * guest program can tell.
 */

#ifndef STAGE1_CG_HC
#define STAGE1_CG_HC

#include "lex.HC"

/* ------------------------------------------------------- token helpers */

I64 CurKind()
{
  return g_tok[g_tpos].kind;
}

I64 CurIs(I64 punct)
{
  if (g_tok[g_tpos].kind != TK_P) return 0;
  return g_tok[g_tpos].val == punct;
}

I64 PeekIs(I64 punct)
{
  if (g_tok[g_tpos + 1].kind != TK_P) return 0;
  return g_tok[g_tpos + 1].val == punct;
}

U0 Advance()
{
  if (g_tok[g_tpos].kind != TK_EOF) g_tpos = g_tpos + 1;
}

U0 CgErr(U8 *msg)
{
  Print("stage1: line %d: %s\n", g_tok[g_tpos].line, msg);
  g_errcount = g_errcount + 1;
  if (g_errcount > 20) {
    Print("stage1: too many errors\n");
    Exit(1);
  }
}

U0 Expect(I64 punct, U8 *what)
{
  if (!CurIs(punct)) {
    Print("stage1: line %d: expected %s\n", g_tok[g_tpos].line, what);
    g_errcount = g_errcount + 1;
    if (g_errcount > 20) Exit(1);
    return;
  }
  Advance();
}

I64 CurName()
{
  return g_tok[g_tpos].off;
}

I64 IsKw(I64 kw)
{
  if (g_tok[g_tpos].kind != TK_ID) return 0;
  return g_tok[g_tpos].off == kw;
}

U0 SkipSemi()
{
  if (CurIs(P_SEMI)) Advance();
}

/* --------------------------------------------------------- type names */

I64 PrimType(I64 off)
{
  if (off == g_kw_u0 || off == g_kw_i0) return g_t_void;
  if (off == g_kw_u8) return g_t_u8;
  if (off == g_kw_i8) return g_t_i8;
  if (off == g_kw_u16) return g_t_u16;
  if (off == g_kw_i16) return g_t_i16;
  if (off == g_kw_u32) return g_t_u32;
  if (off == g_kw_i32) return g_t_i32;
  if (off == g_kw_u64) return g_t_u64;
  if (off == g_kw_i64) return g_t_i64;
  if (off == g_kw_f64) return g_t_f64;
  if (off == g_kw_bool) return g_t_bool;
  if (off == g_kw_char) return g_t_char;
  return -1;
}

I64 NamedType(I64 off)
{
  I64 t;
  I64 s;
  t = PrimType(off);
  if (t >= 0) return t;
  s = SymFind(off, StrLenAt(off));
  if (s < 0) return -1;
  if (g_sym[s].kind == SY_TYPE) return g_sym[s].type;
  return -1;
}

I64 IsTypeStart(I64 pos)
{
  I64 t;
  if (g_tok[pos].kind != TK_ID) return 0;
  if (g_tok[pos].off == g_kw_class) return 1;
  if (g_tok[pos].off == g_kw_struct) return 1;
  if (g_tok[pos].off == g_kw_union) return 1;
  t = NamedType(g_tok[pos].off);
  return t >= 0;
}

/* A declaration specifier: a type name and any `*` suffixes. No declarator. */
I64 DeclSpec()
{
  I64 t;
  if (IsKw(g_kw_class) || IsKw(g_kw_struct) || IsKw(g_kw_union)) Advance();
  if (CurKind() != TK_ID) {
    CgErr("expected a type");
    return g_t_i64;
  }
  t = NamedType(CurName());
  if (t < 0) {
    CgErr("unknown type");
    t = g_t_i64;
  }
  Advance();
  while (CurIs(P_STAR)) {
    Advance();
    t = TyPtr(t);
  }
  return t;
}

/* A full type for a cast or sizeof: specifier plus optional [] suffixes. */
I64 TypeName()
{
  I64 t;
  I64 n;
  t = DeclSpec();
  while (CurIs(P_LB)) {
    Advance();
    if (CurIs(P_RB)) {
      t = TyPtr(t);
    } else {
      n = ConstInt();
      t = TyArr(t, n);
    }
    Expect(P_RB, "']'");
  }
  return t;
}

/* -------------------------------------------------- constant expressions */

/* ConstBin is defined below: a forward call is fine, a prototype is not. */

I64 ConstPrim()
{
  I64 v;
  I64 s;
  if (CurIs(P_MINUS)) { Advance(); return -ConstPrim(); }
  if (CurIs(P_PLUS)) { Advance(); return ConstPrim(); }
  if (CurIs(P_TILDE)) { Advance(); return ~ConstPrim(); }
  if (CurIs(P_NOT)) { Advance(); return ConstPrim() == 0; }
  if (CurIs(P_LP)) {
    Advance();
    v = ConstBin(0);
    Expect(P_RP, "')'");
    return v;
  }
  if (CurKind() == TK_INT) { v = g_tok[g_tpos].val; Advance(); return v; }
  if (CurKind() == TK_CHAR) { v = g_tok[g_tpos].val; Advance(); return v; }
  if (CurKind() == TK_FLT) { v = (I64)g_fconst[g_tok[g_tpos].val]; Advance(); return v; }
  if (CurKind() == TK_ID) {
    if (CurName() == g_kw_sizeof) {
      Advance();
      if (CurIs(P_LP)) {
        Advance();
        s = TypeName();
        Expect(P_RP, "')'");
      } else {
        s = TypeName();
      }
      return TySize(s);
    }
    s = SymFind(CurName(), StrLenAt(CurName()));
    if (s >= 0 && g_sym[s].kind == SY_CONST) {
      v = g_sym[s].off;
      Advance();
      return v;
    }
    Advance();
    return 0;
  }
  Advance();
  return 0;
}

I64 BinPrec()
{
  if (CurIs(P_OROR)) return 1;
  if (CurIs(P_ANDAND)) return 2;
  if (CurIs(P_PIPE)) return 3;
  if (CurIs(P_CARET)) return 4;
  if (CurIs(P_AMP)) return 5;
  if (CurIs(P_EQ) || CurIs(P_NE)) return 6;
  if (CurIs(P_LT) || CurIs(P_LE) || CurIs(P_GT) || CurIs(P_GE)) return 7;
  if (CurIs(P_SHL) || CurIs(P_SHR)) return 8;
  if (CurIs(P_PLUS) || CurIs(P_MINUS)) return 9;
  if (CurIs(P_STAR) || CurIs(P_SLASH) || CurIs(P_PERCENT)) return 10;
  return 0;
}

I64 ConstBin(I64 minprec)
{
  I64 left;
  I64 op;
  I64 right;
  I64 prec;

  left = ConstPrim();
  while (1) {
    prec = BinPrec();
    if (prec == 0 || prec < minprec) return left;
    op = g_tok[g_tpos].val;
    Advance();
    right = ConstBin(prec + 1);
    if (op == P_PLUS) left = left + right;
    else if (op == P_MINUS) left = left - right;
    else if (op == P_STAR) left = left * right;
    else if (op == P_SLASH) { if (right != 0) left = left / right; }
    else if (op == P_PERCENT) { if (right != 0) left = left % right; }
    else if (op == P_SHL) left = left << right;
    else if (op == P_SHR) left = left >> right;
    else if (op == P_AMP) left = left & right;
    else if (op == P_PIPE) left = left | right;
    else if (op == P_CARET) left = left ^ right;
    else if (op == P_EQ) left = left == right;
    else if (op == P_NE) left = left != right;
    else if (op == P_LT) left = left < right;
    else if (op == P_LE) left = left <= right;
    else if (op == P_GT) left = left > right;
    else if (op == P_GE) left = left >= right;
    else if (op == P_ANDAND) left = (left != 0) && (right != 0);
    else if (op == P_OROR) left = (left != 0) || (right != 0);
  }
  return left;
}

I64 ConstInt()
{
  return ConstBin(0);
}

/* ------------------------------------------------------- load/store ops */

I64 LoadCode(I64 t)
{
  return TyCode(t);
}

/* Coerce the value on the stack to type t. */
U0 Conv(I64 t)
{
  I64 from;
  from = g_extype;
  if (t < 0) return;
  if (TyIsFlt(from) && !TyIsFlt(t)) Emit(OP_F2I);
  if (!TyIsFlt(from) && TyIsFlt(t)) Emit(OP_I2F);
  if (TyIsPtr(from) && TyIsPtr(t)) { g_extype = t; g_exaddr = 0; return; }
  if (g_ty[t].kind == TY_INT) {
    I64 sz;
    sz = g_ty[t].size;
    if (sz == 1) { if (g_ty[t].sign) Emit(OP_SX8); else Emit(OP_ZX8); }
    else if (sz == 2) { if (g_ty[t].sign) Emit(OP_SX16); else Emit(OP_ZX16); }
    else if (sz == 4) { if (g_ty[t].sign) Emit(OP_SX32); else Emit(OP_ZX32); }
  }
  g_extype = t;
  g_exaddr = 0;
}

/* An lvalue address becomes a value. An array does not load: its address is
 * its value, which is what makes `p->bytes[i]` and `arr + k` work. */
U0 Materialize()
{
  if (!g_exaddr) return;
  if (g_extype >= 0 && g_ty[g_extype].kind == TY_ARR) { g_exaddr = 0; return; }
  Emit(OP_LOAD);
  Emit(TyCode(g_extype));
  g_exaddr = 0;
}

/* ------------------------------------------------------------- locals */

I64 LocFind(I64 off)
{
  I64 i;
  i = g_nloc - 1;
  while (i >= 0) {
    if (StrEqAt(g_lname[i], off)) return i;
    i--;
  }
  return -1;
}

I64 FrameAlloc(I64 t)
{
  I64 off;
  if (TyAlign(t) > 1) g_frameoff = AlignUp(g_frameoff, TyAlign(t));
  off = g_frameoff;
  g_frameoff = g_frameoff + TySize(t);
  if (g_frameoff > 61440) CgErr("function frame too large");
  return off;
}

U0 LocAdd(I64 off, I64 t, I64 fo)
{
  if (g_nloc >= MAX_LOCALS) FatalMsg("too many locals");
  g_lname[g_nloc] = off;
  g_lnlen[g_nloc] = 0;
  g_ltype[g_nloc] = t;
  g_loff[g_nloc] = fo;
  g_nloc = g_nloc + 1;
}

/* --------------------------------------------------------- emit helpers */

U0 EmitPush(I64 v)
{
  Emit(OP_PUSH);
  Emit(v);
}

U0 EmitData(I64 toff)
{
  Emit(OP_PLIT);
  Emit(toff);
}

/* ------------------------------------------------------------ builtins */

I64 BuiltinId(I64 off)
{
  if (off == g_kw_MAlloc) return BI_MALLOC;
  if (off == g_kw_CAlloc) return BI_CALLOC;
  if (off == g_kw_Free) return BI_FREE;
  if (off == g_kw_MemCpy) return BI_MEMCPY;
  if (off == g_kw_MemSet) return BI_MEMSET;
  if (off == g_kw_StrLen) return BI_STRLEN;
  if (off == g_kw_StrCmp) return BI_STRCMP;
  if (off == g_kw_StrCpy) return BI_STRCPY;
  if (off == g_kw_StrNew) return BI_STRNEW;
  if (off == g_kw_StrPrint) return BI_STRPRINT;
  if (off == g_kw_MStrPrint) return BI_MSTRPRINT;
  if (off == g_kw_FileRead) return BI_FILEREAD;
  if (off == g_kw_FileWrite) return BI_FILEWRITE;
  if (off == g_kw_DirFile) return BI_DIRFILE;
  if (off == g_kw_Exit) return BI_EXIT;
  if (off == g_kw_Abs) return BI_ABS;
  if (off == g_kw_Sqrt) return BI_SQRT;
  if (off == g_kw_ToI64) return BI_TOI64;
  if (off == g_kw_ToF64) return BI_TOF64;
  if (off == g_kw_ToUpper) return BI_TOUPPER;
  if (off == g_kw_PutChars) return BI_PUTCHARS;
  if (off == g_kw_Print) return BI_PRINT;
  return -1;
}

I64 BuiltinRet(I64 id)
{
  if (id == BI_MALLOC || id == BI_CALLOC || id == BI_STRNEW) return g_t_pstr;
  if (id == BI_STRCPY || id == BI_STRPRINT || id == BI_MSTRPRINT) return g_t_pstr;
  if (id == BI_FILEREAD || id == BI_TOUPPER) return g_t_pstr;
  if (id == BI_SQRT || id == BI_TOF64) return g_t_f64;
  if (id == BI_FREE || id == BI_MEMCPY || id == BI_MEMSET) return g_t_void;
  if (id == BI_EXIT || id == BI_PUTCHARS || id == BI_PRINT) return g_t_void;
  return g_t_i64;
}

I64 KindOf(I64 t)
{
  if (TyIsFlt(t)) return VK_FLT;
  if (TyIsPtr(t)) return VK_STR;
  return VK_INT;
}

/* ------------------------------------------------------------ the call */

U0 EmitCall(I64 sym, I64 nargs)
{
  Emit(OP_CALL);
  Emit(0);
  Emit(nargs);
  Emit(0);
  if (g_ncall >= MAX_CALLFIX) FatalMsg("too many call sites");
  g_callat[g_ncall] = g_ncode - 3;
  g_callsy[g_ncall] = sym;
  g_ncall = g_ncall + 1;
}

/* ------------------------------------------------------- expression E */


/* argument list; the '(' is already consumed. Returns the count. */
I64 CgArgs()
{
  I64 n;
  n = 0;
  if (CurIs(P_RP)) { Advance(); return 0; }
  while (1) {
    ExprPrec(0);
    Materialize();
    n = n + 1;
    if (n > 16) CgErr("too many arguments");
    if (CurIs(P_COMMA)) { Advance(); continue; }
    Expect(P_RP, "')'");
    return n;
  }
}

/* A format-and-values print: the format is on the stack, then the values.
 * Kinds are recorded beside the opcode. */
I64 g_kinds[16];

U0 EmitPrint(I64 nargs)
{
  I64 i;
  Emit(OP_PVAL);
  Emit(nargs);
  for (i = 0; i < nargs; i++) Emit(g_kinds[i]);
}

/* Collect print arguments, recording each one's kind. */
I64 CgPrintArgs()
{
  I64 n;
  n = 0;
  while (CurIs(P_COMMA)) {
    Advance();
    ExprPrec(0);
    Materialize();
    g_kinds[n] = KindOf(g_extype);
    n = n + 1;
    if (n > 16) CgErr("too many print arguments");
  }
  return n;
}

/* A call expression. `name` is the callee's pool offset; '(' already eaten. */
U0 CgCall(I64 name)
{
  I64 id;
  I64 sym;
  I64 nargs;
  I64 i;

  id = BuiltinId(name);

  if (id == BI_PRINT) {
    if (CurIs(P_RP)) { Advance(); g_extype = g_t_void; g_exaddr = 0; return; }
    ExprPrec(0);
    Materialize();
    nargs = CgPrintArgs();
    Expect(P_RP, "')'");
    EmitPrint(nargs);
    g_extype = g_t_void;
    g_exaddr = 0;
    return;
  }
  if (id == BI_STRPRINT) {
    ExprPrec(0);
    Materialize();                 /* dst */
    if (CurIs(P_COMMA)) { Advance(); ExprPrec(0); Materialize(); }
    else CgErr("StrPrint needs a format");
    nargs = CgPrintArgs();
    Expect(P_RP, "')'");
    Emit(OP_BUILTIN);
    Emit(BI_STRPRINT);
    Emit(nargs);
    for (i = 0; i < nargs; i++) Emit(g_kinds[i]);
    g_extype = g_t_pstr;
    g_exaddr = 0;
    return;
  }
  if (id == BI_MSTRPRINT) {
    ExprPrec(0);
    Materialize();
    nargs = CgPrintArgs();
    Expect(P_RP, "')'");
    Emit(OP_BUILTIN);
    Emit(BI_MSTRPRINT);
    Emit(nargs);
    for (i = 0; i < nargs; i++) Emit(g_kinds[i]);
    g_extype = g_t_pstr;
    g_exaddr = 0;
    return;
  }
  if (id >= 0) {
    nargs = CgArgs();
    Emit(OP_BUILTIN);
    Emit(id);
    Emit(nargs);
    g_extype = BuiltinRet(id);
    g_exaddr = 0;
    return;
  }

  sym = SymFind(name, StrLenAt(name));
  if (sym < 0) {
    /* A call to a function defined later. Record the symbol now so the call
     * site can be patched once every definition is known; until then the
     * result is typed I64, and PatchCalls checks that assumption held. */
    sym = SymNew(SY_FUNC, name, StrLenAt(name));
    g_sym[sym].type = g_t_i64;
    g_sym[sym].done = 0;
  }
  nargs = CgArgs();
  EmitCall(sym, nargs);
  /* A call is always worth exactly one value, so a U0 callee reports I64 to
   * keep the caller's POP (or its absence) correct whatever its real return
   * type turns out to be. */
  if (g_sym[sym].type == g_t_void) g_extype = g_t_i64;
  else g_extype = g_sym[sym].type;
  g_exaddr = 0;
}

/* postfix ++/-- ; the address is on the stack */
U0 IncDec(I64 isdec, I64 ispre)
{
  I64 t;
  I64 step;
  t = g_extype;
  step = 1;
  if (TyIsPtr(t)) step = TyElem(t);
  Emit(OP_DUP);
  Emit(OP_LOAD);
  Emit(TyCode(t));
  if (isdec) {
    EmitPush(step);
    Emit(OP_SUB);
  } else {
    EmitPush(step);
    Emit(OP_ADD);
  }
  Emit(OP_STORE);
  Emit(TyCode(t));          /* leaves the new value */
  if (!ispre) {
    /* post: recompute old value from the new one */
    if (isdec) {
      EmitPush(step);
      Emit(OP_ADD);
    } else {
      EmitPush(step);
      Emit(OP_SUB);
    }
  }
  g_exaddr = 0;
}

U0 PostfixLoop()
{
  I64 base;
  I64 sz;
  I64 f;
  I64 t;

  while (1) {
    if (CurIs(P_LB)) {
      Advance();
      base = g_extype;
      Materialize();
      sz = TyElem(base);
      ExprPrec(0);
      Materialize();
      if (sz != 1) { EmitPush(sz); Emit(OP_MUL); }
      Emit(OP_ADD);
      if (TyIsPtr(base)) t = g_ty[base].base;
      else t = g_t_i64;
      g_extype = t;
      g_exaddr = 1;
      Expect(P_RB, "']'");
      continue;
    }
    if (CurIs(P_DOT) || CurIs(P_ARROW)) {
      I64 arrow;
      arrow = CurIs(P_ARROW);
      Advance();
      if (CurKind() != TK_ID) { CgErr("expected a field name"); return; }
      base = g_extype;
      if (arrow) {
        Materialize();
        if (!TyIsPtr(base)) CgErr("'->' needs a pointer");
        t = g_ty[base].base;
      } else {
        t = base;
      }
      f = TyFieldIdx(t, CurName());
      if (f < 0) {
        CgErr("no member of that type");
        Advance();
        g_extype = g_t_i64;
        g_exaddr = 0;
        return;
      }
      if (g_fld[f].off != 0) {
        EmitPush(g_fld[f].off);
        Emit(OP_ADD);
      }
      g_extype = g_fld[f].type;
      g_exaddr = 1;
      Advance();
      continue;
    }
    if (CurIs(P_INC) || CurIs(P_DEC)) {
      I64 isdec;
      isdec = CurIs(P_DEC);
      Advance();
      if (!g_exaddr) CgErr("++ needs a variable");
      IncDec(isdec, 0);
      continue;
    }
    return;
  }
}

U0 Unary()
{
  I64 t;
  I64 bits;
  I64 s;
  I64 off;
  F64 f;

  if (CurIs(P_MINUS)) {
    Advance();
    Unary();
    Materialize();
    if (TyIsFlt(g_extype)) Emit(OP_FNEG);
    else Emit(OP_NEG);
    return;
  }
  if (CurIs(P_PLUS)) { Advance(); Unary(); return; }
  if (CurIs(P_NOT)) {
    Advance();
    Unary();
    Materialize();
    Emit(OP_NOT);
    g_extype = g_t_i64;
    g_exaddr = 0;
    return;
  }
  if (CurIs(P_TILDE)) {
    Advance();
    Unary();
    Materialize();
    Emit(OP_NOT);
    Emit(OP_NEG);
    g_extype = g_t_i64;
    g_exaddr = 0;
    return;
  }
  if (CurIs(P_AMP)) {
    Advance();
    Unary();
    if (!g_exaddr) CgErr("'&' needs a variable");
    g_extype = TyPtr(g_extype);
    g_exaddr = 0;
    return;
  }
  if (CurIs(P_STAR)) {
    Advance();
    Unary();
    Materialize();
    if (TyIsPtr(g_extype)) {
      g_extype = g_ty[g_extype].base;
      g_exaddr = 1;
    } else {
      CgErr("'*' needs a pointer");
      g_extype = g_t_i64;
      g_exaddr = 0;
    }
    PostfixLoop();
    return;
  }
  if (CurIs(P_INC) || CurIs(P_DEC)) {
    I64 isdec;
    isdec = CurIs(P_DEC);
    Advance();
    Unary();
    if (!g_exaddr) CgErr("++ needs a variable");
    IncDec(isdec, 1);
    PostfixLoop();
    return;
  }

  /* cast, or a parenthesised expression */
  if (CurIs(P_LP) && IsTypeStart(g_tpos + 1)) {
    Advance();
    t = TypeName();
    Expect(P_RP, "')'");
    Unary();
    Materialize();
    Conv(t);
    PostfixLoop();
    return;
  }

  if (IsKw(g_kw_sizeof)) {
    Advance();
    if (CurIs(P_LP) && IsTypeStart(g_tpos + 1)) {
      Advance();
      t = TypeName();
      Expect(P_RP, "')'");
      EmitPush(TySize(t));
      g_extype = g_t_i64;
      g_exaddr = 0;
      PostfixLoop();
      return;
    }
    /* sizeof(x) and sizeof x: an object keeps its declared size, so an array
     * reports its whole extent rather than decaying to a pointer. */
    {
      I64 paren;
      I64 ppos;
      I64 nm;
      I64 tsz;
      paren = 0;
      ppos = g_tpos;
      if (CurIs(P_LP)) { paren = 1; ppos = g_tpos + 1; }
      if (g_tok[ppos].kind == TK_ID) {
        nm = g_tok[ppos].off;
        tsz = -1;
        s = LocFind(nm);
        if (s >= 0) tsz = TySize(g_ltype[s]);
        else {
          s = SymFind(nm, StrLenAt(nm));
          if (s >= 0 && g_sym[s].kind == SY_GLOBAL) tsz = TySize(g_sym[s].type);
        }
        if (tsz >= 0) {
          g_tpos = ppos + 1;
          if (paren) Expect(P_RP, "')'");
          EmitPush(tsz);
          g_extype = g_t_i64;
          g_exaddr = 0;
          PostfixLoop();
          return;
        }
      }
    }
    Unary();
    t = g_extype;
    Emit(OP_POP);
    EmitPush(TySize(t));
    g_extype = g_t_i64;
    g_exaddr = 0;
    PostfixLoop();
    return;
  }

  if (CurKind() == TK_INT) {
    EmitPush(g_tok[g_tpos].val);
    g_extype = g_t_i64;
    g_exaddr = 0;
    Advance();
  } else if (CurKind() == TK_CHAR) {
    EmitPush(g_tok[g_tpos].val);
    g_extype = g_t_i64;
    g_exaddr = 0;
    Advance();
  } else if (CurKind() == TK_FLT) {
    f = g_fconst[g_tok[g_tpos].val];
    bits = *(I64 *)&f;
    EmitPush(bits);
    g_extype = g_t_f64;
    g_exaddr = 0;
    Advance();
  } else if (CurKind() == TK_STR) {
    off = LitData(g_tok[g_tpos].off, g_tok[g_tpos].val);
    EmitData(off);
    g_extype = g_t_pstr;
    g_exaddr = 0;
    Advance();
  } else if (CurKind() == TK_ID) {
    if (PeekIs(P_LP)) {
      I64 nm;
      nm = CurName();
      Advance();
      Advance();
      CgCall(nm);
    } else {
      s = LocFind(CurName());
      if (s >= 0) {
        Emit(OP_LADDR);
        Emit(g_loff[s]);
        g_extype = g_ltype[s];
        g_exaddr = 1;
        if (g_ty[g_extype].kind == TY_ARR) {
          g_extype = TyPtr(g_ty[g_extype].base);
          g_exaddr = 0;
        }
        Advance();
      } else {
        s = SymFind(CurName(), StrLenAt(CurName()));
        if (s >= 0 && g_sym[s].kind == SY_GLOBAL) {
          Emit(OP_GADDR);
          Emit(g_sym[s].off);
          g_extype = g_sym[s].type;
          g_exaddr = 1;
          if (g_ty[g_extype].kind == TY_ARR) {
            g_extype = TyPtr(g_ty[g_extype].base);
            g_exaddr = 0;
          }
          Advance();
        } else if (s >= 0 && g_sym[s].kind == SY_CONST) {
          EmitPush(g_sym[s].off);
          g_extype = g_sym[s].type;
          g_exaddr = 0;
          Advance();
        } else {
          CgErr("undefined variable");
          EmitPush(0);
          g_extype = g_t_i64;
          g_exaddr = 0;
          Advance();
        }
      }
    }
  } else if (CurIs(P_LP)) {
    Advance();
    ExprPrec(0);
    Expect(P_RP, "')'");
  } else {
    CgErr("unexpected token in expression");
    EmitPush(0);
    g_extype = g_t_i64;
    g_exaddr = 0;
    Advance();
  }
  PostfixLoop();
}

/* ----------------------------------------------------- binary operators */

I64 ArithOp(I64 op, I64 lt)
{
  I64 uns;
  uns = TyUnsigned(lt);
  if (op == P_PLUS) return OP_ADD;
  if (op == P_MINUS) return OP_SUB;
  if (op == P_STAR) return OP_MUL;
  if (op == P_SLASH) { if (uns) return OP_DIVU; return OP_DIV; }
  if (op == P_PERCENT) return OP_MOD;
  if (op == P_SHL) return OP_SHL;
  if (op == P_SHR) return OP_SHR;
  if (op == P_AMP) return OP_AND;
  if (op == P_PIPE) return OP_OR;
  if (op == P_CARET) return OP_XOR;
  if (op == P_EQ) return OP_EQ;
  if (op == P_NE) return OP_NE;
  if (op == P_LT) { if (uns) return OP_LTU; return OP_LT; }
  if (op == P_LE) { if (uns) return OP_LEU; return OP_LE; }
  if (op == P_GT) { if (uns) return OP_GTU; return OP_GT; }
  if (op == P_GE) { if (uns) return OP_GEU; return OP_GE; }
  return OP_ADD;
}

I64 FloatOp(I64 op)
{
  if (op == P_PLUS) return OP_FADD;
  if (op == P_MINUS) return OP_FSUB;
  if (op == P_STAR) return OP_FMUL;
  if (op == P_SLASH) return OP_FDIV;
  if (op == P_EQ) return OP_FEQ;
  if (op == P_NE) return OP_FNE;
  if (op == P_LT) return OP_FLT;
  if (op == P_LE) return OP_FLE;
  if (op == P_GT) return OP_FGT;
  if (op == P_GE) return OP_FGE;
  return -1;
}

I64 IsCompare(I64 op)
{
  if (op == P_EQ || op == P_NE || op == P_LT || op == P_LE || op == P_GT || op == P_GE)
    return 1;
  return 0;
}

I64 IsAssignOp(I64 op)
{
  if (op == P_ASSIGN || op == P_PLUSEQ || op == P_MINUSEQ || op == P_STAREQ)
    return 1;
  if (op == P_SLASHEQ || op == P_PERCENTEQ) return 1;
  return 0;
}

/* right-hand side of an assignment; the address is already on the stack */
U0 AssignRest(I64 op, I64 t)
{
  I64 bin;
  Advance();
  if (op == P_ASSIGN) {
    ExprPrec(1);
    Materialize();
    Conv(t);
    Emit(OP_STORE);
    Emit(TyCode(t));
    g_extype = t;
    g_exaddr = 0;
    return;
  }
  bin = OP_ADD;
  if (op == P_MINUSEQ) bin = OP_SUB;
  if (op == P_STAREQ) bin = OP_MUL;
  if (op == P_SLASHEQ) bin = OP_DIV;
  if (op == P_PERCENTEQ) bin = OP_MOD;
  if (op == P_SLASHEQ && TyUnsigned(t)) bin = OP_DIVU;

  Emit(OP_DUP);
  Emit(OP_LOAD);
  Emit(TyCode(t));
  ExprPrec(1);
  Materialize();
  if (TyIsPtr(t)) {
    Conv(g_t_i64);
    EmitPush(TyElem(t));
    Emit(OP_MUL);
  } else {
    Conv(g_t_i64);
  }
  Emit(bin);
  Emit(OP_STORE);
  Emit(TyCode(t));
  g_extype = t;
  g_exaddr = 0;
}

I64 ExprPrec(I64 minprec)
{
  I64 lt;
  I64 rt;
  I64 op;
  I64 prec;
  I64 fop;
  I64 at;
  I64 jt;
  I64 l1;
  I64 l2;

  Unary();

  while (1) {
    if (minprec == 0 && g_exaddr && CurKind() == TK_P && IsAssignOp(g_tok[g_tpos].val)) {
      AssignRest(g_tok[g_tpos].val, g_extype);
      continue;
    }
    if (minprec == 0 && CurIs(P_QUESTION)) {
      Advance();
      Materialize();
      l1 = JumpAt(OP_JZ);
      ExprPrec(0);
      Materialize();
      lt = g_extype;
      l2 = JumpAt(OP_JMP);
      PatchAt(l1, g_ncode);
      Expect(P_COLON, "':'");
      ExprPrec(0);
      Materialize();
      PatchAt(l2, g_ncode);
      g_extype = lt;
      g_exaddr = 0;
      continue;
    }
    prec = BinPrec();
    if (prec == 0 || prec < minprec) return 1;
    if (g_tok[g_tpos].kind != TK_P) return 1;
    op = g_tok[g_tpos].val;

    if (op == P_ANDAND) {
      Advance();
      Materialize();
      l1 = JumpAt(OP_JZ);
      ExprPrec(prec + 1);
      Materialize();
      jt = JumpAt(OP_JZ);
      EmitPush(1);
      at = JumpAt(OP_JMP);
      PatchAt(l1, g_ncode);
      PatchAt(jt, g_ncode);
      EmitPush(0);
      PatchAt(at, g_ncode);
      g_extype = g_t_i64;
      g_exaddr = 0;
      continue;
    }
    if (op == P_OROR) {
      Advance();
      Materialize();
      l1 = JumpAt(OP_JNZ);
      ExprPrec(prec + 1);
      Materialize();
      jt = JumpAt(OP_JNZ);
      EmitPush(0);
      at = JumpAt(OP_JMP);
      PatchAt(l1, g_ncode);
      PatchAt(jt, g_ncode);
      EmitPush(1);
      PatchAt(at, g_ncode);
      g_extype = g_t_i64;
      g_exaddr = 0;
      continue;
    }

    Materialize();
    lt = g_extype;
    Advance();
    ExprPrec(prec + 1);
    Materialize();
    rt = g_extype;

    if (TyIsPtr(lt) || TyIsPtr(rt)) {
      if (op == P_PLUS || op == P_MINUS) {
        if (TyIsPtr(lt) && TyIsPtr(rt)) {
          Emit(OP_SUB);
          EmitPush(TyElem(lt));
          Emit(OP_DIV);
          g_extype = g_t_i64;
        } else if (TyIsPtr(lt)) {
          EmitPush(TyElem(lt));
          Emit(OP_MUL);
          if (op == P_PLUS) Emit(OP_ADD); else Emit(OP_SUB);
          g_extype = lt;
        } else {
          EmitPush(TyElem(rt));
          Emit(OP_MUL);
          if (op == P_PLUS) Emit(OP_ADD); else Emit(OP_SUB);
          g_extype = rt;
        }
        g_exaddr = 0;
        continue;
      }
      Emit(ArithOp(op, lt));
      g_extype = g_t_i64;
      g_exaddr = 0;
      continue;
    }

    if (TyIsFlt(lt) || TyIsFlt(rt)) {
      fop = FloatOp(op);
      if (fop < 0) { CgErr("operator needs integers"); fop = OP_ADD; }
      Emit(fop);
      if (IsCompare(op)) g_extype = g_t_i64;
      else g_extype = g_t_f64;
    } else {
      Emit(ArithOp(op, lt));
      if (IsCompare(op) || op == P_ANDAND || op == P_OROR) g_extype = g_t_i64;
      else g_extype = lt;
    }
    g_exaddr = 0;
  }
  return 1;
}

/* ======================================================= statements ==== */

#define FRAME_PARAM 128          /* 16 parameter slots, always present */
#define MAX_NEST    32
#define MAX_SW      16
#define MAX_CASE    256

I64 g_brk_stk[MAX_NEST];         /* breakable constructs: bfix marks */
I64 g_brk_depth;
I64 g_cnt_stk[MAX_NEST];         /* loops: cfix marks */
I64 g_loop_depth;

/* switch state, one frame per nesting level */
I64 g_sw_slot[MAX_SW];
I64 g_sw_base[MAX_SW];
I64 g_sw_n[MAX_SW];
I64 g_sw_def[MAX_SW];
I64 g_sw_val[MAX_SW * MAX_CASE];
I64 g_sw_pos[MAX_SW * MAX_CASE];
I64 g_sw_depth;

/* pending break/continue jumps */
U0 BrkPush(I64 at)
{
  if (g_nbfix >= MAX_PATCH) FatalMsg("too many breaks");
  g_bfix[g_nbfix] = at;
  g_nbfix = g_nbfix + 1;
}

U0 CntPush(I64 at)
{
  if (g_ncfix >= MAX_PATCH) FatalMsg("too many continues");
  g_cfix[g_ncfix] = at;
  g_ncfix = g_ncfix + 1;
}

U0 BrkPatch(I64 mark, I64 target)
{
  while (g_nbfix > mark) {
    g_nbfix = g_nbfix - 1;
    g_code[g_bfix[g_nbfix]] = target;
  }
}

U0 CntPatch(I64 mark, I64 target)
{
  while (g_ncfix > mark) {
    g_ncfix = g_ncfix - 1;
    g_code[g_cfix[g_ncfix]] = target;
  }
}


U0 CgBlock()
{
  Expect(P_LC, "'{'");
  while (!CurIs(P_RC) && CurKind() != TK_EOF) CgStmt();
  Expect(P_RC, "'}'");
}

U0 StmtIf()
{
  I64 l1;
  I64 l2;
  Advance();
  Expect(P_LP, "'('");
  ExprPrec(0);
  Materialize();
  Expect(P_RP, "')'");
  l1 = JumpAt(OP_JZ);
  CgStmt();
  if (IsKw(g_kw_else)) {
    Advance();
    l2 = JumpAt(OP_JMP);
    PatchAt(l1, g_ncode);
    CgStmt();
    PatchAt(l2, g_ncode);
  } else {
    PatchAt(l1, g_ncode);
  }
}

U0 StmtWhile()
{
  I64 top;
  I64 jz;
  I64 bmark;
  I64 cmark;

  Advance();
  top = g_ncode;
  Expect(P_LP, "'('");
  ExprPrec(0);
  Materialize();
  Expect(P_RP, "')'");
  jz = JumpAt(OP_JZ);

  bmark = g_nbfix;
  cmark = g_ncfix;
  g_brk_stk[g_brk_depth] = bmark;
  g_brk_depth = g_brk_depth + 1;
  g_cnt_stk[g_loop_depth] = cmark;
  g_loop_depth = g_loop_depth + 1;

  CgStmt();

  g_loop_depth = g_loop_depth - 1;
  g_brk_depth = g_brk_depth - 1;
  Emit(OP_JMP);
  Emit(top);
  PatchAt(jz, g_ncode);
  CntPatch(cmark, top);
  BrkPatch(bmark, g_ncode);
}

U0 StmtDo()
{
  I64 top;
  I64 cond;
  I64 bmark;
  I64 cmark;

  Advance();
  top = g_ncode;
  bmark = g_nbfix;
  cmark = g_ncfix;
  g_brk_stk[g_brk_depth] = bmark;
  g_brk_depth = g_brk_depth + 1;
  g_cnt_stk[g_loop_depth] = cmark;
  g_loop_depth = g_loop_depth + 1;

  CgStmt();

  g_loop_depth = g_loop_depth - 1;
  g_brk_depth = g_brk_depth - 1;

  cond = g_ncode;
  CntPatch(cmark, cond);

  if (!IsKw(g_kw_while)) CgErr("'do' needs 'while'");
  Advance();
  Expect(P_LP, "'('");
  ExprPrec(0);
  Materialize();
  Expect(P_RP, "')'");
  SkipSemi();
  Emit(OP_JNZ);
  Emit(top);
  BrkPatch(bmark, g_ncode);
}

U0 StmtFor()
{
  I64 cond;
  I64 step;
  I64 jz;
  I64 skip;
  I64 bmark;
  I64 cmark;
  I64 t;

  Advance();
  Expect(P_LP, "'('");
  if (CurIs(P_SEMI)) {
    Advance();
  } else if (IsTypeStart(g_tpos)) {
    t = DeclSpec();
    LocalDeclStmt(t);
  } else {
    ExprPrec(0);
    Materialize();
    Emit(OP_POP);
    Expect(P_SEMI, "';'");
  }

  cond = g_ncode;
  jz = -1;
  if (!CurIs(P_SEMI)) {
    ExprPrec(0);
    Materialize();
    jz = JumpAt(OP_JZ);
  }
  Expect(P_SEMI, "';'");

  /* The step sits before the body, with the first entry jumping over it, so
   * `continue` has a known target while the body is compiled. */
  skip = JumpAt(OP_JMP);
  step = g_ncode;
  if (!CurIs(P_RP)) {
    ExprPrec(0);
    Materialize();
    Emit(OP_POP);
  }
  Emit(OP_JMP);
  Emit(cond);
  PatchAt(skip, g_ncode);
  Expect(P_RP, "')'");

  bmark = g_nbfix;
  cmark = g_ncfix;
  g_brk_stk[g_brk_depth] = bmark;
  g_brk_depth = g_brk_depth + 1;
  g_cnt_stk[g_loop_depth] = cmark;
  g_loop_depth = g_loop_depth + 1;

  CgStmt();

  g_loop_depth = g_loop_depth - 1;
  g_brk_depth = g_brk_depth - 1;
  /* the body loops back to the step, not straight to the condition */
  Emit(OP_JMP);
  Emit(step);
  if (jz >= 0) PatchAt(jz, g_ncode);
  CntPatch(cmark, step);
  BrkPatch(bmark, g_ncode);
}

/* switch: the selector goes in a frame slot, and a dispatch chain at the end
 * compares it against each label, so fall-through is free. */
U0 StmtSwitch()
{
  I64 slot;
  I64 startjmp;
  I64 base;
  I64 n;
  I64 dflt;
  I64 endjmp;
  I64 bmark;
  I64 i;
  I64 k;

  Advance();
  Expect(P_LP, "'('");
  ExprPrec(0);
  Materialize();
  Expect(P_RP, "')'");

  if (g_sw_depth >= MAX_SW) FatalMsg("switch nested too deeply");
  slot = FrameAlloc(g_t_i64);
  Emit(OP_LADDR);
  Emit(slot);
  Emit(OP_SWAP);
  Emit(OP_STORE);
  Emit(TC_I64);
  Emit(OP_POP);

  startjmp = JumpAt(OP_JMP);
  base = g_sw_depth * MAX_CASE;
  g_sw_n[g_sw_depth] = 0;
  g_sw_def[g_sw_depth] = -1;
  g_sw_slot[g_sw_depth] = slot;
  g_sw_base[g_sw_depth] = base;

  bmark = g_nbfix;
  g_brk_stk[g_brk_depth] = bmark;
  g_brk_depth = g_brk_depth + 1;
  g_sw_depth = g_sw_depth + 1;

  Expect(P_LC, "'{'");
  while (!CurIs(P_RC) && CurKind() != TK_EOF) {
    if (IsKw(g_kw_case)) {
      Advance();
      i = ConstInt();
      Expect(P_COLON, "':'");
      k = g_sw_depth - 1;
      if (g_sw_n[k] >= MAX_CASE) FatalMsg("too many case labels");
      g_sw_val[base + g_sw_n[k]] = i;
      g_sw_pos[base + g_sw_n[k]] = g_ncode;
      g_sw_n[k] = g_sw_n[k] + 1;
      continue;
    }
    if (IsKw(g_kw_dft)) {
      Advance();
      Expect(P_COLON, "':'");
      g_sw_def[g_sw_depth - 1] = g_ncode;
      continue;
    }
    CgStmt();
  }
  Expect(P_RC, "'}'");

  g_sw_depth = g_sw_depth - 1;
  g_brk_depth = g_brk_depth - 1;
  i = g_sw_depth;
  n = g_sw_n[i];
  dflt = g_sw_def[i];

  endjmp = JumpAt(OP_JMP);
  PatchAt(startjmp, g_ncode);
  k = 0;
  while (k < n) {
    Emit(OP_LADDR);
    Emit(g_sw_slot[i]);
    Emit(OP_LOAD);
    Emit(TC_I64);
    EmitPush(g_sw_val[base + k]);
    Emit(OP_EQ);
    Emit(OP_JNZ);
    Emit(g_sw_pos[base + k]);
    k = k + 1;
  }
  if (dflt >= 0) {
    Emit(OP_JMP);
    Emit(dflt);
  } else {
    PatchAt(endjmp, g_ncode);
  }
  BrkPatch(bmark, g_ncode);
  if (dflt >= 0) PatchAt(endjmp, g_ncode);
}

/* ---------------------------------------------------------- declarations */

I64 g_dummy_keep;

U0 DeclLocalOne(I64 t)
{
  I64 name;
  I64 fo;
  I64 cnt;
  I64 et;
  I64 idx;
  I64 step;

  name = CurName();
  Advance();
  while (CurIs(P_LB)) {
    Advance();
    if (CurIs(P_RB)) {
      Advance();
      CgErr("local arrays need a size");
    } else {
      cnt = ConstInt();
      Expect(P_RB, "']'");
      t = TyArr(t, cnt);
    }
  }
  fo = FrameAlloc(t);
  LocAdd(name, t, fo);

  if (CurIs(P_ASSIGN)) {
    Advance();
    if (CurIs(P_LC)) {
      /* a brace initialiser: element by element into the fresh slot */
      et = t;
      cnt = 1;
      step = TySize(t);
      if (g_ty[t].kind == TY_ARR) {
        et = g_ty[t].base;
        cnt = g_ty[t].nelem;
        step = TySize(et);
      }
      Expect(P_LC, "'{'");
      idx = 0;
      while (!CurIs(P_RC) && CurKind() != TK_EOF) {
        if (idx < cnt && !CurIs(P_LC)) {
          ExprPrec(1);
          Materialize();
          Conv(et);
          Emit(OP_LADDR);
          Emit(fo + idx * step);
          Emit(OP_SWAP);
          Emit(OP_STORE);
          Emit(TyCode(et));
          Emit(OP_POP);
        } else {
          CgErr("nested or excess initialiser");
          while (!CurIs(P_RC) && !CurIs(P_COMMA) && CurKind() != TK_EOF) Advance();
        }
        idx = idx + 1;
        if (CurIs(P_COMMA)) Advance(); else break;
      }
      Expect(P_RC, "'}'");
    } else {
      ExprPrec(1);
      Materialize();
      Conv(t);
      Emit(OP_LADDR);
      Emit(fo);
      Emit(OP_SWAP);
      Emit(OP_STORE);
      Emit(TyCode(t));
      Emit(OP_POP);
    }
  }
}

U0 LocalDeclStmt(I64 t)
{
  while (1) {
    DeclLocalOne(t);
    if (CurIs(P_COMMA)) { Advance(); continue; }
    break;
  }
  Expect(P_SEMI, "';'");
}

U0 CgStmt()
{
  I64 t;
  I64 nargs;
  I64 at;

  if (CurIs(P_SEMI)) { Advance(); return; }
  if (CurIs(P_LC)) { CgBlock(); return; }

  if (IsKw(g_kw_if)) { StmtIf(); return; }
  if (IsKw(g_kw_while)) { StmtWhile(); return; }
  if (IsKw(g_kw_do)) { StmtDo(); return; }
  if (IsKw(g_kw_for)) { StmtFor(); return; }
  if (IsKw(g_kw_switch)) { StmtSwitch(); return; }

  if (IsKw(g_kw_break)) {
    Advance();
    SkipSemi();
    if (g_brk_depth < 1) { CgErr("'break' outside a loop or switch"); return; }
    Emit(OP_JMP);
    Emit(0);
    BrkPush(g_ncode - 1);
    return;
  }
  if (IsKw(g_kw_continue)) {
    Advance();
    SkipSemi();
    if (g_loop_depth < 1) { CgErr("'continue' outside a loop"); return; }
    Emit(OP_JMP);
    Emit(0);
    CntPush(g_ncode - 1);
    return;
  }
  if (IsKw(g_kw_return)) {
    Advance();
    if (g_curret == g_t_void) {
      /* A U0 function still leaves one value: its caller was compiled before
       * the return type could be known, so every call is uniformly worth one
       * stack slot. */
      if (!CurIs(P_SEMI)) { ExprPrec(0); Materialize(); Emit(OP_POP); }
      SkipSemi();
      EmitPush(0);
      Emit(OP_RET);
      return;
    }
    if (!CurIs(P_SEMI)) {
      ExprPrec(0);
      Materialize();
    } else {
      EmitPush(0);
    }
    SkipSemi();
    Emit(OP_RET);
    return;
  }

  if (IsTypeStart(g_tpos)) {
    t = DeclSpec();
    if (CurKind() != TK_ID) { CgErr("expected a name"); return; }
    LocalDeclStmt(t);
    return;
  }

  /* the implicit print statement: a bare string, then its arguments */
  if (CurKind() == TK_STR && (PeekIs(P_COMMA) || PeekIs(P_SEMI))) {
    EmitData(LitData(g_tok[g_tpos].off, g_tok[g_tpos].val));
    Advance();
    nargs = CgPrintArgs();
    SkipSemi();
    EmitPrint(nargs);
    return;
  }

  ExprPrec(0);
  Materialize();
  if (g_extype != g_t_void) {
    /* an expression statement keeps nothing */
    at = 0;
    Emit(OP_POP);
  }
  SkipSemi();
}

/* ==================================================== top-level parse === */

/* A record body: fields laid out with C alignment; a union aliases at 0. */
U0 CgRecord(I64 t)
{
  I64 off;
  I64 mx;
  I64 al;
  I64 ft;
  I64 name;
  I64 cnt;
  I64 f;
  I64 first;
  I64 n;

  first = g_nfld;
  off = 0;
  mx = 0;
  al = 1;
  n = 0;

  Advance();                            /* 'class' / 'struct' / 'union' */
  if (CurKind() != TK_ID) { CgErr("expected a type name"); return; }
  name = CurName();
  Advance();
  if (CurIs(P_LC)) Advance();
  else CgErr("expected '{' in a record body");

  while (!CurIs(P_RC) && CurKind() != TK_EOF) {
    ft = DeclSpec();
    while (!CurIs(P_SEMI) && CurKind() != TK_EOF) {
      if (CurKind() != TK_ID) { CgErr("expected a field name"); break; }
      f = ft;
      {
        I64 fname;
        fname = CurName();
        Advance();
        while (CurIs(P_LB)) {
          Advance();
          cnt = ConstInt();
          Expect(P_RB, "']'");
          f = TyArr(f, cnt);
        }
        if (g_nfld >= MAX_FLDS) FatalMsg("too many fields");
        if (g_ty[t].isun) {
          g_fld[g_nfld].off = 0;
        } else {
          off = AlignUp(off, TyAlign(f));
          g_fld[g_nfld].off = off;
          off = off + TySize(f);
        }
        if (TySize(f) > mx) mx = TySize(f);
        if (TyAlign(f) > al) al = TyAlign(f);
        g_fld[g_nfld].name = fname;
        g_fld[g_nfld].nlen = 0;
        g_fld[g_nfld].type = f;
        g_nfld = g_nfld + 1;
        n = n + 1;
      }
      if (CurIs(P_COMMA)) { Advance(); continue; }
      break;
    }
    Expect(P_SEMI, "';'");
  }
  Expect(P_RC, "'}'");
  SkipSemi();

  if (g_ty[t].isun) {
    g_ty[t].size = AlignUp(mx, al);
  } else {
    g_ty[t].size = AlignUp(off, al);
  }
  g_ty[t].align = al;
  g_ty[t].fld0 = first;
  g_ty[t].nfld = n;
}

/* A global with a constant initialiser, written straight into the image. */
U0 GlobalInit(I64 t, I64 off)
{
  I64 et;
  I64 cnt;
  I64 step;
  I64 idx;
  I64 v;
  I64 stroff;

  if (CurIs(P_ASSIGN)) {
    Advance();
    if (CurIs(P_LC)) {
      et = t;
      cnt = 1;
      step = TySize(t);
      if (g_ty[t].kind == TY_ARR) {
        et = g_ty[t].base;
        cnt = g_ty[t].nelem;
        step = TySize(et);
      }
      Advance();
      idx = 0;
      while (!CurIs(P_RC) && CurKind() != TK_EOF) {
        if (idx < cnt) {
          v = ConstInt();
          DataWrite(off + idx * step, et, v);
        } else {
          ConstInt();
        }
        idx = idx + 1;
        if (CurIs(P_COMMA)) Advance(); else break;
      }
      Expect(P_RC, "'}'");
      return;
    }
    if (CurKind() == TK_STR) {
      stroff = LitData(g_tok[g_tpos].off, g_tok[g_tpos].val);
      Advance();
      DataSet8(off, stroff);
      return;
    }
    v = ConstInt();
    DataWrite(off, t, v);
  }
}

/* Write one scalar of type t into the image at `off`. */
U0 DataWrite(I64 off, I64 t, I64 v)
{
  I64 sz;
  sz = TySize(t);
  if (sz == 1) g_data[off] = (U8)(v & 255);
  else if (sz == 2) {
    g_data[off] = (U8)(v & 255);
    g_data[off + 1] = (U8)((v >> 8) & 255);
  } else if (sz == 4) {
    g_data[off] = (U8)(v & 255);
    g_data[off + 1] = (U8)((v >> 8) & 255);
    g_data[off + 2] = (U8)((v >> 16) & 255);
    g_data[off + 3] = (U8)((v >> 24) & 255);
  } else {
    DataSet8(off, v);
  }
}

/* A function definition. `ret` and `sym` are already known. */
U0 CgFunc(I64 ret, I64 sym)
{
  I64 nparams;
  I64 i;
  I64 t;
  I64 name;
  I64 marker;

  g_nloc = 0;
  g_frameoff = FRAME_PARAM;
  g_brk_depth = 0;
  g_loop_depth = 0;
  g_sw_depth = 0;
  g_curret = ret;
  g_curfunc = sym;
  nparams = 0;

  Advance();                            /* '(' */
  while (!CurIs(P_RP) && CurKind() != TK_EOF) {
    if (CurKind() == TK_ID && CurName() != 0 && StrEqStr(CurName(), StrLenAt(CurName()), "void")) { Advance(); break; }
    t = DeclSpec();
    if (CurKind() != TK_ID) { CgErr("expected a parameter name"); break; }
    name = CurName();
    Advance();
    /* a parameter slot is 8 bytes, at fp + 8*index */
    LocAdd(name, t, nparams * 8);
    nparams = nparams + 1;
    if (nparams > 16) { CgErr("too many parameters"); break; }
    if (CurIs(P_COMMA)) { Advance(); continue; }
    break;
  }
  Expect(P_RP, "')'");

  marker = g_ncode;
  g_sym[sym].off = marker;
  g_sym[sym].nparams = nparams;

  CgBlock();

  /* Every function leaves exactly one value on the stack. A U0 function
   * leaves a dummy 0, because its callers were compiled before its return
   * type was known and uniformly expect one slot. */
  EmitPush(0);
  Emit(OP_RET);

  g_sym[sym].size = g_frameoff;
  g_sym[sym].done = 1;
  g_sym[sym].type = ret;
}

/* The whole translation unit. */
U0 CgTop()
{
  I64 t;
  I64 name;
  I64 sym;
  I64 off;
  I64 base;
  I64 q;

  g_tpos = 0;
  base = g_nty;

  /* HolyC's three standard constants, as ordinary integer symbols. */
  {
    I64 s;
    s = SymNew(SY_CONST, StrInternZ("TRUE"), 4);
    g_sym[s].type = g_t_i64;
    g_sym[s].off = 1;
    s = SymNew(SY_CONST, StrInternZ("FALSE"), 5);
    g_sym[s].type = g_t_i64;
    g_sym[s].off = 0;
    s = SymNew(SY_CONST, StrInternZ("NULL"), 4);
    g_sym[s].type = g_t_i64;
    g_sym[s].off = 0;
  }

  while (CurKind() != TK_EOF) {
    if (IsKw(g_kw_class) || IsKw(g_kw_struct) || IsKw(g_kw_union)) {
      I64 isun;
      isun = 0;
      if (IsKw(g_kw_union)) isun = 1;
      Advance();
      if (CurKind() != TK_ID) { CgErr("expected a type name"); Advance(); continue; }
      name = CurName();
      t = TyNew(TY_REC, 0, 1, 0);
      g_ty[t].isun = isun;
      sym = SymNew(SY_TYPE, name, StrLenAt(name));
      g_sym[sym].type = t;
      /* rewind so CgRecord sees the keyword again */
      g_tpos = g_tpos - 1;
      CgRecord(t);
      continue;
    }

    if (!IsTypeStart(g_tpos)) {
      CgErr("expected a declaration");
      Advance();
      continue;
    }
    t = DeclSpec();
    if (CurKind() != TK_ID) { CgErr("expected a name"); Advance(); continue; }
    name = CurName();
    Advance();

    if (CurIs(P_LP)) {
      /* a function definition */
      sym = SymFind(name, StrLenAt(name));
      if (sym < 0) sym = SymNew(SY_FUNC, name, StrLenAt(name));
      g_sym[sym].kind = SY_FUNC;
      CgFunc(t, sym);
      continue;
    }

    /* a global: `T name[..] = init, ...;` */
    while (1) {
      I64 gt;
      I64 gname;
      gt = t;
      gname = name;
      while (CurIs(P_LB)) {
        Advance();
        if (CurIs(P_RB)) {
          Advance();
          CgErr("global arrays need a size");
        } else {
          q = ConstInt();
          Expect(P_RB, "']'");
          gt = TyArr(gt, q);
        }
      }
      off = AlignUp(g_ndata, TyAlign(gt));
      g_ndata = off + TySize(gt);
      if (g_ndata > MAX_DATA) FatalMsg("data image overflow");
      sym = SymFind(gname, StrLenAt(gname));
      if (sym < 0) sym = SymNew(SY_GLOBAL, gname, StrLenAt(gname));
      g_sym[sym].kind = SY_GLOBAL;
      g_sym[sym].type = gt;
      g_sym[sym].off = off;
      g_sym[sym].size = TySize(gt);
      GlobalInit(gt, off);
      if (CurIs(P_COMMA)) {
        Advance();
        if (CurKind() != TK_ID) { CgErr("expected a name"); break; }
        name = CurName();
        Advance();
        continue;
      }
      break;
    }
    Expect(P_SEMI, "';'");
  }
  if (base < 0) base = 0;
}

/* Patch every CALL once all functions have an entry point and a frame size. */
U0 PatchCalls()
{
  I64 i;
  I64 sym;
  i = 0;
  while (i < g_ncall) {
    sym = g_callsy[i];
    if (!g_sym[sym].done) {
      Print("stage1: function '%s' is called but never defined\n", g_str + g_sym[sym].name);
      g_errcount = g_errcount + 1;
    } else {
      g_code[g_callat[i]] = g_sym[sym].off;
      /* frame bytes, not words: the VM reserves this many bytes per call */
      g_code[g_callat[i] + 2] = AlignUp(g_sym[sym].size, 16);
    }
    i = i + 1;
  }
}

#endif /* STAGE1_CG_HC */
