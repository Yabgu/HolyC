/* stage1/pp.HC -- the preprocessor.
 *
 * The Unlicense (public domain). No TempleOS code.
 *
 * Object-like macros only, which is the whole of Stage 0's preprocessor:
 *   #define NAME VALUE      #define NAME   (a flag; stands for 1 in code)
 *   #undef NAME
 *   #ifdef / #ifndef / #else / #endif, nested
 *   #include "file"  or  <file>   (resolved beside the including file first)
 *   #error message
 *
 * A directive line becomes a blank line, so a diagnostic still points at the
 * right line of the file on disk.
 */

#ifndef STAGE1_PP_HC
#define STAGE1_PP_HC

#include "core.HC"

Buf  g_pp;
I64 *g_busy;

/* directive keywords, interned once, so matching is an integer compare */
I64 g_kw_define;
I64 g_kw_undef;
I64 g_kw_ifdef;
I64 g_kw_ifndef;
I64 g_kw_else;
I64 g_kw_endif;
I64 g_kw_include;
I64 g_kw_error;

/* --------------------------------------------------------------- helpers */

I64 IsIdStart(I64 c)
{
  if (c >= 'a' && c <= 'z') return 1;
  if (c >= 'A' && c <= 'Z') return 1;
  if (c == '_') return 1;
  return 0;
}

I64 IsIdChar(I64 c)
{
  if (c >= '0' && c <= '9') return 1;
  return IsIdStart(c);
}

I64 IsBlank(I64 c)
{
  if (c == ' ') return 1;
  if (c == '\t') return 1;
  if (c == '\r') return 1;
  return 0;
}

/* --------------------------------------------------------------- macros */

I64 MacFind(I64 name)
{
  I64 i;
  i = 0;
  while (i < g_nmac) {
    if (StrEqAt(g_mac[i].name, name)) return i;
    i++;
  }
  return -1;
}

U0 MacDefine(I64 name, I64 body, I64 blen, I64 flag)
{
  I64 m;
  m = MacFind(name);
  if (m < 0) {
    if (g_nmac >= MAX_MACROS) FatalMsg("#define: too many macros");
    m = g_nmac;
    g_nmac = g_nmac + 1;
    g_mac[m].name = name;
  }
  g_mac[m].body = body;
  g_mac[m].blen = blen;
  g_mac[m].flag = flag;
}

U0 MacUndef(I64 name)
{
  I64 m;
  I64 i;
  m = MacFind(name);
  if (m < 0) return;
  i = m;
  while (i + 1 < g_nmac) {
    g_mac[i].name = g_mac[i + 1].name;
    g_mac[i].nlen = g_mac[i + 1].nlen;
    g_mac[i].body = g_mac[i + 1].body;
    g_mac[i].blen = g_mac[i + 1].blen;
    g_mac[i].flag = g_mac[i + 1].flag;
    i++;
  }
  g_nmac = g_nmac - 1;
}

/* ----------------------------------------------------------- path utils */

I64 PathSep(U8 *path)
{
  I64 i;
  I64 last;
  last = -1;
  i = 0;
  while (path[i]) {
    if (path[i] == '/' || path[i] == '\\') last = i;
    i++;
  }
  return last;
}

I64 FileExists(U8 *path)
{
  I64 size;
  U8 *p;
  size = 0;
  p = FileRead(path, &size);
  if (!p) return 0;
  Free(p);
  return 1;
}

/* ----------------------------------------------------- macro expansion */

/* Copy s[a,b) to `out`, expanding object-like macros. String and char
 * literals and comments pass through untouched. */
U0 ExpandTo(Buf *out, U8 *s, I64 a, I64 b, I64 depth)
{
  I64 i;
  I64 st;
  I64 m;
  I64 q;

  if (depth > 24) FatalMsg("#define: expansion nested too deeply");

  i = a;
  while (i < b) {
    if (s[i] == '"' || s[i] == '\'') {
      q = s[i];
      BufChar(out, s[i]);
      i++;
      while (i < b) {
        if (s[i] == '\\' && i + 1 < b) {
          BufChar(out, s[i]);
          BufChar(out, s[i + 1]);
          i = i + 2;
          continue;
        }
        BufChar(out, s[i]);
        if (s[i] == q) { i++; break; }
        i++;
      }
      continue;
    }
    if (s[i] == '/' && i + 1 < b && s[i + 1] == '/') {
      BufPut(out, s + i, b - i);
      return;
    }
    if (s[i] == '/' && i + 1 < b && s[i + 1] == '*') {
      while (i + 1 < b && !(s[i] == '*' && s[i + 1] == '/')) {
        BufChar(out, s[i]);
        i++;
      }
      if (i + 1 < b) {
        BufChar(out, '*');
        BufChar(out, '/');
        i = i + 2;
      }
      continue;
    }
    if (IsIdStart(s[i])) {
      st = i;
      while (i < b && IsIdChar(s[i])) i++;
      m = MacFind(StrIntern(s + st, i - st));
      if (m < 0 || g_busy[m]) {
        BufPut(out, s + st, i - st);
        continue;
      }
      g_busy[m] = 1;
      if (g_mac[m].flag) BufChar(out, '1');
      else ExpandTo(out, g_str, g_mac[m].body, g_mac[m].body + g_mac[m].blen, depth + 1);
      g_busy[m] = 0;
      continue;
    }
    BufChar(out, s[i]);
    i++;
  }
}

