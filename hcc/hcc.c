/* hcc.c -- a standalone HolyC front end: lex, parse, run, JIT.
 *
 * No TempleOS kernel, no Adam, no DolDoc. The language only.
 *
 * Grounded in the real definitions:
 *   token kinds      Kernel/KernelA.HH:2079-2122  (TK_IDENT, TK_STR, ...)
 *   keywords         Compiler/CompilerA.HH:239-283
 *   implicit Print   Demo/Define.HC  ("%S %S?","ST_EXIT","ST_YES_NO";)
 *
 * Implemented subset is documented in HolyC/docs/HOLYC.md. Anything outside it
 * is reported as an error with a line number, never silently mis-run.
 *
 * Usage:
 *   hcc run <file.HC>              interpret the file
 *   hcc lex <file.HC>              dump the token stream
 *   hcc jit <file.HC> <fn> <a> <b> JIT-compile I64 fn(I64,I64) and call it
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <math.h>

#include "jit.h"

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

typedef struct {
  Tk   kind;
  int  line;
  I64  i;
  double f;
  char *s;
} Token;

static Token *g_tok;
static int    g_ntok, g_tpos;

/* die() never returns. MSVC spells the attribute __declspec; GCC and Clang
 * spell it __attribute__. Without it, -Wreturn-type cannot see that every
 * switch arm is covered, and -Wimplicit-fallthrough fires on const-die paths. */
#if defined(_MSC_VER)
__declspec(noreturn)
#elif defined(__GNUC__)
__attribute__((noreturn))
#endif
static void die(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  fprintf(stderr, "hcc: ");
  vfprintf(stderr, fmt, ap);
  fprintf(stderr, "\n");
  va_end(ap);
  exit(1);
}

static void *xalloc(size_t n) {
  void *p = calloc(1, n);
  if (!p) die("out of memory");
  return p;
}

static char *xstrndup(const char *s, size_t n) {
  char *r = (char *)xalloc(n + 1);
  memcpy(r, s, n);
  r[n] = 0;
  return r;
}

static char *xstrdup2(const char *s) { return xstrndup(s, strlen(s)); }

/* strtoll under a portable name: _strtoi64 is MSVC-only. */
static I64 to_i64(const char *s) { return (I64)strtoll(s, NULL, 10); }

/* ------------------------------------------------------------------ */
/* lexer                                                               */
/* ------------------------------------------------------------------ */

typedef struct { const char *text; Tk kind; } Punct;

static const Punct kPunct[] = {
  {"<<=", T_SHL}, {">>=", T_SHR},
  {"++", T_INC}, {"--", T_DEC},
  {"+=", T_PLUSEQ}, {"-=", T_MINUSEQ}, {"*=", T_STAREQ},
  {"/=", T_SLASHEQ}, {"%=", T_PERCENTEQ},
  {"==", T_EQ}, {"!=", T_NE}, {"<=", T_LE}, {">=", T_GE},
  {"&&", T_ANDAND}, {"||", T_OROR}, {"<<", T_SHL}, {">>", T_SHR},
  {"->", T_ARROW}, {"::", T_DCOLON},
  {"(", T_LP}, {")", T_RP}, {"[", T_LB}, {"]", T_RB},
  {"{", T_LC}, {"}", T_RC},
  {";", T_SEMI}, {",", T_COMMA}, {"=", T_ASSIGN},
  {"?", T_QUESTION}, {":", T_COLON},
  {"+", T_PLUS}, {"-", T_MINUS}, {"*", T_STAR}, {"/", T_SLASH}, {"%", T_PERCENT},
  {"<", T_LT}, {">", T_GT}, {"!", T_NOT},
  {"&", T_AMP}, {"|", T_PIPE}, {"^", T_CARET}, {"~", T_TILDE},
  {".", T_DOT}
};

static void push_tok(Token t) {
  if (g_ntok % 256 == 0)
    g_tok = (Token *)realloc(g_tok, sizeof(Token) * (size_t)(g_ntok + 256));
  if (!g_tok) die("out of memory");
  g_tok[g_ntok++] = t;
}

static int hexval(int c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static void lex_all(const char *src, const char *filename) {
  int line = 1;
  const char *p = src;

  while (*p) {
    if (*p == '\n') { line++; p++; continue; }
    if (isspace((unsigned char)*p)) { p++; continue; }

    /* comments */
    if (p[0] == '/' && p[1] == '/') { while (*p && *p != '\n') p++; continue; }
    if (p[0] == '/' && p[1] == '*') {
      p += 2;
      while (*p && !(p[0] == '*' && p[1] == '/')) { if (*p == '\n') line++; p++; }
      if (*p) p += 2;
      continue;
    }

    /* preprocessor lines: skipped, including backslash continuations */
    if (*p == '#') {
      for (;;) {
        while (*p && *p != '\n') p++;
        if (*p == '\n' && p > src && p[-1] == '\\') { line++; p++; continue; }
        break;
      }
      continue;
    }

    /* line continuation */
    if (*p == '\\' && p[1] == '\n') { p += 2; line++; continue; }

    /* HolyC '@' prefix (address / directive marker): lexically transparent */
    if (*p == '@') { p++; continue; }

    /* HolyC dollar string: $...$ (ASCII art, and $LK,"x",A="y"$ links) */
    if (*p == '$') {
      const char *start = ++p;
      while (*p && *p != '$') { if (*p == '\n') line++; p++; }
      if (*p == '$') {
        Token t;
        t.kind = T_STR; t.line = line; t.f = 0;
        t.s = xstrndup(start, (size_t)(p - start));
        t.i = (I64)strlen(t.s);
        push_tok(t);
        p++;
      }
      continue;
    }

    /* string literal */
    if (*p == '"') {
      char *buf = (char *)xalloc(strlen(p) + 1);
      size_t n = 0;
      Token t;
      p++;
      while (*p && *p != '"') {
        if (*p == '\\' && p[1]) {
          p++;
          switch (*p) {
            case 'n': buf[n++] = '\n'; break;
            case 't': buf[n++] = '\t'; break;
            case 'r': buf[n++] = '\r'; break;
            case '0': buf[n++] = '\0'; break;
            case '\\': buf[n++] = '\\'; break;
            case '"': buf[n++] = '"'; break;
            default: buf[n++] = *p; break;
          }
          p++;
        } else {
          if (*p == '\n') line++;
          buf[n++] = *p++;
        }
      }
      if (*p != '"') die("%s:%d: unterminated string", filename, line);
      p++;
      buf[n] = 0;
      t.kind = T_STR; t.line = line; t.i = (I64)n; t.f = 0; t.s = buf;
      push_tok(t);
      continue;
    }

    /* char constant: 1..8 bytes packed little-endian, as HolyC's
     * TK_CHAR_CONST (Compiler/Lex.HC). 'AB' is 0x4241. */
    if (*p == '\'') {
      Token t;
      U64 v = 0;
      int n = 0;
      p++;
      while (*p && *p != '\'') {
        int ch;
        if (n >= 8)
          die("%s:%d: char constant limited to 8 characters", filename, line);
        if (*p == '\\') {
          p++;
          switch (*p) {
            case 'n':  ch = '\n'; p++; break;
            case 't':  ch = '\t'; p++; break;
            case 'r':  ch = '\r'; p++; break;
            case '0':  ch = 0;    p++; break;
            case '\\': ch = '\\'; p++; break;
            case '\'': ch = '\''; p++; break;
            case '"':  ch = '"';  p++; break;
            case 'x': case 'X':
              p++;
              ch = 0;
              if (hexval((unsigned char)*p) >= 0) { ch = hexval((unsigned char)*p); p++; }
              if (hexval((unsigned char)*p) >= 0) { ch = ch * 16 + hexval((unsigned char)*p); p++; }
              break;
            default: ch = (unsigned char)*p; if (*p) p++; break;
          }
        } else {
          ch = (unsigned char)*p++;
        }
        v |= (U64)(unsigned char)ch << (8 * n);
        n++;
      }
      if (*p != '\'')
        die("%s:%d: unterminated char constant", filename, line);
      p++;
      t.kind = T_CHAR; t.line = line; t.i = (I64)v; t.f = 0; t.s = NULL;
      push_tok(t);
      continue;
    }

    /* number: decimal, 0x hex, 0b binary, float */
    if (isdigit((unsigned char)*p)) {
      Token t;
      t.line = line; t.f = 0; t.s = NULL;
      if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        I64 v = 0;
        p += 2;
        while (hexval(*p) >= 0) { v = v * 16 + hexval(*p); p++; }
        t.kind = T_INT; t.i = v;
      } else if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) {
        I64 v = 0;
        p += 2;
        while (*p == '0' || *p == '1') { v = v * 2 + (*p - '0'); p++; }
        t.kind = T_INT; t.i = v;
      } else {
        const char *start = p;
        int isflt = 0;
        while (isdigit((unsigned char)*p)) p++;
        if (*p == '.' && isdigit((unsigned char)p[1])) {
          isflt = 1;
          p++;
          while (isdigit((unsigned char)*p)) p++;
        }
        if (*p == 'e' || *p == 'E') {
          isflt = 1;
          p++;
          if (*p == '+' || *p == '-') p++;
          while (isdigit((unsigned char)*p)) p++;
        }
        if (isflt) {
          t.kind = T_FLT;
          t.f = atof(start);
        } else {
          t.kind = T_INT;
          t.i = to_i64(start);
        }
      }
      push_tok(t);
      continue;
    }

    /* identifier / keyword */
    if (isalpha((unsigned char)*p) || *p == '_') {
      const char *start = p;
      Token t;
      while (isalnum((unsigned char)*p) || *p == '_') p++;
      t.kind = T_IDENT; t.line = line; t.i = 0; t.f = 0;
      t.s = xstrndup(start, (size_t)(p - start));
      push_tok(t);
      continue;
    }

    /* punctuation, longest match first */
    {
      size_t i;
      int matched = 0;
      for (i = 0; i < sizeof(kPunct) / sizeof(kPunct[0]); i++) {
        size_t n = strlen(kPunct[i].text);
        if (!strncmp(p, kPunct[i].text, n) && n > 1) {
          Token t;
          t.kind = kPunct[i].kind; t.line = line; t.i = 0; t.f = 0; t.s = NULL;
          push_tok(t);
          p += n;
          matched = 1;
          break;
        }
      }
      if (matched) continue;
      for (i = 0; i < sizeof(kPunct) / sizeof(kPunct[0]); i++) {
        if (strlen(kPunct[i].text) == 1 && *p == kPunct[i].text[0]) {
          Token t;
          t.kind = kPunct[i].kind; t.line = line; t.i = 0; t.f = 0; t.s = NULL;
          push_tok(t);
          p++;
          matched = 1;
          break;
        }
      }
      if (matched) continue;
    }

    die("%s:%d: unexpected character '%c'", filename, line, *p);
  }

  {
    Token t;
    t.kind = T_EOF; t.line = line; t.i = 0; t.f = 0; t.s = NULL;
    push_tok(t);
  }
}

