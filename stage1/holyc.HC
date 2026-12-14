/* stage1/holyc.HC -- the Stage 1 self-hosting HolyC compiler.
 *
 * The Unlicense (public domain). No TempleOS code.
 *
 *   holyc compile <input.HC> -o <output.hcb>
 *   holyc run     <input.HC> [-- args...]
 *   holyc exec    <input.hcb> [-- args...]
 *
 * `compile` writes a deterministic bytecode image; `run` compiles and executes
 * it in one step; `exec` executes an existing image. The compiler is itself
 * written in HolyC and is compiled by the Stage 0 `hcc`, which is what makes
 * the Stage 1 -> Stage 2 -> Stage 3 fixed point meaningful.
 *
 * The preprocessor, lexer, parser, code generator and VM are all in this
 * translation unit, pulled in by #include, because the Stage 0 dialect needs
 * every class declared before use and has no body-less prototypes.
 */

#include "vm.HC"

/* ------------------------------------------------------------- driver */

U0 CompileFile(U8 *inpath, U8 *outpath)
{
  I64 i;

  Stage1Alloc();
  TyInit();
  KwInit();
  PpRun(inpath);
  if (g_errcount > 0) Exit(1);
  LexRun();
  if (g_errcount > 0) Exit(1);
  CgTop();
  if (g_errcount > 0) Exit(1);
  PatchCalls();
  if (g_errcount > 0) Exit(1);
  if (g_ncode < 1) FatalMsg("no code was generated");
  if (outpath != 0) WriteHcb(outpath);
  WriteSymMap();
  i = 0;
  if (i != 0) Exit(1);
}

U0 RunFile(U8 *inpath, I64 argc, U8 **argv)
{
  Stage1Alloc();
  TyInit();
  KwInit();
  PpRun(inpath);
  if (g_errcount > 0) Exit(1);
  LexRun();
  if (g_errcount > 0) Exit(1);
  CgTop();
  if (g_errcount > 0) Exit(1);
  PatchCalls();
  if (g_errcount > 0) Exit(1);
  VmMemInit(g_ndata);
  MemCpy(g_mem + GUEST_DATA, g_data, g_ndata);
  VmSetArgs(argc, argv);
  VmRun(EntryIndex());
}

/* Arguments for the guest, in the Stage 0 convention: argv[0] is the program
 * itself, then whatever followed `--`. Returns the index of the first such
 * argument in the real command line. */
I64 GuestArgs(I64 argc, U8 **argv, I64 from, I64 *pn, U8 **out)
{
  I64 i;
  i = from;
  while (i < argc && StrCmp(argv[i], "--") != 0) i++;
  if (i < argc) i = i + 1;
  *pn = argc - i;
  return i;
}

/* The command line. argv[0] is this script, argv[1] the command. */

U0 Main(I64 argc, U8 **argv)
{
  U8 *cmd;
  U8 *inpath;
  U8 *outpath;
  I64 i;
  I64 first;
  I64 n;

  if (argc < 3) {
    Print("usage: holyc compile <input.HC> -o <output.hcb>\n");
    Print("       holyc run <input.HC> [-- args...]\n");
    Print("       holyc exec <input.hcb> [-- args...]\n");
    Exit(1);
  }

  cmd = argv[1];
  inpath = argv[2];
  outpath = 0;

  if (StrCmp(cmd, "compile") == 0) {
    i = 3;
    while (i < argc) {
      if (StrCmp(argv[i], "-o") == 0 && i + 1 < argc) {
        outpath = argv[i + 1];
        i = i + 2;
        continue;
      }
      if (StrCmp(argv[i], "-syms") == 0 && i + 1 < argc) {
        g_symout = argv[i + 1];
        i = i + 2;
        continue;
      }
      i = i + 1;
    }
    if (outpath == 0) FatalMsg("compile needs -o <output.hcb>");
    CompileFile(inpath, outpath);
    return;
  }

  /* run and exec hand the guest a vector whose argv[0] is the program path */
  if (StrCmp(cmd, "run") == 0 || StrCmp(cmd, "exec") == 0) {
    first = 0;
    i = GuestArgs(argc, argv, 3, &n, 0);
    first = i;
    /* argv[0] = program path, then the guest's own arguments */
    g_gargn = n + 1;
    if (g_gargv == 0) g_gargv = MAlloc(sizeof(U8 *) * 256);
    g_gargv[0] = inpath;
    i = 0;
    while (i < n) {
      g_gargv[1 + i] = argv[first + i];
      i = i + 1;
    }
    if (StrCmp(cmd, "exec") == 0) {
      ExecHcb(inpath);
      return;
    }
    RunFile(inpath, g_gargn, g_gargv);
    return;
  }

  Print("stage1: unknown command '%s'\n", cmd);
  Exit(1);
}