/* A macro body: drop a trailing comment and trim blanks. Returns a pool
 * offset; *plen gets the trimmed length. */
I64 TrimBody(U8 *s, I64 a, I64 b, I64 *plen)
{
  Buf t;
  I64 i;
  I64 lo;
  I64 hi;
  I64 off;
  I64 q;

  BufInit(&t, 64);
  i = a;
  while (i < b) {
    if (i + 1 < b && s[i] == '/' && s[i + 1] == '/') break;
    if (i + 1 < b && s[i] == '/' && s[i + 1] == '*') {
      i = i + 2;
      while (i + 1 < b && !(s[i] == '*' && s[i + 1] == '/')) i++;
      i = i + 2;
      BufChar(&t, ' ');
      continue;
    }
    if (s[i] == '"' || s[i] == '\'') {
      q = s[i];
      BufChar(&t, s[i]);
      i++;
      while (i < b) {
        if (s[i] == '\\' && i + 1 < b) {
          BufChar(&t, s[i]);
          BufChar(&t, s[i + 1]);
          i = i + 2;
          continue;
        }
        BufChar(&t, s[i]);
        if (s[i] == q) { i++; break; }
        i++;
      }
      continue;
    }
    BufChar(&t, s[i]);
    i++;
  }
  lo = 0;
  hi = t.n;
  while (lo < hi && IsBlank(t.p[lo])) lo++;
  while (hi > lo && IsBlank(t.p[hi - 1])) hi--;
  off = StrIntern(t.p + lo, hi - lo);
  *plen = hi - lo;
  Free(t.p);
  return off;
}

/* ------------------------------------------------------------ directives */

/* PpFile is defined below; a forward call is fine, a prototype is not. */

U0 PpDirective(Buf *d, I64 dirpath, Buf *out, I64 depth,
               I64 *cond, I64 *ncond, I64 *active)
{
  U8 *s;
  I64 n;
  I64 a;
  I64 b;
  I64 kw;
  I64 blen;
  I64 body;
  I64 m;
  I64 want;
  I64 close;
  I64 ok;
  U8 *target;
  Buf full;

  s = d->p;
  n = d->n;
  a = 0;
  while (a < n && IsBlank(s[a])) a++;
  kw = a;
  while (a < n && IsIdChar(s[a])) a++;
  b = a;
  kw = StrIntern(s + kw, b - kw);

  /* conditionals are honoured even inside a dead branch */
  if (kw == g_kw_ifdef || kw == g_kw_ifndef) {
    want = 1;
    if (kw == g_kw_ifndef) want = 0;
    if (*ncond >= 30) FatalMsg("#ifdef nested too deeply");
    while (a < n && IsBlank(s[a])) a++;
    {
      I64 i;
      i = a;
      while (i < n && IsIdChar(s[i])) i++;
      if (!*active) {
        cond[*ncond] = 0;
      } else {
        m = MacFind(StrIntern(s + a, i - a));
        if (m >= 0) cond[*ncond] = want;
        else        cond[*ncond] = 1 - want;
      }
    }
    *ncond = *ncond + 1;
    *active = cond[*ncond - 1];
    if (*ncond >= 2 && cond[*ncond - 2] == 0) *active = 0;
    return;
  }
  if (kw == g_kw_else) {
    if (*ncond < 1) FatalMsg("#else without #ifdef");
    cond[*ncond - 1] = 1 - cond[*ncond - 1];
    *active = cond[*ncond - 1];
    if (*ncond >= 2 && cond[*ncond - 2] == 0) *active = 0;
    return;
  }
  if (kw == g_kw_endif) {
    if (*ncond < 1) FatalMsg("#endif without #ifdef");
    *ncond = *ncond - 1;
    *active = 1;
    if (*ncond > 0 && cond[*ncond - 1] == 0) *active = 0;
    return;
  }

  if (!*active) return;

  if (kw == g_kw_define) {
    I64 nm;
    I64 i;
    while (a < n && IsBlank(s[a])) a++;
    i = a;
    while (i < n && IsIdChar(s[i])) i++;
    if (i == a) FatalMsg("#define needs a name");
    nm = StrIntern(s + a, i - a);
    body = TrimBody(s, i, n, &blen);
    MacDefine(nm, body, blen, blen == 0);
    return;
  }
  if (kw == g_kw_undef) {
    I64 i;
    while (a < n && IsBlank(s[a])) a++;
    i = a;
    while (i < n && IsIdChar(s[i])) i++;
    MacUndef(StrIntern(s + a, i - a));
    return;
  }
  if (kw == g_kw_include) {
    I64 i;
    while (a < n && IsBlank(s[a])) a++;
    if (a >= n) FatalMsg("#include needs a file name");
    close = '"';
    if (s[a] == '<') close = '>';
    if (s[a] != '"' && s[a] != '<')
      FatalMsg("#include needs \"file\" or <file>");
    a = a + 1;
    i = a;
    while (i < n && s[i] != close) i++;
    if (i >= n) FatalMsg("#include: unterminated file name");

    BufInit(&full, 256);
    ok = 0;
    if (dirpath >= 0 && StrLenAt(dirpath) > 0) {
      BufPut(&full, g_str + dirpath, StrLenAt(dirpath));
      BufChar(&full, '/');
      BufPut(&full, s + a, i - a);
      if (FileExists(full.p)) ok = 1;
    }
    if (!ok) {
      BufReset(&full);
      BufPut(&full, s + a, i - a);
      if (FileExists(full.p)) ok = 1;
    }
    if (!ok) {
      Print("stage1: cannot find \"%s\"\n", full.p);
      Exit(1);
    }
    target = MAlloc(full.n + 1);
    MemCpy(target, full.p, full.n + 1);
    Free(full.p);
    PpFile(target, out, depth + 1, cond, ncond, active);
    Free(target);
    return;
  }
  if (kw == g_kw_error) {
    Print("stage1: #error %s\n", s + a);
    Exit(1);
  }
  FatalMsg("this #directive is not supported by the Stage 1 preprocessor");
}