static Token *cur(void) { return &g_tok[g_tpos]; }
static void advance(void) { if (g_tok[g_tpos].kind != T_EOF) g_tpos++; }

static int accept(Tk k) {
  if (cur()->kind == k) { advance(); return 1; }
  return 0;
}

static void expect(Tk k, const char *what) {
  if (!accept(k))
    die("line %d: expected %s", cur()->line, what);
}

static int is_ident(const char *s) {
  return cur()->kind == T_IDENT && !strcmp(cur()->s, s);
}

static int accept_ident(const char *s) {
  if (is_ident(s)) { advance(); return 1; }
  return 0;
}

/* ------------------------------------------------------------------ */
/* AST                                                                 */
/* ------------------------------------------------------------------ */

typedef enum {
  E_INT, E_FLT, E_STR, E_CHAR, E_ID, E_BIN, E_UN,
  E_CALL, E_ASSIGN, E_PREINC, E_PREDEC, E_POSTINC, E_POSTDEC
} Ek;

typedef struct Ex {
  Ek   k;
  int  line;
  I64  i;
  double f;
  char *s;        /* name or operator */
  struct Ex *l, *r;
  struct Ex *args;   /* call arguments */
  struct Ex *next;   /* list link */
} Ex;

typedef enum {
  S_BLOCK, S_EXPR, S_DECL, S_IF, S_WHILE, S_FOR, S_DO,
  S_RETURN, S_BREAK, S_CONTINUE, S_PRINT
} Sk;

typedef struct St {
  Sk   k;
  int  line;
  char *name;
  char *type;
  Ex  *e, *e2, *e3;
  struct St *body, *els, *init, *step, *next;
} St;

typedef struct Fun {
  char *name;
  char **params;
  char **param_types;
  int    nparams;
  St    *body;
  struct Fun *next;
} Fun;

static Fun *g_funs;
static St  *g_top;

static const char *kTypes[] = {
  "U0", "I0", "U8", "I8", "U16", "I16", "U32", "I32",
  "U64", "I64", "F64", "Bool", "char", NULL
};

static int is_type_name(const char *s) {
  int i;
  for (i = 0; kTypes[i]; i++) if (!strcmp(kTypes[i], s)) return 1;
  return 0;
}

static int is_type_tok(void) {
  return cur()->kind == T_IDENT && is_type_name(cur()->s);
}

static Ex *new_ex(Ek k, int line) {
  Ex *e = (Ex *)xalloc(sizeof(Ex));
  e->k = k;
  e->line = line;
  return e;
}

static St *new_st(Sk k, int line) {
  St *s = (St *)xalloc(sizeof(St));
  s->k = k;
  s->line = line;
  return s;
}

/* ------------------------------------------------------------------ */
/* parser                                                              */
/* ------------------------------------------------------------------ */

static Ex *parse_assign(void);
static Ex *parse_expr(void);
static St *parse_stmt(void);
static St *parse_block(void);

static Ex *parse_primary(void) {
  Ex *e;
  Token *t = cur();

  switch (t->kind) {
    case T_INT:
      e = new_ex(E_INT, t->line);
      e->i = t->i;
      advance();
      return e;
    case T_FLT:
      e = new_ex(E_FLT, t->line);
      e->f = t->f;
      advance();
      return e;
    case T_CHAR:
      e = new_ex(E_CHAR, t->line);
      e->i = t->i;
      advance();
      return e;
    case T_STR:
      e = new_ex(E_STR, t->line);
      e->s = t->s;
      advance();
      return e;
    case T_IDENT:
      /* HolyC constants, not variables */
      if (!strcmp(t->s, "TRUE")) {
        e = new_ex(E_INT, t->line);
        e->i = 1;
        advance();
        return e;
      }
      if (!strcmp(t->s, "FALSE") || !strcmp(t->s, "NULL")) {
        e = new_ex(E_INT, t->line);
        e->i = 0;
        advance();
        return e;
      }
      e = new_ex(E_ID, t->line);
      e->s = t->s;
      advance();
      if (cur()->kind == T_LP) {
        Ex *call = new_ex(E_CALL, t->line), **tail;
        advance();
        call->l = e;
        tail = &call->args;
        if (cur()->kind != T_RP) {
          for (;;) {
            *tail = parse_assign();
            tail = &(*tail)->next;
            if (!accept(T_COMMA)) break;
          }
        }
        expect(T_RP, "')' after call arguments");
        return call;
      }
      return e;
    case T_LP:
      advance();
      e = parse_expr();
      expect(T_RP, "')'");
      return e;
    default:
      die("line %d: unexpected token in expression", t->line);
  }
}

static Ex *parse_unary(void) {
  Ex *e;
  int line = cur()->line;

  if (accept(T_MINUS)) { e = new_ex(E_UN, line); e->s = "-"; e->l = parse_unary(); return e; }
  if (accept(T_PLUS))  { return parse_unary(); }
  if (accept(T_NOT))   { e = new_ex(E_UN, line); e->s = "!"; e->l = parse_unary(); return e; }
  if (accept(T_TILDE)) { e = new_ex(E_UN, line); e->s = "~"; e->l = parse_unary(); return e; }

  if (accept(T_INC)) {
    e = new_ex(E_PREINC, line);
    e->l = parse_unary();
    return e;
  }
  if (accept(T_DEC)) {
    e = new_ex(E_PREDEC, line);
    e->l = parse_unary();
    return e;
  }

  e = parse_primary();
  for (;;) {
    if (cur()->kind == T_INC) { Ex *p = new_ex(E_POSTINC, line); advance(); p->l = e; e = p; continue; }
    if (cur()->kind == T_DEC) { Ex *p = new_ex(E_POSTDEC, line); advance(); p->l = e; e = p; continue; }
    break;
  }
  return e;
}

typedef struct { Tk kind; const char *op; int prec; } OpInfo;

static const OpInfo kOps[] = {
  {T_STAR, "*", 10}, {T_SLASH, "/", 10}, {T_PERCENT, "%", 10},
  {T_PLUS, "+", 9}, {T_MINUS, "-", 9},
  {T_SHL, "<<", 8}, {T_SHR, ">>", 8},
  {T_LT, "<", 7}, {T_LE, "<=", 7}, {T_GT, ">", 7}, {T_GE, ">=", 7},
  {T_EQ, "==", 6}, {T_NE, "!=", 6},
  {T_AMP, "&", 5}, {T_CARET, "^", 4}, {T_PIPE, "|", 3},
  {T_ANDAND, "&&", 2}, {T_OROR, "||", 1},
  {T_EOF, NULL, 0}
};

static Ex *parse_bin(int minprec) {
  Ex *l = parse_unary();
  for (;;) {
    int i, prec = 0;
    const char *op = NULL;
    for (i = 0; kOps[i].op; i++)
      if (kOps[i].kind == cur()->kind) { prec = kOps[i].prec; op = kOps[i].op; break; }
    if (!op || prec < minprec) break;
    {
      int line = cur()->line;
      Ex *e;
      advance();
      e = new_ex(E_BIN, line);
      e->s = (char *)op;
      e->l = l;
      e->r = parse_bin(prec + 1);
      l = e;
    }
  }
  return l;
}

static Ex *parse_assign(void) {
  Ex *l = parse_bin(1);
  Tk k = cur()->kind;
  if (k == T_ASSIGN || k == T_PLUSEQ || k == T_MINUSEQ || k == T_STAREQ ||
      k == T_SLASHEQ || k == T_PERCENTEQ) {
    Ex *e = new_ex(E_ASSIGN, cur()->line);
    switch (k) {
      case T_ASSIGN:    e->s = "="; break;
      case T_PLUSEQ:    e->s = "+="; break;
      case T_MINUSEQ:   e->s = "-="; break;
      case T_STAREQ:    e->s = "*="; break;
      case T_SLASHEQ:   e->s = "/="; break;
      default:          e->s = "%="; break;
    }
    advance();
    e->l = l;
    e->r = parse_assign();
    return e;
  }
  return l;
}

static Ex *parse_expr(void) { return parse_assign(); }

/* Parse "Type *name" and return the declarator name. */
static char *parse_declarator(const char *type) {
  char *name;
  (void)type;
  while (accept(T_STAR)) { }
  if (cur()->kind != T_IDENT) die("line %d: expected a name", cur()->line);
  name = cur()->s;
  advance();
  return name;
}

