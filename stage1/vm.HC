/* stage1/vm.HC -- the bytecode container and the virtual machine.
 *
 * The Unlicense (public domain). No TempleOS code.
 *
 * .hcb layout, all little-endian, no padding:
 *     "HCB1"                 magic
 *     I64 entry              code index of Main (0 if absent)
 *     I64 ncode              number of code words
 *     I64 ndata              bytes of the data image
 *     I64 code[ncode]
 *     U8  data[ndata]
 *
 * Nothing in it is a host address, so a .hcb written on Windows runs on Linux
 * and two runs of the same source produce identical bytes.
 *
 * The VM keeps all guest state in one host block: guest address 0 is NULL, the
 * data image sits just above it, then the heap, then the call stack. A guest
 * pointer is therefore an offset into that block, which makes `&x`, `p[i]` and
 * a .hcb's own data image behave exactly as they do under `hcc interp`.
 */

#ifndef STAGE1_VM_HC
#define STAGE1_VM_HC

#include "cg.HC"

#define GUEST_NULL   0
#define GUEST_DATA   8
#define GUEST_SIZE   (96 << 20)

U8  *g_mem;              /* the whole guest address space */
I64  g_stackbase;
I64  g_heap;
I64  g_heapend;
I64  g_stackend;

/* frame stack (host memory: bookkeeping only, never a guest pointer) */
I64 *g_fret;
I64 *g_ffp;
I64 *g_fsp;
I64 *g_fvsp;            /* value-stack depth at entry, to check balance */
I64  g_nframe;

/* machine registers */
I64  g_pc;
I64  g_fp;
I64  g_spg;
I64 *g_vs;
I64  g_vsp;

U0 VmFail(U8 *msg)
{
  Print("stage1: vm: %s\n", msg);
  Exit(1);
}

/* ------------------------------------------------------------ allocation */

U0 VmMemInit(I64 ndata)
{
  g_mem = MAlloc(GUEST_SIZE);
  MemSet(g_mem, 0, GUEST_SIZE);
  /* Heap grows up from just past the data image; the stack grows down from
   * the top. They meet in the middle, and each allocation is checked. */
  g_stackbase = 8 + AlignUp(ndata, 16) + 64;
  g_heap = g_stackbase;
  g_heapend = GUEST_SIZE / 2;
  g_stackend = GUEST_SIZE - 64;
  g_fret = MAlloc(8 * 65536);
  g_ffp = MAlloc(8 * 65536);
  g_fsp = MAlloc(8 * 65536);
  g_fvsp = MAlloc(8 * 65536);
  g_nframe = 0;
}

I64 GuestAlloc(I64 n)
{
  I64 a;
  if (n <= 0) n = 1;
  g_heap = AlignUp(g_heap, 8);
  if (g_heap + n > g_heapend) VmFail("out of guest heap");
  a = g_heap;
  g_heap = g_heap + n;
  return a;
}

U0 VmFailAddr(U8 *msg, I64 addr)
{
  Print("stage1: vm: %s (addr=%d pc=%d fp=%d sp=%d frame=%d)\n",
        msg, addr, g_pc, g_fp, g_spg, g_nframe);
  Exit(1);
}

/* ------------------------------------------------------------- typed access */