U0 PpFile(U8 *path, Buf *out, I64 depth, I64 *cond, I64 *ncond, I64 *active)
{
  I64 size;
  U8 *text;
  I64 i;
  I64 n;
  I64 ls;
  I64 sep;
  I64 dirpath;
  Buf dir;
  Buf d;

  if (depth > MAX_INC) FatalMsg("#include nested too deeply");

  size = 0;
  text = FileRead(path, &size);
  if (!text) {
    Print("stage1: cannot open %s\n", path);
    Exit(1);
  }
  sep = PathSep(path);
  BufInit(&dir, 128);
  if (sep >= 0) BufPut(&dir, path, sep);
  dirpath = StrIntern(dir.p, dir.n);
  Free(dir.p);

  n = size;
  i = 0;
  while (i < n) {
    ls = i;
    while (i < n && text[i] != '\n') i++;
    {
      I64 k;
      k = ls;
      while (k < i && IsBlank(text[k])) k++;
      if (k < i && text[k] == '#') {
        BufInit(&d, i - k + 8);
        BufPut(&d, text + k + 1, i - k - 1);
        PpDirective(&d, dirpath, out, depth, cond, ncond, active);
        Free(d.p);
      } else if (*active) {
        ExpandTo(out, text, ls, i, 0);
      }
      BufChar(out, '\n');
      i = i + 1;
    }
  }
  Free(text);
}

/* Preprocess `path` into a fresh g_src. */
U0 PpRun(U8 *path)
{
  I64 cond[32];
  I64 ncond;
  I64 active;
  I64 i;

  /* The string pool is created once by the driver, before KwInit interns the
   * keywords; this only clears the macro table. */
  g_kw_define = StrInternZ("define");
  g_kw_undef = StrInternZ("undef");
  g_kw_ifdef = StrInternZ("ifdef");
  g_kw_ifndef = StrInternZ("ifndef");
  g_kw_else = StrInternZ("else");
  g_kw_endif = StrInternZ("endif");
  g_kw_include = StrInternZ("include");
  g_kw_error = StrInternZ("error");

  g_nmac = 0;
  g_busy = MAlloc(sizeof(I64) * (MAX_MACROS + 8));
  for (i = 0; i < MAX_MACROS + 8; i++) g_busy[i] = 0;

  BufInit(&g_pp, 65536);
  ncond = 0;
  active = 1;
  PpFile(path, &g_pp, 0, cond, &ncond, &active);
  if (ncond != 0) FatalMsg("#ifdef without #endif");

  g_srclen = g_pp.n;
  g_src = MAlloc(g_srclen + 2);
  MemCpy(g_src, g_pp.p, g_srclen + 1);
  Free(g_pp.p);
  Free(g_busy);
  g_busy = 0;
}

#endif /* STAGE1_PP_HC */