static St *parse_decl(const char *type) {
  St *head = new_st(S_DECL, cur()->line), **tail = &head->body;
  for (;;) {
    St *d = new_st(S_DECL, cur()->line);
    d->type = xstrdup2(type);
    d->name = parse_declarator(type);
    if (accept(T_ASSIGN)) d->e = parse_assign();
    *tail = d;
    tail = &d->body;
    if (!accept(T_COMMA)) break;
  }
  expect(T_SEMI, "';' after declaration");
  return head;
}

static St *parse_block(void) {
  St *b = new_st(S_BLOCK, cur()->line), **tail = &b->body;
  expect(T_LC, "'{'");
  while (cur()->kind != T_RC && cur()->kind != T_EOF) {
    *tail = parse_stmt();
    tail = &(*tail)->next;
  }
  expect(T_RC, "'}'");
  return b;
}

static St *parse_stmt(void) {
  int line = cur()->line;

  if (cur()->kind == T_LC) return parse_block();

  if (accept(T_SEMI)) return new_st(S_BLOCK, line);   /* empty statement */

  if (is_type_tok()) {
    char *type = cur()->s;
    advance();
    return parse_decl(type);
  }

  if (accept_ident("if")) {
    St *s = new_st(S_IF, line);
    expect(T_LP, "'(' after if");
    s->e = parse_expr();
    expect(T_RP, "')' after if condition");
    s->body = parse_stmt();
    if (accept_ident("else")) s->els = parse_stmt();
    return s;
  }

  if (accept_ident("while")) {
    St *s = new_st(S_WHILE, line);
    expect(T_LP, "'(' after while");
    s->e = parse_expr();
    expect(T_RP, "')' after while condition");
    s->body = parse_stmt();
    return s;
  }

  if (accept_ident("do")) {
    St *s = new_st(S_DO, line);
    s->body = parse_stmt();
    if (!accept_ident("while")) die("line %d: expected 'while' after do-body", cur()->line);
    expect(T_LP, "'(' after while");
    s->e = parse_expr();
    expect(T_RP, "')' after do-while condition");
    expect(T_SEMI, "';' after do-while");
    return s;
  }

  if (accept_ident("for")) {
    St *s = new_st(S_FOR, line);
    expect(T_LP, "'(' after for");
    if (cur()->kind != T_SEMI) {
      if (is_type_tok()) {
        char *type = cur()->s;
        advance();
        s->init = parse_decl(type);
      } else {
        s->init = new_st(S_EXPR, cur()->line);
        s->init->e = parse_expr();
        expect(T_SEMI, "';' in for-init");
      }
    } else {
      advance();
    }
    if (cur()->kind != T_SEMI) s->e = parse_expr();
    expect(T_SEMI, "';' in for-condition");
    if (cur()->kind != T_RP) {
      s->step = new_st(S_EXPR, cur()->line);
      s->step->e = parse_expr();
    }
    expect(T_RP, "')' after for");
    s->body = parse_stmt();
    return s;
  }

  if (accept_ident("return")) {
    St *s = new_st(S_RETURN, line);
    if (cur()->kind != T_SEMI) s->e = parse_expr();
    expect(T_SEMI, "';' after return");
    return s;
  }

  if (accept_ident("break")) {
    St *s = new_st(S_BREAK, line);
    expect(T_SEMI, "';' after break");
    return s;
  }

  if (accept_ident("continue")) {
    St *s = new_st(S_CONTINUE, line);
    expect(T_SEMI, "';' after continue");
    return s;
  }

  /* HolyC: a statement beginning with a string literal prints it.
   *   "Hello\n";            -> Print("Hello\n");
   *   "%d\n",x;             -> Print("%d\n",x);
   */
  if (cur()->kind == T_STR) {
    St *s = new_st(S_PRINT, line);
    Ex **tail = &s->e;
    *tail = parse_assign();
    tail = &(*tail)->next;
    while (accept(T_COMMA)) {
      *tail = parse_assign();
      tail = &(*tail)->next;
    }
    expect(T_SEMI, "';' after print statement");
    return s;
  }

  {
    St *s = new_st(S_EXPR, line);
    s->e = parse_expr();
    expect(T_SEMI, "';' after expression");
    return s;
  }
}

static void parse_program(void) {
  St **top_tail = &g_top;

  while (cur()->kind != T_EOF) {
    if (accept(T_SEMI)) continue;

    if (is_type_tok()) {
      int save = g_tpos;
      advance();

      /* function definition: Type Name ( ... ) { */
      if (cur()->kind == T_IDENT) {
        int save2 = g_tpos;
        char *name = cur()->s;
        advance();        if (cur()->kind == T_LP) {
          Fun *f = (Fun *)xalloc(sizeof(Fun));
          f->name = name;
          advance();
          if (cur()->kind != T_RP) {
            for (;;) {
              const char *ptype = "I64";
              /* skip and record the parameter type: I64 n, U8 *st */
              if (cur()->kind == T_IDENT &&
                  (g_tok[g_tpos + 1].kind == T_IDENT || g_tok[g_tpos + 1].kind == T_STAR)) {
                ptype = cur()->s;
                advance();
              }
              while (accept(T_STAR)) { }
              if (cur()->kind != T_IDENT) die("line %d: expected parameter name", cur()->line);
              f->params = (char **)realloc(f->params, sizeof(char *) * (size_t)(f->nparams + 1));
              f->param_types = (char **)realloc(f->param_types, sizeof(char *) * (size_t)(f->nparams + 1));
              f->param_types[f->nparams] = xstrdup2(ptype);
              f->params[f->nparams++] = cur()->s;
              advance();
              if (!accept(T_COMMA)) break;
            }
          }
          expect(T_RP, "')' after parameters");
          if (cur()->kind == T_LC) {
            f->body = parse_block();
            f->next = g_funs;
            g_funs = f;
            continue;
          }
          die("line %d: function '%s' has no body (prototypes are not supported)", cur()->line, name);
        }
        g_tpos = save2;
      }
      g_tpos = save;
    }

    {
      St *s = parse_stmt();
      *top_tail = s;
      top_tail = &s->next;
    }
  }
}

/* ------------------------------------------------------------------ */
/* values and scopes                                                    */
/* ------------------------------------------------------------------ */

typedef enum { V_INT, V_FLT, V_STR, V_VOID } Vk;

typedef struct {
  Vk   k;
  I64  i;
  double f;
  char *s;
} Val;

typedef struct { char *name; Val v; } Var;

typedef struct Scope {
  Var *v;
  int  n, cap;
  struct Scope *up;
} Scope;

typedef enum { C_OK = 0, C_RETURN, C_BREAK, C_CONTINUE } Ctl;

typedef struct {
  Scope *sc;
  Ctl    ctl;
  Val    ret;
  int    depth;
} Interp;

static Val v_int(I64 i)   { Val v; v.k = V_INT; v.i = i; v.f = (double)i; v.s = NULL; return v; }
static Val v_flt(double f){ Val v; v.k = V_FLT; v.f = f; v.i = (I64)f;  v.s = NULL; return v; }
static Val v_str(char *s) { Val v; v.k = V_STR; v.s = s; v.i = 0; v.f = 0; return v; }
static Val v_void(void)   { Val v; v.k = V_VOID; v.i = 0; v.f = 0; v.s = NULL; return v; }

static int truthy(Val v) {
  switch (v.k) {
    case V_INT: return v.i != 0;
    case V_FLT: return v.f != 0;
    case V_STR: return v.s != NULL;
    default: return 0;
  }
}

static double to_f(Val v) { return v.k == V_FLT ? v.f : (double)v.i; }
static I64    to_i(Val v) { return v.k == V_FLT ? (I64)v.f : v.i; }

static Var *scope_find(Scope *sc, const char *name) {
  for (; sc; sc = sc->up) {
    int i;
    for (i = sc->n - 1; i >= 0; i--)
      if (!strcmp(sc->v[i].name, name)) return &sc->v[i];
  }
  return NULL;
}

static Var *scope_declare(Scope *sc, const char *name) {
  if (sc->n == sc->cap) {
    sc->cap = sc->cap ? sc->cap * 2 : 16;
    sc->v = (Var *)realloc(sc->v, sizeof(Var) * (size_t)sc->cap);
    if (!sc->v) die("out of memory");
  }
  sc->v[sc->n].name = xstrdup2(name);
  sc->v[sc->n].v = v_int(0);
  return &sc->v[sc->n++];
}

static Fun *find_fun(const char *name) {
  Fun *f;
  for (f = g_funs; f; f = f->next)
    if (!strcmp(f->name, name)) return f;
  return NULL;
}

/* ------------------------------------------------------------------ */
/* printing (HolyC has no printf in the language; Print is a builtin)   */
/* ------------------------------------------------------------------ */

static void print_vals(Val *v, int n) {
  const char *fmt;
  int ai = 1;

  if (n < 1 || v[0].k != V_STR) { printf("\n"); return; }
  fmt = v[0].s;

  while (*fmt) {
    if (*fmt != '%') { putchar(*fmt++); continue; }
    if (fmt[1] == '%') { putchar('%'); fmt += 2; continue; }

    {
      char base[32];
      int si = 0;
      const char *start = fmt++;
      while (*fmt && strchr("-+ #0.123456789", *fmt) && si < 24) fmt++;
      if (!*fmt) break;
      memcpy(base, start, (size_t)(fmt - start));
      base[fmt - start] = 0;
      {
        char conv = *fmt++;
        char full[48];
        long long iv = (long long)(ai < n ? to_i(v[ai]) : 0);
        double    dv = (ai < n ? to_f(v[ai]) : 0.0);
        switch (conv) {
          case 'd': case 'i': case 'u': case 'x': case 'X':
            snprintf(full, sizeof(full), "%sll%c", base, conv);
            printf(full, iv);
            ai++;
            break;
          case 'c':
            snprintf(full, sizeof(full), "%s%c", base, conv);
            printf(full, (int)iv);
            ai++;
            break;
          case 'f': case 'g': case 'e': case 'E': case 'G':
            snprintf(full, sizeof(full), "%s%c", base, conv);
            printf(full, dv);
            ai++;
            break;
          case 's':
            snprintf(full, sizeof(full), "%s%c", base, conv);
            printf(full, (ai < n && v[ai].k == V_STR) ? v[ai].s : "");
            ai++;
            break;
          default:
            putchar('%');
            putchar(conv);
            break;
        }
      }
    }
  }
}

