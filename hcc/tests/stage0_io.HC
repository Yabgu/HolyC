/* stage0_io.HC -- memory, strings, files and the command line.
 *
 * Run as:  hcc run tests/stage0_io.HC <tempfile> [more args...]
 *
 * The temporary file is supplied by the harness so the test never depends on
 * where it is started from. Every check prints a fixed line, so `run` and
 * `interp` can be compared literally, and Exit(0) ends the program the way a
 * compiler's main() does.
 */

U0 Main(I64 argc, U8 **argv)
{
  U8 *path;
  U8 *buf;
  I64 size = 0;
  I64 wrote;
  I64 i;

  /* ---- argc / argv ---- */
  "argc_ge_2=%d\n", argc >= 2;
  "argv1_ok=%d\n", argc >= 2 && argv[1] != NULL;
  if (argc >= 2) path = argv[1];
  else           path = "stage0_io_tmp.txt";

  /* ---- memory ---- */
  {
    U8 *raw = MAlloc(64);
    U8 *zeroed = CAlloc(64);
    I64 all_zero = 1;

    raw[0] = 7;
    raw[63] = 9;
    "malloc=%d %d\n", raw[0], raw[63];

    for (i = 0; i < 64; i++) if (zeroed[i] != 0) all_zero = 0;
    "calloc_zero=%d\n", all_zero;

    MemSet(zeroed, 65, 8);
    "memset=%d %d %d\n", zeroed[0], zeroed[7], zeroed[8];

    MemCpy(zeroed + 8, "holyc", 6);
    "memcpy=%s\n", zeroed + 8;

    Free(raw);
    Free(zeroed);
  }

  /* ---- strings ---- */
  {
    U8 *a = StrNew("alpha");
    U8 *b = StrNew("beta");
    U8 buf2[64];

    "strlen=%d %d\n", StrLen(a), StrLen(b);
    "strcmp_eq=%d\n", StrCmp(a, a);
    "strcmp_ab=%d\n", StrCmp(a, b) < 0;
    "strcmp_ba=%d\n", StrCmp(b, a) > 0;

    StrCpy(buf2, "copied");
    "strcpy=%s\n", buf2;

    StrPrint(buf2, "%s-%s", a, b);
    "strprint=%s\n", buf2;

    {
      U8 *m = MStrPrint("mstr %d %s", 42, "done");
      "mstrprint=%s\n", m;
      Free(m);
    }

    Free(a);
    Free(b);
  }

  /* ---- files ---- */
  {
    wrote = FileWrite(path, (U8 *)"line one\nline two\n", 18);
    "filewrite=%d\n", wrote;

    buf = FileRead(path, &size);
    "fileread=%d\n", buf != NULL;
    "filesize=%d\n", size;

    if (buf) {
      /* the buffer must be NUL-terminated and contain what was written */
      "filetext=%s", buf;
      "filebytes=%d %d %d\n", buf[0], buf[8], buf[17];
      Free(buf);
    }
  }

  /* FileRead with three arguments: the third receives the attribute word. */
  {
    I64 sz2 = -1;
    I64 attr = -1;
    U8 *b2 = FileRead(path, &sz2, &attr);
    "filesize2=%d\n", sz2;
    if (b2) Free(b2);
  }

  /* ---- DirFile ---- */
  {
    "dirfile_yes=%d\n", DirFile(path);
    "dirfile_no=%d\n", DirFile("this_file_does_not_exist_12345");
  }

  /* ---- a small string-building loop, the way a compiler emits text ---- */
  {
    U8 *parts = MAlloc(128);
    U8 *p = parts;
    for (i = 0; i < 4; i++) {
      StrPrint(p, "%d,", i * i);
      p += StrLen(p);
    }
    "built=%s\n", parts;
    Free(parts);
  }

  Exit(0);

  "unreachable\n";
}