I64 MemLoad(I64 addr, I64 tcode)
{
  U8 *p;
  I64 v;
  if (addr <= 0 || addr + 8 >= GUEST_SIZE) VmFailAddr("bad pointer read", addr);
  p = g_mem + addr;
  if (tcode == TC_U8) return (I64)p[0];
  if (tcode == TC_I8) return (I64)(I8)p[0];
  if (tcode == TC_U16) return (I64)(U16)(p[0] | (p[1] << 8));
  if (tcode == TC_I16) return (I64)(I16)(U16)(p[0] | (p[1] << 8));
  if (tcode == TC_U32) return (I64)(U32)(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
  if (tcode == TC_I32) return (I64)(I32)(U32)(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
  v = 0;
  v = (I64)(U64)(p[0]) + ((I64)(U64)(p[1]) << 8) + ((I64)(U64)(p[2]) << 16) +
      ((I64)(U64)(p[3]) << 24) + ((I64)(U64)(p[4]) << 32) + ((I64)(U64)(p[5]) << 40) +
      ((I64)(U64)(p[6]) << 48) + ((I64)(U64)(p[7]) << 56);
  return v;
}

U0 MemStore(I64 addr, I64 tcode, I64 v)
{
  U8 *p;
  if (addr <= 0 || addr + 8 >= GUEST_SIZE) VmFailAddr("bad pointer write", addr);
  p = g_mem + addr;
  if (tcode == TC_U8 || tcode == TC_I8) { p[0] = (U8)(v & 255); return; }
  if (tcode == TC_U16 || tcode == TC_I16) {
    p[0] = (U8)(v & 255); p[1] = (U8)((v >> 8) & 255); return;
  }
  if (tcode == TC_U32 || tcode == TC_I32) {
    p[0] = (U8)(v & 255); p[1] = (U8)((v >> 8) & 255);
    p[2] = (U8)((v >> 16) & 255); p[3] = (U8)((v >> 24) & 255); return;
  }
  p[0] = (U8)(v & 255); p[1] = (U8)((v >> 8) & 255);
  p[2] = (U8)((v >> 16) & 255); p[3] = (U8)((v >> 24) & 255);
  p[4] = (U8)((v >> 32) & 255); p[5] = (U8)((v >> 40) & 255);
  p[6] = (U8)((v >> 48) & 255); p[7] = (U8)((v >> 56) & 255);
}

/* ------------------------------------------------------------- formatting */

/* Format one value against a whole conversion ("%08x") into `b`. */
U0 FmtOne(Buf *b, U8 *spec, I64 kind, I64 raw)
{
  U8 tmp[1024];
  U8 *sp;
  I64 addr;

  if (kind == VK_STR) {
    addr = raw;
    if (addr == 0) {
      BufStr(b, "(null)");
      return;
    }
    sp = g_mem + addr;
    StrPrint(tmp, spec, sp);
    BufStr(b, tmp);
    return;
  }
  if (kind == VK_FLT) {
    sp = (U8 *)&raw;
    StrPrint(tmp, spec, *(F64 *)sp);
    BufStr(b, tmp);
    return;
  }
  StrPrint(tmp, spec, raw);
  BufStr(b, tmp);
}

/* Render `fmt` (a guest address) with n values. */
U0 VmFormat(Buf *b, I64 fmtg, I64 *args, I64 *kinds, I64 n)
{
  U8 *f;
  I64 i;
  I64 ai;
  I64 st;
  I64 j;
  U8 spec[48];

  f = g_mem + fmtg;
  i = 0;
  ai = 0;
  while (f[i]) {
    if (f[i] != '%') { BufChar(b, f[i]); i++; continue; }
    if (f[i + 1] == '%') { BufChar(b, '%'); i = i + 2; continue; }
    st = i;
    i++;
    j = 0;
    while (f[i] && (f[i] == '-' || f[i] == '+' || f[i] == ' ' || f[i] == '#' ||
                    f[i] == '0' || f[i] == '.' || (f[i] >= '1' && f[i] <= '9'))) {
      i++;
    }
    if (!f[i]) break;
    i++;                                   /* the conversion character */
    j = i - st;
    if (j > 44) j = 44;
    {
      I64 k;
      for (k = 0; k < j; k++) spec[k] = f[st + k];
      spec[j] = 0;
    }
    if (ai < n) {
      FmtOne(b, spec, kinds[ai], args[ai]);
    } else {
      FmtOne(b, spec, VK_INT, 0);
    }
    ai = ai + 1;
  }
}

/* --------------------------------------------------------------- print */
I64 g_pargs[32];
I64 g_pkinds[32];
I64 g_pgt[64];

/* OP_PVAL: format at stack[n] and n values above it. Kinds follow the opcode
 * in the code stream, at *pc. */
U0 VmPrint(I64 n)
{
  I64 i;
  I64 fmtg;
  Buf b;
  I64 base;

  base = g_vsp - n - 1;
  fmtg = g_vs[base];
  for (i = 0; i < n; i++) {
    g_pargs[i] = g_vs[base + 1 + i];
    g_pkinds[i] = g_code[g_pc];
    g_pc = g_pc + 1;
  }
  BufInit(&b, 128);
  VmFormat(&b, fmtg, g_pargs, g_pkinds, n);
  PutChars(b.p);
  Free(b.p);
  g_vsp = base;
}

/* --------------------------------------------------------------- builtins */

/* Copy formatted text for StrPrint/MStrPrint into a fresh host Buf. */
U0 VmStrPrintInto(Buf *b, I64 fmtg, I64 n, I64 kindbase)
{
  BufInit(b, 128);
  VmFormat(b, fmtg, g_pargs, g_pkinds, n);
  if (kindbase >= 0) { if (kindbase < 0) kindbase = 0; }
}

U0 VmBuiltin(I64 id, I64 nargs)
{
  I64 base;
  I64 a;
  I64 b;
  I64 c;
  I64 i;
  Buf buf;
  I64 dst;

  base = g_vsp - nargs;
  if (base < 0) VmFail("stack underflow in a builtin");

  if (id == BI_MALLOC) {
    a = g_vs[base];
    g_vsp = base;
    g_vs[g_vsp] = GuestAlloc(a);
    g_vsp = g_vsp + 1;
    return;
  }
  if (id == BI_CALLOC) {
    a = g_vs[base];
    g_vsp = base;
    b = GuestAlloc(a);
    MemSet(g_mem + b, 0, a);
    g_vs[g_vsp] = b;
    g_vsp = g_vsp + 1;
    return;
  }
  /* The void builtins must leave nothing on the value stack: the code
   * generator types them U0 and therefore emits no POP after the call. Pushing
   * a placeholder here would leak one slot per call and eventually corrupt
   * the operand slots. */
  if (id == BI_FREE) {
    g_vsp = base;
    return;
  }
  if (id == BI_MEMCPY) {
    MemCpy(g_mem + g_vs[base], g_mem + g_vs[base + 1], g_vs[base + 2]);
    g_vsp = base;
    return;
  }
  if (id == BI_MEMSET) {
    MemSet(g_mem + g_vs[base], g_vs[base + 1], g_vs[base + 2]);
    g_vsp = base;
    return;
  }
  if (id == BI_STRLEN) {
    a = g_vs[base];
    g_vsp = base;
    g_vs[g_vsp] = StrLen(g_mem + a);
    g_vsp = g_vsp + 1;
    return;
  }
  if (id == BI_STRCMP) {
    a = g_vs[base];
    b = g_vs[base + 1];
    g_vsp = base;
    g_vs[g_vsp] = StrCmp(g_mem + a, g_mem + b);
    g_vsp = g_vsp + 1;
    return;
  }
  if (id == BI_STRCPY) {
    a = g_vs[base];
    b = g_vs[base + 1];
    StrCpy(g_mem + a, g_mem + b);
    g_vsp = base;
    g_vs[g_vsp] = a;
    g_vsp = g_vsp + 1;
    return;
  }
  if (id == BI_STRNEW) {
    a = g_vs[base];
    dst = GuestAlloc(StrLen(g_mem + a) + 1);
    StrCpy(g_mem + dst, g_mem + a);
    g_vsp = base;
    g_vs[g_vsp] = dst;
    g_vsp = g_vsp + 1;
    return;
  }
  if (id == BI_STRPRINT || id == BI_MSTRPRINT) {
    /* StrPrint: dst, fmt, then nargs values.  MStrPrint: fmt, then nargs
     * values. The stack base must account for those fixed operands too, which
     * is what makes `nargs` mean "values" rather than "stack slots". */
    if (id == BI_STRPRINT) {
      base = g_vsp - nargs - 2;
      if (base < 0) VmFail("stack underflow in StrPrint");
      dst = g_vs[base];
      for (i = 0; i < nargs; i++) {
        g_pargs[i] = g_vs[base + 2 + i];
        g_pkinds[i] = g_code[g_pc];
        g_pc = g_pc + 1;
      }
      BufInit(&buf, 128);
      VmFormat(&buf, g_vs[base + 1], g_pargs, g_pkinds, nargs);
      StrCpy(g_mem + dst, buf.p);
      Free(buf.p);
      g_vsp = base;
      g_vs[g_vsp] = dst;
      g_vsp = g_vsp + 1;
      return;
    }
    base = g_vsp - nargs - 1;
    if (base < 0) VmFail("stack underflow in MStrPrint");
    for (i = 0; i < nargs; i++) {
      g_pargs[i] = g_vs[base + 1 + i];
      g_pkinds[i] = g_code[g_pc];
      g_pc = g_pc + 1;
    }
    BufInit(&buf, 128);
    VmFormat(&buf, g_vs[base], g_pargs, g_pkinds, nargs);
    dst = GuestAlloc(buf.n + 1);
    StrCpy(g_mem + dst, buf.p);
    Free(buf.p);
    g_vsp = base;
    g_vs[g_vsp] = dst;
    g_vsp = g_vsp + 1;
    return;
  }
  if (id == BI_FILEREAD) {
    a = g_vs[base];
    b = g_vs[base + 1];
    {
      I64 size;
      U8 *p;
      size = 0;
      p = FileRead(g_mem + a, &size);
      if (!p) {
        if (b) MemStore(b, TC_I64, 0);
        g_vsp = base;
        g_vs[g_vsp] = 0;
        g_vsp = g_vsp + 1;
        return;
      }
      dst = GuestAlloc(size + 1);
      MemCpy(g_mem + dst, p, size + 1);
      Free(p);
      if (b) MemStore(b, TC_I64, size);
      g_vsp = base;
      g_vs[g_vsp] = dst;
      g_vsp = g_vsp + 1;
      return;
    }
  }
  if (id == BI_FILEWRITE) {
    a = g_vs[base];
    b = g_vs[base + 1];
    c = g_vs[base + 2];
    g_vsp = base;
    g_vs[g_vsp] = FileWrite(g_mem + a, g_mem + b, c);
    g_vsp = g_vsp + 1;
    return;
  }
  if (id == BI_DIRFILE) {
    a = g_vs[base];
    g_vsp = base;
    {
      I64 size;
      U8 *p;
      size = 0;
      p = FileRead(g_mem + a, &size);
      if (p) Free(p);
      g_vs[g_vsp] = p != 0;
    }
    g_vsp = g_vsp + 1;
    return;
  }
  if (id == BI_EXIT) {
    Exit(g_vs[base]);
  }
  if (id == BI_ABS) {
    a = g_vs[base];
    g_vsp = base;
    if (a < 0) a = -a;
    g_vs[g_vsp] = a;
    g_vsp = g_vsp + 1;
    return;
  }
  if (id == BI_SQRT) {
    a = g_vs[base];
    g_vsp = base;
    {
      F64 r;
      r = Sqrt(*(F64 *)&a);
      g_vs[g_vsp] = *(I64 *)&r;
    }
    g_vsp = g_vsp + 1;
    return;
  }
  if (id == BI_TOI64) {
    a = g_vs[base];
    g_vsp = base;
    g_vs[g_vsp] = ToI64(g_mem + a);
    g_vsp = g_vsp + 1;
    return;
  }
  if (id == BI_TOF64) {
    a = g_vs[base];
    g_vsp = base;
    {
      F64 r;
      r = ToF64(g_mem + a);
      g_vs[g_vsp] = *(I64 *)&r;
    }
    g_vsp = g_vsp + 1;
    return;
  }
  if (id == BI_TOUPPER) {
    a = g_vs[base];
    dst = GuestAlloc(StrLen(g_mem + a) + 1);
    StrCpy(g_mem + dst, g_mem + a);
    ToUpper(g_mem + dst);
    g_vsp = base;
    g_vs[g_vsp] = dst;
    g_vsp = g_vsp + 1;
    return;
  }
  if (id == BI_PUTCHARS) {
    a = g_vs[base];
    PutChars(g_mem + a);
    g_vsp = base;
    return;
  }
  VmFail("unknown builtin");
}

/* ------------------------------------------------------------- the loop */

I64 g_vsstorage[65536];

/* The entry function receives argc/argv in its first two parameter slots, so
 * Main(argc, argv) works and Main() simply ignores them. */
I64 g_gargc;
I64 g_gargn;
U8 **g_gargv;

U0 VmSetArgs(I64 argc, U8 **argv)
{
  I64 i;
  if (g_gargv == 0) g_gargv = MAlloc(sizeof(U8 *) * 256);
  g_gargc = argc;
  i = 0;
  while (i < argc && i < 256) {
    g_gargv[i] = argv[i];
    i = i + 1;
  }
}

/* Build the guest argv vector: an array of 8-byte pointers, each pointing at
 * a NUL-terminated copy in guest memory. */
U0 VmBuildArgv(I64 fp)
{
  I64 i;
  I64 vec;
  I64 str;
  I64 len;
  U8 *s;

  vec = GuestAlloc(8 * (g_gargc + 1));
  i = 0;
  while (i < g_gargc) {
    s = g_gargv[i];
    len = StrLen(s);
    str = GuestAlloc(len + 1);
    StrCpy(g_mem + str, s);
    MemStore(vec + 8 * i, TC_I64, str);
    i = i + 1;
  }
  MemStore(vec + 8 * g_gargc, TC_I64, 0);
  MemStore(fp + 0, TC_I64, g_gargc);
  MemStore(fp + 8, TC_I64, vec);
}


/* The interpreter's hot loop. Everything that changes per instruction is held
 * in a local variable and written back only where a helper needs it: reading a
 * global from inside the Stage 0 interpreter costs a linear name scan, and a
 * guest compiler executes tens of millions of instructions, so that difference
 * is the difference between hours and minutes.
 *
 * A guest value is one 8-byte cell. Memory access goes through `mem`, the one
 * block that is the whole guest address space, so a guest pointer is an offset
 * and `*(I64 *)(mem + a)` is both correct and fast.
 */
U0 VmRun(I64 entry)
{
  I64 op;
  I64 imm;
  I64 a;
  I64 b;
  I64 tgt;
  I64 nargs;
  I64 fb;
  I64 nfp;
  I64 i;
  I64 pc;
  I64 sp;
  I64 fp;
  I64 spg;
  I64 *vs;
  I64 *code;
  I64 nc;
  U8 *mem;

  vs = CAlloc(8 * 1048576);
  mem = g_mem;
  code = g_code;
  nc = g_ncode;
  sp = 0;
  pc = entry;
  /* The entry function gets a frame at the top of the stack, and the stack
   * pointer starts at its floor, so nested frames are allocated strictly
   * below it and can never overwrite the entry function's locals. */
  fp = g_stackend - 65536;
  spg = fp;
  g_nframe = 0;
  g_vs = vs;
  g_fp = fp;
  g_spg = spg;
  VmBuildArgv(fp);

  while (1) {
    if (pc < 0 || pc >= nc) VmFail("pc out of range");
    op = code[pc];
    pc = pc + 1;

    if (op == OP_HALT) return;

    if (op == OP_PUSH) { vs[sp] = code[pc]; pc = pc + 1; sp = sp + 1; continue; }
    if (op == OP_POP) { sp = sp - 1; continue; }
    if (op == OP_DUP) { vs[sp] = vs[sp - 1]; sp = sp + 1; continue; }
    if (op == OP_SWAP) {
      a = vs[sp - 1]; vs[sp - 1] = vs[sp - 2]; vs[sp - 2] = a; continue;
    }
    if (op == OP_LADDR) { vs[sp] = fp + code[pc]; pc = pc + 1; sp = sp + 1; continue; }
    if (op == OP_GADDR || op == OP_PLIT) {
      vs[sp] = GUEST_DATA + code[pc]; pc = pc + 1; sp = sp + 1; continue;
    }
    if (op == OP_LOAD) {
      imm = code[pc]; pc = pc + 1;
      a = vs[sp - 1];
      if (a <= 0 || a + 8 >= GUEST_SIZE) VmFailAddr("bad pointer read", a);
      if (imm == TC_I64 || imm == TC_PTR || imm == TC_F64) vs[sp - 1] = *(I64 *)(mem + a);
      else if (imm == TC_U8) vs[sp - 1] = (I64)mem[a];
      else if (imm == TC_I8) vs[sp - 1] = (I64)*(I8 *)(mem + a);
      else if (imm == TC_U16) vs[sp - 1] = (I64)*(U16 *)(mem + a);
      else if (imm == TC_I16) vs[sp - 1] = (I64)*(I16 *)(mem + a);
      else if (imm == TC_U32) vs[sp - 1] = (I64)*(U32 *)(mem + a);
      else if (imm == TC_I32) vs[sp - 1] = (I64)*(I32 *)(mem + a);
      continue;
    }
    if (op == OP_STORE) {
      imm = code[pc]; pc = pc + 1;
      a = vs[sp - 1];
      b = vs[sp - 2];
      if (b <= 0 || b + 8 >= GUEST_SIZE) VmFailAddr("bad pointer write", b);
      if (imm == TC_I64 || imm == TC_PTR || imm == TC_F64) *(I64 *)(mem + b) = a;
      else if (imm == TC_U8 || imm == TC_I8) mem[b] = (U8)(a & 255);
      else if (imm == TC_U16 || imm == TC_I16) *(U16 *)(mem + b) = (U16)a;
      else if (imm == TC_U32 || imm == TC_I32) *(U32 *)(mem + b) = (U32)a;
      sp = sp - 2;
      vs[sp] = a;
      sp = sp + 1;
      continue;
    }

    if (op == OP_ADD) { a = vs[sp - 1]; sp = sp - 1; vs[sp - 1] = vs[sp - 1] + a; continue; }
    if (op == OP_SUB) { a = vs[sp - 1]; sp = sp - 1; vs[sp - 1] = vs[sp - 1] - a; continue; }
    if (op == OP_MUL) { a = vs[sp - 1]; sp = sp - 1; vs[sp - 1] = vs[sp - 1] * a; continue; }
    if (op == OP_DIV) {
      a = vs[sp - 1]; sp = sp - 1;
      if (a == 0) VmFail("division by zero");
      vs[sp - 1] = vs[sp - 1] / a; continue;
    }
    if (op == OP_DIVU) {
      a = vs[sp - 1]; sp = sp - 1;
      if (a == 0) VmFail("division by zero");
      vs[sp - 1] = (I64)((U64)vs[sp - 1] / (U64)a); continue;
    }
    if (op == OP_MOD) {
      a = vs[sp - 1]; sp = sp - 1;
      if (a == 0) VmFail("division by zero");
      vs[sp - 1] = vs[sp - 1] % a; continue;
    }
    if (op == OP_SHL) { a = vs[sp - 1]; sp = sp - 1; vs[sp - 1] = vs[sp - 1] << a; continue; }
    if (op == OP_SHR) { a = vs[sp - 1]; sp = sp - 1; vs[sp - 1] = vs[sp - 1] >> a; continue; }
    if (op == OP_AND) { a = vs[sp - 1]; sp = sp - 1; vs[sp - 1] = vs[sp - 1] & a; continue; }
    if (op == OP_OR) { a = vs[sp - 1]; sp = sp - 1; vs[sp - 1] = vs[sp - 1] | a; continue; }
    if (op == OP_XOR) { a = vs[sp - 1]; sp = sp - 1; vs[sp - 1] = vs[sp - 1] ^ a; continue; }
    if (op == OP_NEG) { vs[sp - 1] = -vs[sp - 1]; continue; }
    if (op == OP_NOT) { vs[sp - 1] = (vs[sp - 1] == 0); continue; }

    if (op == OP_EQ) { a = vs[sp - 1]; sp = sp - 1; vs[sp - 1] = (vs[sp - 1] == a); continue; }
    if (op == OP_NE) { a = vs[sp - 1]; sp = sp - 1; vs[sp - 1] = (vs[sp - 1] != a); continue; }
    if (op == OP_LT) { a = vs[sp - 1]; sp = sp - 1; vs[sp - 1] = (vs[sp - 1] < a); continue; }
    if (op == OP_LE) { a = vs[sp - 1]; sp = sp - 1; vs[sp - 1] = (vs[sp - 1] <= a); continue; }
    if (op == OP_GT) { a = vs[sp - 1]; sp = sp - 1; vs[sp - 1] = (vs[sp - 1] > a); continue; }
    if (op == OP_GE) { a = vs[sp - 1]; sp = sp - 1; vs[sp - 1] = (vs[sp - 1] >= a); continue; }
    if (op == OP_LTU) { a = vs[sp - 1]; sp = sp - 1; vs[sp - 1] = ((U64)vs[sp - 1] < (U64)a); continue; }
    if (op == OP_LEU) { a = vs[sp - 1]; sp = sp - 1; vs[sp - 1] = ((U64)vs[sp - 1] <= (U64)a); continue; }
    if (op == OP_GTU) { a = vs[sp - 1]; sp = sp - 1; vs[sp - 1] = ((U64)vs[sp - 1] > (U64)a); continue; }
    if (op == OP_GEU) { a = vs[sp - 1]; sp = sp - 1; vs[sp - 1] = ((U64)vs[sp - 1] >= (U64)a); continue; }

    if (op == OP_FADD || op == OP_FSUB || op == OP_FMUL || op == OP_FDIV) {
      a = vs[sp - 1];
      b = vs[sp - 2];
      {
        F64 fa;
        F64 fb2;
        F64 r;
        fa = *(F64 *)&a;
        fb2 = *(F64 *)&b;
        if (op == OP_FADD) r = fb2 + fa;
        else if (op == OP_FSUB) r = fb2 - fa;
        else if (op == OP_FMUL) r = fb2 * fa;
        else r = fb2 / fa;
        sp = sp - 1;
        vs[sp - 1] = *(I64 *)&r;
      }
      continue;
    }
    if (op == OP_FNEG) {
      F64 f;
      f = *(F64 *)&vs[sp - 1];
      f = -f;
      vs[sp - 1] = *(I64 *)&f;
      continue;
    }
    if (op == OP_FEQ || op == OP_FNE || op == OP_FLT || op == OP_FLE ||
        op == OP_FGT || op == OP_FGE) {
      a = vs[sp - 1];
      b = vs[sp - 2];
      {
        F64 fa;
        F64 fb2;
        I64 r;
        fa = *(F64 *)&a;
        fb2 = *(F64 *)&b;
        if (op == OP_FEQ) r = (fb2 == fa);
        else if (op == OP_FNE) r = (fb2 != fa);
        else if (op == OP_FLT) r = (fb2 < fa);
        else if (op == OP_FLE) r = (fb2 <= fa);
        else if (op == OP_FGT) r = (fb2 > fa);
        else r = (fb2 >= fa);
        sp = sp - 1;
        vs[sp - 1] = r;
      }
      continue;
    }
    if (op == OP_I2F) {
      F64 f;
      f = (F64)vs[sp - 1];
      vs[sp - 1] = *(I64 *)&f;
      continue;
    }
    if (op == OP_F2I) {
      F64 f;
      f = *(F64 *)&vs[sp - 1];
      vs[sp - 1] = (I64)f;
      continue;
    }
    if (op == OP_SX8) { vs[sp - 1] = (I64)(I8)(U8)vs[sp - 1]; continue; }
    if (op == OP_ZX8) { vs[sp - 1] = (I64)(U8)vs[sp - 1]; continue; }
    if (op == OP_SX16) { vs[sp - 1] = (I64)(I16)(U16)vs[sp - 1]; continue; }
    if (op == OP_ZX16) { vs[sp - 1] = (I64)(U16)vs[sp - 1]; continue; }
    if (op == OP_SX32) { vs[sp - 1] = (I64)(I32)(U32)vs[sp - 1]; continue; }
    if (op == OP_ZX32) { vs[sp - 1] = (I64)(U32)vs[sp - 1]; continue; }

    if (op == OP_JMP) { pc = code[pc]; continue; }
    if (op == OP_JZ) {
      tgt = code[pc];
      sp = sp - 1;
      if (vs[sp] == 0) pc = tgt; else pc = pc + 1;
      continue;
    }
    if (op == OP_JNZ) {
      tgt = code[pc];
      sp = sp - 1;
      if (vs[sp] != 0) pc = tgt; else pc = pc + 1;
      continue;
    }

    if (op == OP_CALL) {
      tgt = code[pc];
      nargs = code[pc + 1];
      fb = code[pc + 2];
      pc = pc + 3;
      if (g_nframe >= 60000) VmFail("guest call depth exceeded");
      nfp = spg - fb - 16;
      if (nfp <= g_heapend) VmFail("guest stack overflow");
      i = 0;
      while (i < nargs) {
        *(I64 *)(mem + nfp + 8 * i) = vs[sp - nargs + i];
        i = i + 1;
      }
      sp = sp - nargs;
      g_fret[g_nframe] = pc;
      g_ffp[g_nframe] = fp;
      g_fsp[g_nframe] = spg;
      g_fvsp[g_nframe] = sp;
      g_nframe = g_nframe + 1;
      fp = nfp;
      spg = nfp;
      pc = tgt;
      continue;
    }
    if (op == OP_RETV) {
      /* A U0 function: the value stack must come back exactly as it went in. */
      if (g_nframe < 1) return;
      if (sp != g_fvsp[g_nframe - 1]) {
        Print("stage1: vm: RETV unbalanced at pc=%d target=%d vsp=%d want=%d\n",
              pc, g_fret[g_nframe - 1], sp, g_fvsp[g_nframe - 1]);
        Exit(1);
      }
      g_nframe = g_nframe - 1;
      pc = g_fret[g_nframe];
      fp = g_ffp[g_nframe];
      spg = g_fsp[g_nframe];
      continue;
    }
    if (op == OP_RET) {
      a = vs[sp - 1];
      sp = sp - 1;
      if (g_nframe < 1) return;
      if (sp != g_fvsp[g_nframe - 1]) {
        Print("stage1: vm: RET unbalanced at pc=%d vsp=%d want=%d (extra=%d)\n",
              pc, sp, g_fvsp[g_nframe - 1], sp - g_fvsp[g_nframe - 1]);
        Exit(1);
      }
      g_nframe = g_nframe - 1;
      pc = g_fret[g_nframe];
      fp = g_ffp[g_nframe];
      spg = g_fsp[g_nframe];
      vs[sp] = a;
      sp = sp + 1;
      continue;
    }

    if (op == OP_BUILTIN) {
      imm = code[pc];
      nargs = code[pc + 1];
      pc = pc + 2;
      /* The builtin helpers work on the shared registers. */
      g_pc = pc;
      g_spg = spg;
      g_vsp = sp;
      g_vs = vs;
      VmBuiltin(imm, nargs);
      pc = g_pc;
      sp = g_vsp;
      continue;
    }
    if (op == OP_PVAL) {
      nargs = code[pc];
      pc = pc + 1;
      g_pc = pc;
      g_spg = spg;
      g_vsp = sp;
      g_vs = vs;
      VmPrint(nargs);
      pc = g_pc;
      sp = g_vsp;
      continue;
    }

    VmFail("unknown opcode");
  }
}

/* ------------------------------------------------------------ file format */

U0 PutI64(Buf *b, I64 v)
{
  U8 t[8];
  t[0] = (U8)(v & 255);
  t[1] = (U8)((v >> 8) & 255);
  t[2] = (U8)((v >> 16) & 255);
  t[3] = (U8)((v >> 24) & 255);
  t[4] = (U8)((v >> 32) & 255);
  t[5] = (U8)((v >> 40) & 255);
  t[6] = (U8)((v >> 48) & 255);
  t[7] = (U8)((v >> 56) & 255);
  BufPut(b, t, 8);
}

I64 GetI64(U8 *p)
{
  I64 v;
  v = 0;
  v = (I64)(U64)p[0] + ((I64)(U64)p[1] << 8) + ((I64)(U64)p[2] << 16) +
      ((I64)(U64)p[3] << 24) + ((I64)(U64)p[4] << 32) + ((I64)(U64)p[5] << 40) +
      ((I64)(U64)p[6] << 48) + ((I64)(U64)p[7] << 56);
  return v;
}

/* Entry point: Main, or main. */
I64 EntryIndex()
{
  I64 s;
  s = SymFind(StrInternZ("Main"), 4);
  if (s < 0) s = SymFind(StrInternZ("main"), 4);
  if (s < 0) return 0;
  return g_sym[s].off;
}

/* Optional symbol map (-syms <path>): "name start size params", one line per
 * function, so a VM fault at a pc can be attributed to a function. It is a
 * sidecar and never touches the .hcb, so the bootstrap image stays
 * byte-identical. */
U8 *g_symout = 0;

U0 WriteSymMap()
{
  Buf b;
  I64 i;
  U8 tmp[256];

  if (g_symout == 0) return;
  BufInit(&b, 4096);
  i = 0;
  while (i < g_nsym) {
    if (g_sym[i].kind == SY_FUNC && g_sym[i].done) {
      StrPrint(tmp, "%d %d %d %s\n", g_sym[i].off, g_sym[i].size,
               g_sym[i].nparams, g_str + g_sym[i].name);
      BufStr(&b, tmp);
    }
    i = i + 1;
  }
  FileWrite(g_symout, b.p, b.n);
  Free(b.p);
}

U0 WriteHcb(U8 *path)
{
  Buf b;
  I64 entry;
  I64 i;

  entry = EntryIndex();
  BufInit(&b, 4096);
  BufStr(&b, "HCB1");
  PutI64(&b, entry);
  PutI64(&b, g_ncode);
  PutI64(&b, g_ndata);
  for (i = 0; i < g_ncode; i++) PutI64(&b, g_code[i]);
  BufPut(&b, g_data, g_ndata);
  if (FileWrite(path, b.p, b.n) != b.n) {
    Print("stage1: cannot write %s\n", path);
    Exit(1);
  }
  Free(b.p);
}

/* Load a .hcb and run it. */
U0 ExecHcb(U8 *path)
{
  I64 size;
  U8 *text;
  I64 entry;
  I64 nc;
  I64 nd;
  I64 i;

  size = 0;
  text = FileRead(path, &size);
  if (!text) {
    Print("stage1: cannot open %s\n", path);
    Exit(1);
  }
  if (size < 28 || text[0] != 'H' || text[1] != 'C' || text[2] != 'B' || text[3] != '1') {
    Print("stage1: %s is not an hcb file\n", path);
    Exit(1);
  }
  entry = GetI64(text + 4);
  nc = GetI64(text + 12);
  nd = GetI64(text + 20);
  if (nc < 0 || nd < 0 || 28 + nc * 8 + nd > size) {
    Print("stage1: %s is truncated\n", path);
    Exit(1);
  }
  g_ncode = nc;
  g_ndata = nd;
  g_code = MAlloc(8 * nc + 8);
  g_data = MAlloc(nd + 8);
  for (i = 0; i < nc; i++) g_code[i] = GetI64(text + 28 + i * 8);
  MemCpy(g_data, text + 28 + nc * 8, nd);
  Free(text);

  VmMemInit(nd);
  MemCpy(g_mem + GUEST_DATA, g_data, nd);
  /* Main has already collected the guest's arguments */
  VmSetArgs(g_gargn, g_gargv);
  VmRun(entry);
}

#endif /* STAGE1_VM_HC */