/* ------------------------------------------------------------------ */
/* interpreter                                                         */
/* ------------------------------------------------------------------ */

static Val eval(Interp *in, Ex *e);
static void exec(Interp *in, St *s);
static void exec_list(Interp *in, St *s);

static int is_builtin(const char *name) {
  static const char *b[] = {
    "Print", "PutChars", "Sin", "Cos", "Tan", "ATan", "Sqrt", "Abs",
    "Floor", "Ceil", "Pow", "StrLen", "ToUpper", "ToI64", "ToF64", NULL
  };
  int i;
  for (i = 0; b[i]; i++) if (!strcmp(b[i], name)) return 1;
  return 0;
}

static Val call_builtin(Interp *in, const char *name, Ex *args) {
  Val argv[16];
  int argc = 0;
  Ex *a;

  for (a = args; a && argc < 16; a = a->next) argv[argc++] = eval(in, a);

  if (!strcmp(name, "Print")) { print_vals(argv, argc); return v_void(); }
  if (!strcmp(name, "PutChars")) {
    if (argc > 0 && argv[0].k == V_STR) fputs(argv[0].s, stdout);
    return v_void();
  }
  if (!strcmp(name, "StrLen")) {
    return v_int((argc > 0 && argv[0].k == V_STR) ? (I64)strlen(argv[0].s) : 0);
  }
  if (!strcmp(name, "ToUpper")) {
    char *s = xstrdup2((argc > 0 && argv[0].k == V_STR) ? argv[0].s : "");
    int i;
    for (i = 0; s[i]; i++) s[i] = (char)toupper((unsigned char)s[i]);
    return v_str(s);
  }
  if (!strcmp(name, "ToI64")) return v_int(argc ? to_i(argv[0]) : 0);
  if (!strcmp(name, "ToF64")) return v_flt(argc ? to_f(argv[0]) : 0.0);
  if (!strcmp(name, "Abs")) {
    if (argc && argv[0].k == V_FLT) return v_flt(fabs(argv[0].f));
    return v_int(argc ? llabs(argv[0].i) : 0);
  }
  if (!strcmp(name, "Sin"))  return v_flt(sin(argc ? to_f(argv[0]) : 0));
  if (!strcmp(name, "Cos"))  return v_flt(cos(argc ? to_f(argv[0]) : 0));
  if (!strcmp(name, "Tan"))  return v_flt(tan(argc ? to_f(argv[0]) : 0));
  if (!strcmp(name, "ATan")) return v_flt(atan(argc ? to_f(argv[0]) : 0));
  if (!strcmp(name, "Sqrt")) return v_flt(sqrt(argc ? to_f(argv[0]) : 0));
  if (!strcmp(name, "Floor")) return v_flt(floor(argc ? to_f(argv[0]) : 0));
  if (!strcmp(name, "Ceil"))  return v_flt(ceil(argc ? to_f(argv[0]) : 0));
  if (!strcmp(name, "Pow"))   return v_flt(pow(argc > 0 ? to_f(argv[0]) : 0, argc > 1 ? to_f(argv[1]) : 0));

  die("unknown builtin '%s'", name);
}

static Val call_user(Interp *in, Fun *f, Ex *args) {
  Scope local;
  Ex *a;
  int i = 0;
  Val res = v_void();

  memset(&local, 0, sizeof(local));
  local.up = in->sc;

  for (a = args; a; a = a->next) {
    Var *v;
    if (i >= f->nparams) break;
    v = scope_declare(&local, f->params[i]);
    v->v = eval(in, a);
    i++;
  }
  while (i < f->nparams) {
    Var *v = scope_declare(&local, f->params[i++]);
    v->v = v_int(0);
  }

  if (++in->depth > 2000) die("stack depth exceeded (runaway recursion?)");

  {
    Scope *saved = in->sc;
    Ctl savedctl = in->ctl;
    in->sc = &local;
    in->ctl = C_OK;
    if (f->body)
      exec_list(in, f->body->body);
    if (in->ctl == C_RETURN) res = in->ret;
    in->ctl = savedctl;
    in->sc = saved;
  }

  in->depth--;
  return res;
}

static Val eval(Interp *in, Ex *e) {
  if (!e) return v_void();

  switch (e->k) {
    case E_INT:  return v_int(e->i);
    case E_FLT:  return v_flt(e->f);
    case E_CHAR: return v_int(e->i);
    case E_STR:  return v_str(e->s);

    case E_ID: {
      Var *v = scope_find(in->sc, e->s);
      if (!v) die("line %d: undefined variable '%s'", e->line, e->s);
      return v->v;
    }

    case E_ASSIGN: {
      Val rhs = eval(in, e->r);
      Var *v = scope_find(in->sc, e->l->s);
      if (!v) die("line %d: assignment to undefined '%s'", e->line, e->l->s ? e->l->s : "?");
      if (e->s[0] == '=' && e->s[1] == 0) {
        v->v = rhs;
      } else {
        Val old = v->v;
        Val tmp;
        tmp.k = (old.k == V_FLT || rhs.k == V_FLT) ? V_FLT : V_INT;
        switch (e->s[0]) {
          case '+': tmp.f = to_f(old) + to_f(rhs); tmp.i = to_i(old) + to_i(rhs); break;
          case '-': tmp.f = to_f(old) - to_f(rhs); tmp.i = to_i(old) - to_i(rhs); break;
          case '*': tmp.f = to_f(old) * to_f(rhs); tmp.i = to_i(old) * to_i(rhs); break;
          case '/':
            if (old.k != V_FLT && rhs.k != V_FLT && rhs.i == 0)
              die("line %d: division by zero", e->line);
            tmp.f = to_f(old) / to_f(rhs); tmp.i = to_i(old) / to_i(rhs); break;
          default:
            if (to_i(rhs) == 0) die("line %d: modulo by zero", e->line);
            tmp.f = (double)(to_i(old) % to_i(rhs)); tmp.i = to_i(old) % to_i(rhs); break;
        }
        v->v = tmp;
      }
      return v->v;
    }

    case E_PREINC: case E_PREDEC: case E_POSTINC: case E_POSTDEC: {
      Var *v = scope_find(in->sc, e->l->s);
      Val old;
      int inc = (e->k == E_PREINC || e->k == E_POSTINC) ? 1 : -1;
      if (!v) die("line %d: ++/-- on undefined '%s'", e->line, e->l->s ? e->l->s : "?");
      old = v->v;
      if (old.k == V_FLT) v->v.f += inc; else v->v.i += inc;
      return (e->k == E_PREINC || e->k == E_PREDEC) ? v->v : old;
    }

    case E_UN: {
      Val a = eval(in, e->l);
      if (e->s[0] == '-') return a.k == V_FLT ? v_flt(-a.f) : v_int(-a.i);
      if (e->s[0] == '!') return v_int(!truthy(a));
      return v_int(~to_i(a));
    }

    case E_BIN: {
      /* short circuit */
      if (e->s[0] == '&' && e->s[1] == '&')
        return v_int(truthy(eval(in, e->l)) && truthy(eval(in, e->r)));
      if (e->s[0] == '|' && e->s[1] == '|')
        return v_int(truthy(eval(in, e->l)) || truthy(eval(in, e->r)));

      {
        Val a = eval(in, e->l);
        Val b = eval(in, e->r);
        int flt = (a.k == V_FLT || b.k == V_FLT);

        if (!strcmp(e->s, "+")) return flt ? v_flt(to_f(a) + to_f(b)) : v_int(a.i + b.i);
        if (!strcmp(e->s, "-")) return flt ? v_flt(to_f(a) - to_f(b)) : v_int(a.i - b.i);
        if (!strcmp(e->s, "*")) return flt ? v_flt(to_f(a) * to_f(b)) : v_int(a.i * b.i);
        if (!strcmp(e->s, "/")) {
          if (!flt && b.i == 0) die("line %d: division by zero", e->line);
          return flt ? v_flt(to_f(a) / to_f(b)) : v_int(a.i / b.i);
        }
        if (!strcmp(e->s, "%")) {
          if (b.i == 0) die("line %d: modulo by zero", e->line);
          return v_int(a.i % b.i);
        }
        if (!strcmp(e->s, "<<")) return v_int(a.i << b.i);
        if (!strcmp(e->s, ">>")) return v_int(a.i >> b.i);
        if (!strcmp(e->s, "&"))  return v_int(a.i & b.i);
        if (!strcmp(e->s, "|"))  return v_int(a.i | b.i);
        if (!strcmp(e->s, "^"))  return v_int(a.i ^ b.i);
        if (!strcmp(e->s, "==")) return v_int(flt ? to_f(a) == to_f(b) : a.i == b.i);
        if (!strcmp(e->s, "!=")) return v_int(flt ? to_f(a) != to_f(b) : a.i != b.i);
        if (!strcmp(e->s, "<"))  return v_int(flt ? to_f(a) < to_f(b) : a.i < b.i);
        if (!strcmp(e->s, "<=")) return v_int(flt ? to_f(a) <= to_f(b) : a.i <= b.i);
        if (!strcmp(e->s, ">"))  return v_int(flt ? to_f(a) > to_f(b) : a.i > b.i);
        if (!strcmp(e->s, ">=")) return v_int(flt ? to_f(a) >= to_f(b) : a.i >= b.i);
        die("line %d: unsupported operator '%s'", e->line, e->s);
      }
    }

    case E_CALL: {
      const char *name = e->l->s;
      Fun *f;
      if (!strcmp(name, "Print") || is_builtin(name)) return call_builtin(in, name, e->args);
      f = find_fun(name);
      if (!f) die("line %d: undefined function '%s'", e->line, name);
      return call_user(in, f, e->args);
    }

    default:
      die("line %d: cannot evaluate expression", e->line);
  }
}

static void exec(Interp *in, St *s) {
  if (!s || in->ctl != C_OK) return;
  {
    switch (s->k) {
      case S_BLOCK:
        exec_list(in, s->body);
        break;

      case S_DECL: {
        St *d;
        for (d = s->body; d; d = d->body) {
          Var *v = scope_declare(in->sc, d->name);
          if (d->e) v->v = eval(in, d->e);
          else if (d->type && !strcmp(d->type, "F64")) v->v = v_flt(0.0);
        }
        break;
      }

      case S_EXPR:
        eval(in, s->e);
        break;

      case S_PRINT: {
        Val argv[16];
        int argc = 0;
        Ex *a;
        for (a = s->e; a && argc < 16; a = a->next) argv[argc++] = eval(in, a);
        print_vals(argv, argc);
        break;
      }

      case S_IF:
        if (truthy(eval(in, s->e))) exec(in, s->body);
        else if (s->els) exec(in, s->els);
        break;

      case S_WHILE:
        while (in->ctl == C_OK && truthy(eval(in, s->e))) {
          exec(in, s->body);
          if (in->ctl == C_BREAK) in->ctl = C_OK;
          else if (in->ctl == C_CONTINUE) in->ctl = C_OK;
        }
        break;

      case S_DO:
        do {
          exec(in, s->body);
          if (in->ctl == C_BREAK) { in->ctl = C_OK; break; }
          if (in->ctl == C_CONTINUE) in->ctl = C_OK;
        } while (in->ctl == C_OK && truthy(eval(in, s->e)));
        break;

      case S_FOR: {
        Scope loop;
        memset(&loop, 0, sizeof(loop));
        loop.up = in->sc;
        in->sc = &loop;
        if (s->init) exec(in, s->init);
        while (in->ctl == C_OK && (!s->e || truthy(eval(in, s->e)))) {
          exec(in, s->body);
          if (in->ctl == C_BREAK) { in->ctl = C_OK; break; }
          if (in->ctl == C_CONTINUE) in->ctl = C_OK;
          if (s->step) eval(in, s->step->e);
        }
        in->sc = loop.up;
        break;
      }

      case S_RETURN:
        in->ret = s->e ? eval(in, s->e) : v_void();
        in->ctl = C_RETURN;
        break;

      case S_BREAK:    in->ctl = C_BREAK; break;
      case S_CONTINUE: in->ctl = C_CONTINUE; break;
    }
  }
}

static void exec_list(Interp *in, St *s) {
  for (; s && in->ctl == C_OK; s = s->next) exec(in, s);
}

/* ------------------------------------------------------------------ */
/* x86-64 JIT: whole functions                                         */
/* ------------------------------------------------------------------ */
/*
 * Every JIT-able HolyC function is compiled to machine code in the arena and
 * then called directly. The interpreter stays as the reference implementation
 * and as the fallback for functions the code generator does not cover.
 *
 * Calling convention: generated code uses the HOST ABI internally (Microsoft
 * x64 or SysV), not HolyC's stack convention. That is what makes calls to
 * other compiled functions a single `call rax`, and it is why the interpreter
 * can never be called from JIT'd code - JIT-ability is therefore transitive.
 */

#define R_AX 0
#define R_CX 1
#define R_DX 2
#define R_SP 4
#define R_BP 5
#define R_SI 6
#define R_DI 7
#define R_R8 8
#define R_R9 9

typedef struct { U8 *p; I64 n; } Emit;

static void em(Emit *e, U8 b) { e->p[e->n++] = b; }
static void em32(Emit *e, I32 v) { int i; for (i = 0; i < 4; i++) em(e, (U8)((U32)v >> (8 * i))); }
static void em64v(Emit *e, I64 v) { int i; for (i = 0; i < 8; i++) em(e, (U8)((U64)v >> (8 * i))); }

static void em_rex(Emit *e, int w, int r, int b) {
  U8 v = (U8)(0x40 | (w ? 8 : 0) | ((r & 8) ? 4 : 0) | ((b & 8) ? 1 : 0));
  if (v != 0x40) em(e, v);
}

static void mov_r_imm64(Emit *e, int reg, I64 v) {
  em_rex(e, 1, 0, reg);
  em(e, (U8)(0xB8 + (reg & 7)));
  em64v(e, v);
}

/* [rbp - 8*(slot+1)] = reg */
static void mov_mem_r(Emit *e, int slot, int reg) {
  em_rex(e, 1, reg, 0);
  em(e, 0x89);
  em(e, (U8)(0x85 | ((reg & 7) << 3)));
  em32(e, (I32)(-8 * (slot + 1)));
}

/* reg = [rbp - 8*(slot+1)] */
static void mov_r_mem(Emit *e, int reg, int slot) {
  em_rex(e, 1, reg, 0);
  em(e, 0x8B);
  em(e, (U8)(0x85 | ((reg & 7) << 3)));
  em32(e, (I32)(-8 * (slot + 1)));
}

static void mov_mem_imm32(Emit *e, int slot, I32 v) {
  em_rex(e, 1, 0, 0);
  em(e, 0xC7);
  em(e, 0x85);
  em32(e, (I32)(-8 * (slot + 1)));
  em32(e, v);
}

static void jmp_rel32(Emit *e, int *at) { em(e, 0xE9); *at = (int)e->n; em32(e, 0); }
static void jcc_rel32(Emit *e, U8 cc, int *at) { em(e, 0x0F); em(e, (U8)(0x80 | cc)); *at = (int)e->n; em32(e, 0); }
static void patch_rel32(Emit *e, int at, int target) {
  I32 rel = (I32)(target - (at + 4));
  memcpy(e->p + at, &rel, 4);
}

#define MAX_SLOTS   512
#define MAX_LABELS  256
#define MAX_JMPS    1024
#define MAX_LOOPS   32

typedef struct JC {
  Emit e;
  Fun *f;
  int  nslots;
  char *names[MAX_SLOTS];
  int  depth, max_depth;
  int  nlabels;
  int  label_off[MAX_LABELS];
  int  jmp_at[MAX_JMPS], jmp_lbl[MAX_JMPS], njmp;
  int  brk[MAX_LOOPS], cont[MAX_LOOPS], nloop;
  int  frame_at;
  int  failed;
} JC;

static struct { I64 at; Fun *callee; } g_fix[4096];
static int g_nfix;

static struct { Fun *f; U8 *entry; I64 size; } g_code[512];
static int g_ncode;

static int jc_find(JC *j, const char *n) {
  int i;
  for (i = 0; i < j->nslots; i++)
    if (j->names[i] && !strcmp(j->names[i], n)) return i;
  return -1;
}

static int jc_declare(JC *j, const char *n) {
  if (j->nslots >= MAX_SLOTS) { j->failed = 1; return -1; }
  j->names[j->nslots] = xstrdup2(n);
  return j->nslots++;
}

static int new_label(JC *j) {
  if (j->nlabels >= MAX_LABELS) { j->failed = 1; return 0; }
  j->label_off[j->nlabels] = -1;
  return j->nlabels++;
}

static void bind_label(JC *j, int L) {
  int i;
  j->label_off[L] = (int)j->e.n;
  for (i = 0; i < j->njmp; i++)
    if (j->jmp_lbl[i] == L && j->jmp_at[i] >= 0) {
      patch_rel32(&j->e, j->jmp_at[i], (int)j->e.n);
      j->jmp_at[i] = -1;
    }
}

static void emit_jmp(JC *j, int L) {
  int at;
  if (j->label_off[L] >= 0) {            /* backward jump: patch now */
    jmp_rel32(&j->e, &at);
    patch_rel32(&j->e, at, j->label_off[L]);
  } else {
    jmp_rel32(&j->e, &at);
    if (j->njmp < MAX_JMPS) { j->jmp_at[j->njmp] = at; j->jmp_lbl[j->njmp] = L; j->njmp++; }
    else j->failed = 1;
  }
}

static void emit_jcc(JC *j, U8 cc, int L) {
  int at;
  jcc_rel32(&j->e, cc, &at);
  if (j->label_off[L] >= 0) patch_rel32(&j->e, at, j->label_off[L]);
  else if (j->njmp < MAX_JMPS) { j->jmp_at[j->njmp] = at; j->jmp_lbl[j->njmp] = L; j->njmp++; }
  else j->failed = 1;
}

static void jc_expr(JC *j, Ex *x);
static void jc_stmt(JC *j, St *s);

static int argreg(int i) {
#ifdef _WIN32
  static const int r[] = { R_CX, R_DX, R_R8, R_R9 };
#else
  static const int r[] = { R_DI, R_SI, R_DX, R_CX };
#endif
  return r[i & 3];
}

/* emit: call host/runtime function with (const char *fmt, I64 value) */
static void emit_put(JC *j, void *fn, const char *piece) {
  /* value is in rax from the caller; move it to the second argument register */
#ifdef _WIN32
  em_rex(&j->e, 1, 0, R_DX);
  em(&j->e, 0x89); em(&j->e, 0xC2);          /* mov rdx, rax */
#else
  em_rex(&j->e, 1, 0, R_SI);
  em(&j->e, 0x89); em(&j->e, 0xC6);          /* mov rsi, rax */
#endif
  mov_r_imm64(&j->e, argreg(0), (I64)(U8 *)piece);
  mov_r_imm64(&j->e, R_AX, (I64)fn);
  em(&j->e, 0xFF); em(&j->e, 0xD0);          /* call rax */
}

void hc_put_lit(const char *s) { fputs(s, stdout); }
void hc_put_i64(const char *fmt, long long v) { printf(fmt, v); }
void hc_put_str(const char *fmt, const char *s) { printf(fmt, s ? s : ""); }
void hc_put_char(const char *fmt, long long v) { printf(fmt, (int)v); }

static void emit_put_lit(JC *j, const char *s) {
  mov_r_imm64(&j->e, argreg(0), (I64)(U8 *)s);
  mov_r_imm64(&j->e, R_AX, (I64)(void *)hc_put_lit);
  em(&j->e, 0xFF); em(&j->e, 0xD0);
}

static char *hc_join2(const char *a, const char *b) {
  size_t n = strlen(a) + strlen(b) + 1;
  char *r = (char *)xalloc(n);
  snprintf(r, n, "%s%s", a, b);
  return r;
}

static void jc_print(JC *j, St *s) {
  Ex *first = s->e, *av;
  const char *p;
  char lit[512];
  int ln = 0;

  if (!first || first->k != E_STR) { j->failed = 1; return; }
  av = first->next;
  p = first->s;

  while (*p) {
    if (p[0] == '%' && p[1] == '%') { lit[ln++] = '%'; p += 2; continue; }

    if (*p == '%') {
      const char *start = p;
      char conv;
      char *piece;

      if (ln) { lit[ln] = 0; emit_put_lit(j, xstrdup2(lit)); ln = 0; }

      p++;
      while (*p && strchr("-+ #0.123456789", *p)) p++;
      if (!*p) break;
      conv = *p++;

      if (!av) { j->failed = 1; return; }
      if (conv == 'f' || conv == 'g' || conv == 'e' || conv == 'E' || conv == 'G' || conv == 'n') {
        j->failed = 1;          /* floats are not in the integer backend */
        return;
      }
      if (conv == 's' && av->k != E_STR) { j->failed = 1; return; }
      if (!strchr("diuxXcs", conv)) { j->failed = 1; return; }

      jc_expr(j, av);
      av = av->next;
      {
        char spec[32];
        size_t n = (size_t)(p - start) - 1;   /* '%' and flags, without the conversion */
        if (n > 24) { j->failed = 1; return; }
        memcpy(spec, start, n);
        spec[n] = 0;
        if (conv == 's') piece = hc_join2(spec, "s");
        else if (conv == 'c') piece = hc_join2(spec, "c");
        else piece = hc_join2(spec, "lld");
      }
      if (conv == 's') emit_put(j, (void *)hc_put_str, piece);
      else if (conv == 'c') emit_put(j, (void *)hc_put_char, piece);
      else emit_put(j, (void *)hc_put_i64, piece);
      continue;
    }

    lit[ln++] = *p++;
    if (ln >= 480) { lit[ln] = 0; emit_put_lit(j, xstrdup2(lit)); ln = 0; }
  }
  if (ln) { lit[ln] = 0; emit_put_lit(j, xstrdup2(lit)); }

  if (av) j->failed = 1;   /* more arguments than conversions */
}

static void jc_epilogue(JC *j) {
  em(&j->e, 0x48); em(&j->e, 0x89); em(&j->e, 0xEC);   /* mov rsp,rbp */
  em(&j->e, 0x5D);                                      /* pop rbp     */
  em(&j->e, 0xC3);                                      /* ret         */
}

static void jc_call(JC *j, Ex *x) {
  Fun *g = find_fun(x->l->s);
  int nargs = 0, i, base;
  Ex *a;

  if (!g) { j->failed = 1; return; }
  for (a = x->args; a; a = a->next) nargs++;
  if (nargs > 4) { j->failed = 1; return; }

  base = j->nslots + j->depth;
  j->depth += nargs;
  if (j->depth > j->max_depth) j->max_depth = j->depth;

  i = 0;
  for (a = x->args; a; a = a->next) {
    jc_expr(j, a);
    mov_mem_r(&j->e, base + i, R_AX);
    i++;
  }
  j->depth -= nargs;

  for (i = 0; i < nargs; i++) mov_r_mem(&j->e, argreg(i), base + i);

  {
    int at;
    mov_r_imm64(&j->e, R_AX, 0);       /* patched once every entry address is known */
    at = (int)(j->e.n - 8);
    if (g_nfix < 4096) { g_fix[g_nfix].at = at; g_fix[g_nfix].callee = g; g_nfix++; }
    else j->failed = 1;
  }
  em(&j->e, 0xFF); em(&j->e, 0xD0);    /* call rax */
}

static void jc_expr(JC *j, Ex *x) {
  if (j->failed || !x) { j->failed = 1; return; }

  switch (x->k) {
    case E_INT:
    case E_CHAR:
      mov_r_imm64(&j->e, R_AX, x->i);
      return;

    case E_STR:
      mov_r_imm64(&j->e, R_AX, (I64)(U8 *)x->s);
      return;

    case E_ID: {
      int slot = jc_find(j, x->s);
      if (slot < 0) { j->failed = 1; return; }
      mov_r_mem(&j->e, R_AX, slot);
      return;
    }

    case E_UN:
      jc_expr(j, x->l);
      if (x->s[0] == '-') { em(&j->e, 0x48); em(&j->e, 0xF7); em(&j->e, 0xD8); return; }
      if (x->s[0] == '~') { em(&j->e, 0x48); em(&j->e, 0xF7); em(&j->e, 0xD0); return; }
      em(&j->e, 0x48); em(&j->e, 0x85); em(&j->e, 0xC0);   /* test rax,rax */
      em(&j->e, 0x0F); em(&j->e, 0x94); em(&j->e, 0xC0);   /* sete al      */
      em(&j->e, 0x48); em(&j->e, 0x0F); em(&j->e, 0xB6); em(&j->e, 0xC0);
      return;

    case E_BIN: {
      int sp;
      if (x->s[0] == '&' && x->s[1] == '&') {
        int Lz = new_label(j), Le = new_label(j);
        jc_expr(j, x->l);
        em(&j->e, 0x48); em(&j->e, 0x85); em(&j->e, 0xC0);
        emit_jcc(j, 0x84, Lz);
        jc_expr(j, x->r);
        em(&j->e, 0x48); em(&j->e, 0x85); em(&j->e, 0xC0);
        emit_jcc(j, 0x84, Lz);
        mov_r_imm64(&j->e, R_AX, 1);
        emit_jmp(j, Le);
        bind_label(j, Lz);
        mov_r_imm64(&j->e, R_AX, 0);
        bind_label(j, Le);
        return;
      }
      if (x->s[0] == '|' && x->s[1] == '|') {
        int Lz = new_label(j), Le = new_label(j);
        jc_expr(j, x->l);
        em(&j->e, 0x48); em(&j->e, 0x85); em(&j->e, 0xC0);
        emit_jcc(j, 0x85, Lz);
        jc_expr(j, x->r);
        em(&j->e, 0x48); em(&j->e, 0x85); em(&j->e, 0xC0);
        emit_jcc(j, 0x85, Lz);
        mov_r_imm64(&j->e, R_AX, 0);
        emit_jmp(j, Le);
        bind_label(j, Lz);
        mov_r_imm64(&j->e, R_AX, 1);
        bind_label(j, Le);
        return;
      }

      sp = j->nslots + j->depth;
      j->depth++;
      if (j->depth > j->max_depth) j->max_depth = j->depth;

      jc_expr(j, x->l);
      mov_mem_r(&j->e, sp, R_AX);
      jc_expr(j, x->r);
      j->depth--;
      mov_r_mem(&j->e, R_CX, sp);       /* rcx = left, rax = right */

      if (!strcmp(x->s, "+")) { em(&j->e, 0x48); em(&j->e, 0x01); em(&j->e, 0xC8); return; }
      if (!strcmp(x->s, "-")) { em(&j->e, 0x48); em(&j->e, 0x29); em(&j->e, 0xC1);
                                em(&j->e, 0x48); em(&j->e, 0x89); em(&j->e, 0xC8); return; }
      if (!strcmp(x->s, "*")) { em(&j->e, 0x48); em(&j->e, 0x0F); em(&j->e, 0xAF); em(&j->e, 0xC1); return; }
      if (!strcmp(x->s, "&")) { em(&j->e, 0x48); em(&j->e, 0x21); em(&j->e, 0xC8); return; }
      if (!strcmp(x->s, "|")) { em(&j->e, 0x48); em(&j->e, 0x09); em(&j->e, 0xC8); return; }
      if (!strcmp(x->s, "^")) { em(&j->e, 0x48); em(&j->e, 0x31); em(&j->e, 0xC8); return; }
      if (!strcmp(x->s, "/") || !strcmp(x->s, "%")) {
        em(&j->e, 0x48); em(&j->e, 0x91);                 /* xchg rax,rcx */
        em(&j->e, 0x48); em(&j->e, 0x99);                 /* cqo          */
        em(&j->e, 0x48); em(&j->e, 0xF7); em(&j->e, 0xF9);/* idiv rcx     */
        if (x->s[0] == '%') { em(&j->e, 0x48); em(&j->e, 0x89); em(&j->e, 0xD0); }
        return;
      }
      if (!strcmp(x->s, "<<") || !strcmp(x->s, ">>")) {
        em(&j->e, 0x48); em(&j->e, 0x91);                 /* xchg rax,rcx */
        em(&j->e, 0x48);
        if (x->s[0] == '<') { em(&j->e, 0xD3); em(&j->e, 0xE0); }
        else                { em(&j->e, 0xD3); em(&j->e, 0xF8); }
        return;
      }
      {
        U8 cc;
        if (!strcmp(x->s, "==")) cc = 0x94;
        else if (!strcmp(x->s, "!=")) cc = 0x95;
        else if (!strcmp(x->s, "<"))  cc = 0x9C;
        else if (!strcmp(x->s, "<=")) cc = 0x9E;
        else if (!strcmp(x->s, ">"))  cc = 0x9F;
        else if (!strcmp(x->s, ">=")) cc = 0x9D;
        else { j->failed = 1; return; }
        em(&j->e, 0x48); em(&j->e, 0x39); em(&j->e, 0xC1);   /* cmp rcx,rax */
        em(&j->e, 0x0F); em(&j->e, cc); em(&j->e, 0xC0);     /* setcc al    */
        em(&j->e, 0x48); em(&j->e, 0x0F); em(&j->e, 0xB6); em(&j->e, 0xC0);
        return;
      }
    }

    case E_ASSIGN: {
      int slot;
      if (x->l->k != E_ID) { j->failed = 1; return; }
      slot = jc_find(j, x->l->s);
      if (slot < 0) { j->failed = 1; return; }

      if (!strcmp(x->s, "=")) {
        jc_expr(j, x->r);
        mov_mem_r(&j->e, slot, R_AX);
        return;
      }
      {
        int sp = j->nslots + j->depth;
        j->depth++;
        if (j->depth > j->max_depth) j->max_depth = j->depth;
        mov_r_mem(&j->e, R_AX, slot);
        mov_mem_r(&j->e, sp, R_AX);
        jc_expr(j, x->r);
        j->depth--;
        mov_r_mem(&j->e, R_CX, sp);
        switch (x->s[0]) {
          case '+': em(&j->e, 0x48); em(&j->e, 0x01); em(&j->e, 0xC8); break;
          case '-': em(&j->e, 0x48); em(&j->e, 0x29); em(&j->e, 0xC1);
                    em(&j->e, 0x48); em(&j->e, 0x89); em(&j->e, 0xC8); break;
          case '*': em(&j->e, 0x48); em(&j->e, 0x0F); em(&j->e, 0xAF); em(&j->e, 0xC1); break;
          case '/': em(&j->e, 0x48); em(&j->e, 0x91); em(&j->e, 0x48); em(&j->e, 0x99);
                    em(&j->e, 0x48); em(&j->e, 0xF7); em(&j->e, 0xF9); break;
          case '%': em(&j->e, 0x48); em(&j->e, 0x91); em(&j->e, 0x48); em(&j->e, 0x99);
                    em(&j->e, 0x48); em(&j->e, 0xF7); em(&j->e, 0xF9);
                    em(&j->e, 0x48); em(&j->e, 0x89); em(&j->e, 0xD0); break;
          default: j->failed = 1; return;
        }
        mov_mem_r(&j->e, slot, R_AX);
      }
      return;
    }

    case E_PREINC: case E_PREDEC: case E_POSTINC: case E_POSTDEC: {
      int slot = jc_find(j, x->l->s);
      int inc = (x->k == E_PREINC || x->k == E_POSTINC) ? 1 : -1;
      if (slot < 0) { j->failed = 1; return; }
      mov_r_mem(&j->e, R_AX, slot);
      if (x->k == E_POSTINC || x->k == E_POSTDEC) {
        mov_r_imm64(&j->e, R_CX, inc);
        /* rax stays as the old value; store the incremented one */
        em(&j->e, 0x48); em(&j->e, 0x8D); em(&j->e, 0x04); em(&j->e, 0x08); /* lea rax,[rax+rcx] */
        mov_mem_r(&j->e, slot, R_AX);
        mov_r_imm64(&j->e, R_CX, inc);
        em(&j->e, 0x48); em(&j->e, 0x29); em(&j->e, 0xC8);  /* sub rax,rcx -> old */
      } else {
        mov_r_imm64(&j->e, R_CX, inc);
        em(&j->e, 0x48); em(&j->e, 0x01); em(&j->e, 0xC8);  /* add rax,rcx */
        mov_mem_r(&j->e, slot, R_AX);
      }
      return;
    }

    case E_CALL:
      jc_call(j, x);
      return;

    default:
      j->failed = 1;
      return;
  }
}

static void jc_stmt(JC *j, St *s) {
  for (; s && !j->failed; s = s->next) {
    switch (s->k) {
      case S_BLOCK:
        jc_stmt(j, s->body);
        break;

      case S_DECL: {
        St *d;
        for (d = s->body; d; d = d->body) {
          int slot;
          if (d->type && !strcmp(d->type, "F64")) { j->failed = 1; return; }
          slot = jc_declare(j, d->name);
          if (slot < 0) return;
          if (d->e) { jc_expr(j, d->e); mov_mem_r(&j->e, slot, R_AX); }
          else mov_mem_imm32(&j->e, slot, 0);
        }
        break;
      }

      case S_EXPR:
        jc_expr(j, s->e);
        break;

      case S_PRINT:
        jc_print(j, s);
        break;

      case S_IF: {
        int Lelse = new_label(j), Lend = new_label(j);
        jc_expr(j, s->e);
        em(&j->e, 0x48); em(&j->e, 0x85); em(&j->e, 0xC0);
        emit_jcc(j, 0x84, Lelse);
        jc_stmt(j, s->body);
        if (s->els) {
          emit_jmp(j, Lend);
          bind_label(j, Lelse);
          jc_stmt(j, s->els);
        } else {
          bind_label(j, Lelse);
          bind_label(j, Lend);
          continue;
        }
        bind_label(j, Lend);
        break;
      }

      case S_WHILE: {
        int Ltop = new_label(j), Lend = new_label(j);
        bind_label(j, Ltop);
        jc_expr(j, s->e);
        em(&j->e, 0x48); em(&j->e, 0x85); em(&j->e, 0xC0);
        emit_jcc(j, 0x84, Lend);
        j->brk[j->nloop] = Lend;
        j->cont[j->nloop] = Ltop;
        j->nloop++;
        jc_stmt(j, s->body);
        j->nloop--;
        emit_jmp(j, Ltop);
        bind_label(j, Lend);
        break;
      }

      case S_DO: {
        int Ltop = new_label(j), Lend = new_label(j), Lcont = new_label(j);
        bind_label(j, Ltop);
        j->brk[j->nloop] = Lend;
        j->cont[j->nloop] = Lcont;
        j->nloop++;
        jc_stmt(j, s->body);
        j->nloop--;
        bind_label(j, Lcont);
        jc_expr(j, s->e);
        em(&j->e, 0x48); em(&j->e, 0x85); em(&j->e, 0xC0);
        emit_jcc(j, 0x85, Ltop);
        bind_label(j, Lend);
        break;
      }

      case S_FOR: {
        int Ltop = new_label(j), Lend = new_label(j), Lstep = new_label(j);
        if (s->init) jc_stmt(j, s->init);
        bind_label(j, Ltop);
        if (s->e) {
          jc_expr(j, s->e);
          em(&j->e, 0x48); em(&j->e, 0x85); em(&j->e, 0xC0);
          emit_jcc(j, 0x84, Lend);
        }
        j->brk[j->nloop] = Lend;
        j->cont[j->nloop] = Lstep;
        j->nloop++;
        jc_stmt(j, s->body);
        j->nloop--;
        bind_label(j, Lstep);
        if (s->step) jc_expr(j, s->step->e);
        emit_jmp(j, Ltop);
        bind_label(j, Lend);
        break;
      }

      case S_RETURN:
        if (s->e) jc_expr(j, s->e);
        else { em(&j->e, 0x31); em(&j->e, 0xC0); }   /* xor eax,eax */
        jc_epilogue(j);
        break;

      case S_BREAK:
        if (!j->nloop) { j->failed = 1; return; }
        emit_jmp(j, j->brk[j->nloop - 1]);
        break;

      case S_CONTINUE:
        if (!j->nloop) { j->failed = 1; return; }
        emit_jmp(j, j->cont[j->nloop - 1]);
        break;
    }
  }
}

/* Compile one function into the arena. Returns TRUE on success. */
static int jc_compile(CJitArena *ar, Fun *f, U8 **entry, I64 *size) {
  JC j;
  I64 start = ar->used;
  int i, fix_before = g_nfix;

  memset(&j, 0, sizeof(j));
  j.f = f;
  j.e.p = ar->base + ar->used;
  j.e.n = 0;

  /* floats are not in this backend; refuse rather than miscompile */
  for (i = 0; i < f->nparams; i++)
    if (f->param_types && f->param_types[i] && !strcmp(f->param_types[i], "F64"))
      return FALSE;
  if (f->nparams > 4) return FALSE;

  em(&j.e, 0x55);                                      /* push rbp    */
  em(&j.e, 0x48); em(&j.e, 0x89); em(&j.e, 0xE5);      /* mov rbp,rsp */
  em(&j.e, 0x48); em(&j.e, 0x81); em(&j.e, 0xEC);      /* sub rsp,imm */
  j.frame_at = (int)j.e.n;
  em32(&j.e, 0);

  /* params occupy slots 0..n-1 and arrive in the host's argument registers;
   * argreg() is the same mapping jc_call uses, so calls and entries agree. */
  for (i = 0; i < f->nparams && i < 4; i++) {
    j.names[i] = f->params[i];
    j.nslots = i + 1;
    mov_mem_r(&j.e, i, argreg(i));
  }

  jc_stmt(&j, f->body ? f->body->body : NULL);

  /* implicit return 0 */
  em(&j.e, 0x31); em(&j.e, 0xC0);
  jc_epilogue(&j);

  if (j.failed) { ar->used = start; return FALSE; }

  {
    I64 slots = (I64)j.nslots + (I64)j.max_depth + 8;
    I64 frame = 32 + 8 * slots;
    I32 fv;
    frame = (frame + 15) & ~(I64)15;
    if (frame > 0x7FFFFFFF) { ar->used = start; return FALSE; }
    fv = (I32)frame;
    memcpy(j.e.p + j.frame_at, &fv, 4);
  }

  ar->used = start + j.e.n;
  *entry = j.e.p;
  *size = j.e.n;

  /* call targets were recorded relative to this function's start */
  for (i = fix_before; i < g_nfix; i++) g_fix[i].at += start;
  return TRUE;
}

/* ------------------------------------------------------------------ */
/* JIT-ability: trial compilation, monotone demotion                   */
/* ------------------------------------------------------------------ */

static CJitArena g_arena;
static Bool g_arena_open;
static U8  *g_state[512];
static Fun *g_state_fun[512];
static int  g_state_n;

static void state_init(void) {
  int i;
  g_state_n = 0;
  for (i = 0; i < 512; i++) { g_state_fun[i] = NULL; g_state[i] = NULL; }
}

static int state_of(Fun *f) {
  int i;
  for (i = 0; i < g_state_n; i++) if (g_state_fun[i] == f) return g_state[i][0];
  return 1;
}

static void state_set(Fun *f, U8 v) {
  int i;
  for (i = 0; i < g_state_n; i++)
    if (g_state_fun[i] == f) { g_state[i][0] = v; return; }
  if (g_state_n < 512) {
    g_state[g_state_n] = (U8 *)calloc(1, 1);
    g_state_fun[g_state_n] = f;
    g_state[g_state_n][0] = v;
    g_state_n++;
  }
}

/* Trial-compile every function, demoting any function that calls a function
 * already known to be non-JIT-able. */
static void classify(void) {
  Fun *f;
  Bool changed;
  int guard = 0;

  state_init();
  for (f = g_funs; f; f = f->next) state_set(f, 1);

  do {
    changed = FALSE;
    for (f = g_funs; f; f = f->next) {
      I64 save, size;
      U8 *entry;
      if (!state_of(f)) continue;
      g_nfix = 0;
      save = g_arena.used;
      if (!jc_compile(&g_arena, f, &entry, &size)) {
        g_arena.used = save;
        state_set(f, 0);
        changed = TRUE;
        continue;
      }
      g_arena.used = save;
      /* a successful compile still calls callees; demote on any non-JIT callee */
      {
        int i;
        for (i = 0; i < g_nfix; i++)
          if (!state_of(g_fix[i].callee)) { state_set(f, 0); changed = TRUE; break; }
      }
    }
    guard++;
  } while (changed && guard < 16);
}

/* Final emission for every JIT-able function, then patch call targets. */
static void build_code(void) {
  Fun *f;
  int i;

  g_ncode = 0;
  g_nfix = 0;
  g_arena.used = 0;

  for (f = g_funs; f; f = f->next) {
    U8 *entry;
    I64 size;
    if (!state_of(f)) continue;
    if (jc_compile(&g_arena, f, &entry, &size)) {
      if (g_ncode < 512) {
        g_code[g_ncode].f = f;
        g_code[g_ncode].entry = entry;
        g_code[g_ncode].size = size;
        g_ncode++;
      }
    } else {
      die("JIT: '%s' passed classification but failed to emit", f->name);
    }
  }

  for (i = 0; i < g_nfix; i++) {
    int k;
    for (k = 0; k < g_ncode; k++)
      if (g_code[k].f == g_fix[i].callee) {
        I64 addr = (I64)g_code[k].entry;
        memcpy(g_arena.base + g_fix[i].at, &addr, 8);
        break;
      }
  }
  JitArenaSeal(&g_arena);
}

static U8 *code_of(Fun *f) {
  int i;
  for (i = 0; i < g_ncode; i++) if (g_code[i].f == f) return g_code[i].entry;
  return NULL;
}

static void jit_prepare(void) {
  if (g_arena_open) return;
  if (!JitArenaOpen(&g_arena, 1 << 20, NULL)) die("JIT: cannot map executable memory");
  g_arena_open = TRUE;
}

static void compile_program(void) {
  jit_prepare();
  classify();
  build_code();
}

/* ------------------------------------------------------------------ */
/* driver                                                              */
/* ------------------------------------------------------------------ */

static char *read_file(const char *path) {
  FILE *f = fopen(path, "rb");
  long n;
  char *buf;
  if (!f) die("cannot open %s", path);
  fseek(f, 0, SEEK_END);
  n = ftell(f);
  fseek(f, 0, SEEK_SET);
  buf = (char *)xalloc((size_t)n + 1);
  if (n > 0 && fread(buf, 1, (size_t)n, f) != (size_t)n) die("cannot read %s", path);
  buf[n] = 0;
  fclose(f);
  return buf;
}

static const char *tokname(Tk k) {
  static const char *n[] = {
    "EOF", "IDENT", "INT", "FLT", "STR", "CHAR",
    "(", ")", "[", "]", "{", "}",
    ";", ",", "=", "?", ":",
    "+", "-", "*", "/", "%",
    "==", "!=", "<", "<=", ">", ">=",
    "&&", "||", "!", "&", "|", "^", "~",
    "<<", ">>", "++", "--",
    "+=", "-=", "*=", "/=", "%=", ".", "->", "::"
  };
  return n[k];
}

static void report_code(void) {
  int i;
  I64 total = 0;
  printf("jit:");
  for (i = 0; i < g_ncode; i++) {
    printf(" %s(%lldB)", g_code[i].f->name, (long long)g_code[i].size);
    total += g_code[i].size;
  }
  if (!g_ncode) printf(" (none)");
  printf("  total %lldB in %lldB arena\n", (long long)total, (long long)g_arena.size);
  printf("interp:");
  {
    Fun *f;
    int any = 0;
    for (f = g_funs; f; f = f->next)
      if (!state_of(f)) { printf(" %s", f->name); any = 1; }
    if (!any) printf(" (none)");
  }
  printf("\n");
}

int main(int argc, char **argv) {
  char *src;
  Interp in;

  if (argc < 3) {
    fprintf(stderr,
      "hcc -- standalone HolyC compiler (JIT)\n"
      "usage: hcc run <file.HC>\n"
      "       hcc lex <file.HC>\n"
      "       hcc jit <file.HC> <func> <a> <b>\n"
      "       hcc jitinfo <file.HC>\n"
      "       hcc dump <file.HC> <func>\n");
    return 1;
  }

  src = read_file(argv[2]);
  lex_all(src, argv[2]);

  if (!strcmp(argv[1], "lex")) {
    int i;
    for (i = 0; i < g_ntok; i++) {
      Token *t = &g_tok[i];
      printf("%4d:%-5d %-8s", i, t->line, tokname(t->kind));
      if (t->kind == T_IDENT || t->kind == T_STR) printf(" %s", t->s);
      else if (t->kind == T_INT) printf(" %lld", (long long)t->i);
      else if (t->kind == T_FLT) printf(" %g", t->f);
      printf("\n");
      if (t->kind == T_EOF) break;
    }
    printf("%d tokens\n", i);
    return 0;
  }

  parse_program();

  if (!strcmp(argv[1], "interp")) {
    memset(&in, 0, sizeof(in));
    in.sc = (Scope *)xalloc(sizeof(Scope));
    {
      Fun *m = find_fun("Main");
      if (!m) m = find_fun("main");
      if (m) { in.depth = 1; call_user(&in, m, NULL); return 0; }
      if (g_top) { exec_list(&in, g_top); return 0; }
      die("nothing to run: no top-level statements and no Main()");
    }
  }

  compile_program();

  if (!strcmp(argv[1], "jitinfo")) {
    report_code();
    return 0;
  }

  if (!strcmp(argv[1], "dump")) {
    Fun *f;
    I64 sz = 0, i;
    U8 *code;
    if (argc < 4) die("dump needs a function name");
    f = find_fun(argv[3]);
    if (!f) die("dump: function '%s' not found", argv[3]);
    code = code_of(f);
    if (!code) die("dump: '%s' is not JIT-able (see jitinfo)", f->name);
    for (i = 0; i < g_ncode; i++) if (g_code[i].f == f) sz = g_code[i].size;
    printf("%s: %lld bytes at %p\n", f->name, (long long)sz, (void *)code);
    for (i = 0; i < sz; i++) {
      if (i % 16 == 0) printf("\n%04llX  ", (unsigned long long)i);
      printf("%02X ", code[i]);
    }
    printf("\n");
    return 0;
  }

  if (!strcmp(argv[1], "jit")) {
    Fun *f;
    I64 a = argc > 4 ? to_i64(argv[4]) : 0;
    I64 b = argc > 5 ? to_i64(argv[5]) : 0;
    U8 *code;
    if (argc < 4) die("jit needs a function name");
    f = find_fun(argv[3]);
    if (!f) die("jit: function '%s' not found", argv[3]);
    code = code_of(f);
    if (!code) die("jit: '%s' is not JIT-able (see hcc jitinfo)", f->name);
    if (f->nparams != 2) die("jit: '%s' takes %d parameters, not 2", f->name, f->nparams);
    {
      I64 sz = 0;
      int k;
      for (k = 0; k < g_ncode; k++) if (g_code[k].f == f) sz = g_code[k].size;
      printf("jit %s(%lld,%lld) = %lld  [%lldB at %p]\n",
             f->name, (long long)a, (long long)b,
             (long long)JitCall2(code, a, b), (long long)sz, (void *)code);
    }
    return 0;
  }

  if (!strcmp(argv[1], "run")) {
    Fun *m;
    memset(&in, 0, sizeof(in));
    in.sc = (Scope *)xalloc(sizeof(Scope));

    m = find_fun("Main");
    if (!m) m = find_fun("main");

    if (m) {
      U8 *code = code_of(m);
      if (code) {
        JitCall0(code);
        return 0;
      }
      in.depth = 1;
      call_user(&in, m, NULL);
      return 0;
    }

    if (g_top) {
      exec_list(&in, g_top);
      return 0;
    }

    die("nothing to run: no top-level statements and no Main()");
  }

  die("unknown command '%s' (expected run, lex, jit or jitinfo)", argv[1]);
}
