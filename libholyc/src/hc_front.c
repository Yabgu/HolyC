/* hc_front.c -- lexer, parser, AST and diagnostics for HolyC.
 *
 * The code here is the original single-file front end, moved onto a HcProgram
 * so that no state lives in globals. Everything it builds (nodes, names, the
 * source text) comes from the program's bump arena, which means HcProgramReset
 * is O(1) and a REPL can discard a broken parse without leaking.
 */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "hc_front.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* arena                                                               */
/* ------------------------------------------------------------------ */

#define HC_BLOCK_MIN ((size_t)65536)

void *HcAlloc(HcProgram *p, size_t n) {
  HcBlock *b;
  size_t need = (n + 15u) & ~(size_t)15u;

  if (!p) return NULL;
  if (need == 0) need = 16;

  b = p->blocks;
  if (!b || b->cap - b->used < need) {
    size_t cap = need > HC_BLOCK_MIN ? need : HC_BLOCK_MIN;
    HcBlock *nb = (HcBlock *)calloc(1, sizeof(HcBlock) + cap);
    if (!nb) HcError(p, "out of memory");
    nb->next = p->blocks;
    nb->cap = cap;
    nb->used = 0;
    p->blocks = nb;
    p->arena_nblocks++;
    p->arena_bytes += cap;
    b = nb;
  }
  {
    void *r = (U8 *)(b + 1) + b->used;
    b->used += need;
    return r;
  }
}

char *HcStrNDup(HcProgram *p, const char *s, size_t n) {
  char *r = (char *)HcAlloc(p, n + 1);
  if (n) memcpy(r, s, n);
  r[n] = 0;
  return r;
}

char *HcStrDup(HcProgram *p, const char *s) {
  return HcStrNDup(p, s, s ? strlen(s) : 0);
}

void HcProgramReset(HcProgram *p) {
  HcBlock *b;
  if (!p) return;
  b = p->blocks;
  while (b) {
    HcBlock *next = b->next;
    free(b);
    b = next;
  }
  p->blocks = NULL;
  p->arena_bytes = 0;
  p->arena_nblocks = 0;

  free(p->tok);
  p->tok = NULL;
  p->ntok = 0;
  p->tpos = 0;

  p->funs = NULL;
  p->top = NULL;
  p->top_tail = &p->top;

  p->file = NULL;
  p->cur_line = 0;
  p->in_parse = 0;
  p->err_at_eof = 0;
  p->err_line = 0;
  p->err_count = 0;
  p->err_active = 0;
  p->err_msg[0] = 0;
}

HcProgram *HcProgramNew(void) {
  HcProgram *p = (HcProgram *)calloc(1, sizeof(HcProgram));
  if (!p) {
    fprintf(stderr, "libholyc: out of memory\n");
    exit(1);
  }
  p->err_prefix = "holyc";
  p->top_tail = &p->top;
  return p;
}

void HcProgramFree(HcProgram *p) {
  if (!p) return;
  HcProgramReset(p);
  free(p->err_trap);
  free(p);
}

void HcProgramSetErrorPrefix(HcProgram *p, const char *prefix) {
  if (p) p->err_prefix = prefix ? prefix : "holyc";
}

/* ------------------------------------------------------------------ */
/* errors                                                              */
/* ------------------------------------------------------------------ */

void HcErrorEnter(HcProgram *p) {
  if (!p) return;
  if (!p->err_trap) {
    p->err_trap = calloc(1, sizeof(jmp_buf));
    if (!p->err_trap) {
      fprintf(stderr, "libholyc: out of memory\n");
      exit(1);
    }
  }
  p->err_active = 1;
}

jmp_buf *HcErrorTrap(HcProgram *p) {
  /* HcErrorEnter() has already allocated it; HC_TRY calls it first. */
  return (jmp_buf *)p->err_trap;
}

void HcErrorLeave(HcProgram *p) {
  if (!p) return;
  p->err_active = 0;
}

void HcError(HcProgram *p, const char *fmt, ...) {
  va_list ap;

  if (p) {
    /* An error raised while the parser sits on T_EOF is "the input stopped
     * mid-construct", which a line-at-a-time reader treats as "need more". */
    p->err_at_eof =
        (p->in_parse && p->tok && p->tpos >= 0 && p->tpos < p->ntok &&
         p->tok[p->tpos].kind == T_EOF)
            ? 1
            : 0;
    p->err_line = p->cur_line;
    va_start(ap, fmt);
    vsnprintf(p->err_msg, sizeof(p->err_msg), fmt, ap);
    va_end(ap);
    p->err_count++;
  }
  if (p && p->err_active) longjmp(*(jmp_buf *)p->err_trap, 1);

  fprintf(stderr, "%s: ", (p && p->err_prefix) ? p->err_prefix : "libholyc");
  if (p) fprintf(stderr, "%s\n", p->err_msg);
  else fprintf(stderr, "out of memory\n");
  exit(1);
}

/* ------------------------------------------------------------------ */
/* files                                                               */
/* ------------------------------------------------------------------ */

char *HcReadFile(HcProgram *p, const char *path) {
  FILE *f = fopen(path, "rb");
  long n;
  char *buf;

  if (!f) HcError(p, "cannot open %s", path);
  if (fseek(f, 0, SEEK_END) != 0) { fclose(f); HcError(p, "cannot read %s", path); }
  n = ftell(f);
  if (n < 0) { fclose(f); HcError(p, "cannot read %s", path); }
  if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); HcError(p, "cannot read %s", path); }
  buf = (char *)HcAlloc(p, (size_t)n + 1);
  if (n > 0 && fread(buf, 1, (size_t)n, f) != (size_t)n) {
    fclose(f);
    HcError(p, "cannot read %s", path);
  }
  buf[n] = 0;
  fclose(f);
  return buf;
}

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

static void push_tok(HcProgram *p, Token t) {
  if (p->ntok % 256 == 0) {
    Token *grown = (Token *)realloc(p->tok, sizeof(Token) * (size_t)(p->ntok + 256));
    if (!grown) HcError(p, "out of memory");
    p->tok = grown;
  }
  p->tok[p->ntok++] = t;
}

static int hexval(int c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

void HcLex(HcProgram *p, const char *src, const char *filename) {
  int line = 1;
  const char *q = src;

  if (!p || !src) return;
  free(p->tok);
  p->tok = NULL;
  p->ntok = 0;
  p->tpos = 0;
  p->file = filename;
  p->cur_line = 1;

  while (*q) {
    if (*q == '\n') { line++; p->cur_line = line; q++; continue; }
    if (isspace((unsigned char)*q)) { q++; continue; }

    /* comments */
    if (q[0] == '/' && q[1] == '/') { while (*q && *q != '\n') q++; continue; }
    if (q[0] == '/' && q[1] == '*') {
      q += 2;
      while (*q && !(q[0] == '*' && q[1] == '/')) {
        if (*q == '\n') { line++; p->cur_line = line; }
        q++;
      }
      if (*q) q += 2;
      continue;
    }

    /* preprocessor lines: skipped, including backslash continuations */
    if (*q == '#') {
      for (;;) {
        while (*q && *q != '\n') q++;
        if (*q == '\n' && q > src && q[-1] == '\\') { line++; p->cur_line = line; q++; continue; }
        break;
      }
      continue;
    }

    /* line continuation */
    if (*q == '\\' && q[1] == '\n') { q += 2; line++; p->cur_line = line; continue; }

    /* HolyC '@' prefix (address / directive marker): lexically transparent */
    if (*q == '@') { q++; continue; }

    /* HolyC dollar string: $...$ (ASCII art, and $LK,"x",A="y"$ links) */
    if (*q == '$') {
      const char *start = ++q;
      while (*q && *q != '$') {
        if (*q == '\n') { line++; p->cur_line = line; }
        q++;
      }
      if (*q == '$') {
        Token t;
        t.kind = T_STR; t.line = line; t.f = 0;
        t.s = HcStrNDup(p, start, (size_t)(q - start));
        t.i = (I64)strlen(t.s);
        push_tok(p, t);
        q++;
      }
      continue;
    }

    /* string literal */
    if (*q == '"') {
      size_t cap = strlen(q) + 1;
      char *buf = (char *)HcAlloc(p, cap);
      size_t n = 0;
      Token t;
      q++;
      while (*q && *q != '"') {
        if (*q == '\\' && q[1]) {
          q++;
          switch (*q) {
            case 'n': buf[n++] = '\n'; break;
            case 't': buf[n++] = '\t'; break;
            case 'r': buf[n++] = '\r'; break;
            case '0': buf[n++] = '\0'; break;
            case '\\': buf[n++] = '\\'; break;
            case '"': buf[n++] = '"'; break;
            default: buf[n++] = *q; break;
          }
          q++;
        } else {
          if (*q == '\n') { line++; p->cur_line = line; }
          buf[n++] = *q++;
        }
      }
      if (*q != '"') HcError(p, "%s:%d: unterminated string", filename, line);
      q++;
      buf[n] = 0;
      t.kind = T_STR; t.line = line; t.i = (I64)n; t.f = 0; t.s = buf;
      push_tok(p, t);
      continue;
    }

    /* char constant: 1..8 bytes packed little-endian, as HolyC's
     * TK_CHAR_CONST (Compiler/Lex.HC). 'AB' is 0x4241. */
    if (*q == '\'') {
      Token t;
      U64 v = 0;
      int n = 0;
      q++;
      while (*q && *q != '\'') {
        int ch;
        if (n >= 8)
          HcError(p, "%s:%d: char constant limited to 8 characters", filename, line);
        if (*q == '\\') {
          q++;
          switch (*q) {
            case 'n':  ch = '\n'; q++; break;
            case 't':  ch = '\t'; q++; break;
            case 'r':  ch = '\r'; q++; break;
            case '0':  ch = 0;    q++; break;
            case '\\': ch = '\\'; q++; break;
            case '\'': ch = '\''; q++; break;
            case '"':  ch = '"';  q++; break;
            case 'x': case 'X':
              q++;
              ch = 0;
              if (hexval((unsigned char)*q) >= 0) { ch = hexval((unsigned char)*q); q++; }
              if (hexval((unsigned char)*q) >= 0) { ch = ch * 16 + hexval((unsigned char)*q); q++; }
              break;
            default: ch = (unsigned char)*q; if (*q) q++; break;
          }
        } else {
          ch = (unsigned char)*q++;
        }
        v |= (U64)(unsigned char)ch << (8 * n);
        n++;
      }
      if (*q != '\'')
        HcError(p, "%s:%d: unterminated char constant", filename, line);
      q++;
      t.kind = T_CHAR; t.line = line; t.i = (I64)v; t.f = 0; t.s = NULL;
      push_tok(p, t);
      continue;
    }

    /* number: decimal, 0x hex, 0b binary, float */
    if (isdigit((unsigned char)*q)) {
      Token t;
      t.line = line; t.i = 0; t.f = 0; t.s = NULL;
      if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) {
        I64 v = 0;
        q += 2;
        while (hexval((unsigned char)*q) >= 0) { v = v * 16 + hexval((unsigned char)*q); q++; }
        t.kind = T_INT; t.i = v;
      } else if (q[0] == '0' && (q[1] == 'b' || q[1] == 'B')) {
        I64 v = 0;
        q += 2;
        while (*q == '0' || *q == '1') { v = v * 2 + (*q - '0'); q++; }
        t.kind = T_INT; t.i = v;
      } else {
        const char *start = q;
        int isflt = 0;
        char numbuf[64];
        size_t nn;
        while (isdigit((unsigned char)*q)) q++;
        if (*q == '.' && isdigit((unsigned char)q[1])) {
          isflt = 1;
          q++;
          while (isdigit((unsigned char)*q)) q++;
        }
        if (*q == 'e' || *q == 'E') {
          isflt = 1;
          q++;
          if (*q == '+' || *q == '-') q++;
          while (isdigit((unsigned char)*q)) q++;
        }
        nn = (size_t)(q - start);
        if (nn >= sizeof(numbuf)) nn = sizeof(numbuf) - 1;
        memcpy(numbuf, start, nn);
        numbuf[nn] = 0;
        if (isflt) {
          t.kind = T_FLT;
          t.f = atof(numbuf);
        } else {
          t.kind = T_INT;
          t.i = (I64)strtoll(numbuf, NULL, 10);
        }
      }
      push_tok(p, t);
      continue;
    }

    /* identifier / keyword */
    if (isalpha((unsigned char)*q) || *q == '_') {
      const char *start = q;
      Token t;
      while (isalnum((unsigned char)*q) || *q == '_') q++;
      t.kind = T_IDENT; t.line = line; t.i = 0; t.f = 0;
      t.s = HcStrNDup(p, start, (size_t)(q - start));
      push_tok(p, t);
      continue;
    }

    /* punctuation, longest match first */
    {
      size_t i;
      int matched = 0;
      for (i = 0; i < sizeof(kPunct) / sizeof(kPunct[0]); i++) {
        size_t n = strlen(kPunct[i].text);
        if (n > 1 && !strncmp(q, kPunct[i].text, n)) {
          Token t;
          t.kind = kPunct[i].kind; t.line = line; t.i = 0; t.f = 0; t.s = NULL;
          push_tok(p, t);
          q += n;
          matched = 1;
          break;
        }
      }
      if (matched) continue;
      for (i = 0; i < sizeof(kPunct) / sizeof(kPunct[0]); i++) {
        if (strlen(kPunct[i].text) == 1 && *q == kPunct[i].text[0]) {
          Token t;
          t.kind = kPunct[i].kind; t.line = line; t.i = 0; t.f = 0; t.s = NULL;
          push_tok(p, t);
          q++;
          matched = 1;
          break;
        }
      }
      if (matched) continue;
    }

    HcError(p, "%s:%d: unexpected character '%c'", filename, line, *q);
  }

  {
    Token t;
    t.kind = T_EOF; t.line = line; t.i = 0; t.f = 0; t.s = NULL;
    push_tok(p, t);
  }
}

int HcTokenCount(const HcProgram *p) { return p ? p->ntok : 0; }

const Token *HcTokenAt(const HcProgram *p, int i) {
  if (!p || i < 0 || i >= p->ntok) return NULL;
  return &p->tok[i];
}

const char *HcTokenName(Tk k) {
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
  if (k < 0 || (size_t)k >= sizeof(n) / sizeof(n[0])) return "?";
  return n[k];
}

/* ------------------------------------------------------------------ */
/* parser                                                              */
/* ------------------------------------------------------------------ */

static const char *kTypes[] = {
  "U0", "I0", "U8", "I8", "U16", "I16", "U32", "I32",
  "U64", "I64", "F64", "Bool", "char", NULL
};

static int is_type_name(const char *s) {
  int i;
  for (i = 0; kTypes[i]; i++) if (!strcmp(kTypes[i], s)) return 1;
  return 0;
}

static Token *cur(HcProgram *p) { return &p->tok[p->tpos]; }

static void advance(HcProgram *p) {
  if (p->tok[p->tpos].kind != T_EOF) p->tpos++;
}

static int accept(HcProgram *p, Tk k) {
  if (cur(p)->kind == k) { advance(p); return 1; }
  return 0;
}

static void expect(HcProgram *p, Tk k, const char *what) {
  if (!accept(p, k))
    HcError(p, "line %d: expected %s", cur(p)->line, what);
}

static int is_ident(HcProgram *p, const char *s) {
  return cur(p)->kind == T_IDENT && !strcmp(cur(p)->s, s);
}

static int accept_ident(HcProgram *p, const char *s) {
  if (is_ident(p, s)) { advance(p); return 1; }
  return 0;
}

static int is_type_tok(HcProgram *p) {
  return cur(p)->kind == T_IDENT && is_type_name(cur(p)->s);
}

static Ex *new_ex(HcProgram *p, Ek k, int line) {
  Ex *e = (Ex *)HcAlloc(p, sizeof(Ex));
  e->k = k;
  e->line = line;
  return e;
}

static St *new_st(HcProgram *p, Sk k, int line) {
  St *s = (St *)HcAlloc(p, sizeof(St));
  s->k = k;
  s->line = line;
  return s;
}

static Ex *parse_assign(HcProgram *p);
static Ex *parse_expr(HcProgram *p);
static St *parse_stmt(HcProgram *p);
static St *parse_block(HcProgram *p);

static Ex *parse_primary(HcProgram *p) {
  Ex *e;
  Token *t = cur(p);

  switch (t->kind) {
    case T_INT:
      e = new_ex(p, E_INT, t->line);
      e->i = t->i;
      advance(p);
      return e;
    case T_FLT:
      e = new_ex(p, E_FLT, t->line);
      e->f = t->f;
      advance(p);
      return e;
    case T_CHAR:
      e = new_ex(p, E_CHAR, t->line);
      e->i = t->i;
      advance(p);
      return e;
    case T_STR:
      e = new_ex(p, E_STR, t->line);
      e->s = t->s;
      advance(p);
      return e;
    case T_IDENT:
      /* HolyC constants, not variables */
      if (!strcmp(t->s, "TRUE")) {
        e = new_ex(p, E_INT, t->line);
        e->i = 1;
        advance(p);
        return e;
      }
      if (!strcmp(t->s, "FALSE") || !strcmp(t->s, "NULL")) {
        e = new_ex(p, E_INT, t->line);
        e->i = 0;
        advance(p);
        return e;
      }
      e = new_ex(p, E_ID, t->line);
      e->s = t->s;
      advance(p);
      if (cur(p)->kind == T_LP) {
        Ex *call = new_ex(p, E_CALL, t->line), **tail;
        advance(p);
        call->l = e;
        tail = &call->args;
        if (cur(p)->kind != T_RP) {
          for (;;) {
            *tail = parse_assign(p);
            tail = &(*tail)->next;
            if (!accept(p, T_COMMA)) break;
          }
        }
        expect(p, T_RP, "')' after call arguments");
        return call;
      }
      return e;
    case T_LP:
      advance(p);
      e = parse_expr(p);
      expect(p, T_RP, "')'");
      return e;
    default:
      HcError(p, "line %d: unexpected token in expression", t->line);
  }
}

static Ex *parse_unary(HcProgram *p) {
  Ex *e;
  int line = cur(p)->line;

  if (accept(p, T_MINUS)) { e = new_ex(p, E_UN, line); e->s = "-"; e->l = parse_unary(p); return e; }
  if (accept(p, T_PLUS))  { return parse_unary(p); }
  if (accept(p, T_NOT))   { e = new_ex(p, E_UN, line); e->s = "!"; e->l = parse_unary(p); return e; }
  if (accept(p, T_TILDE)) { e = new_ex(p, E_UN, line); e->s = "~"; e->l = parse_unary(p); return e; }

  if (accept(p, T_INC)) {
    e = new_ex(p, E_PREINC, line);
    e->l = parse_unary(p);
    return e;
  }
  if (accept(p, T_DEC)) {
    e = new_ex(p, E_PREDEC, line);
    e->l = parse_unary(p);
    return e;
  }

  e = parse_primary(p);
  for (;;) {
    if (cur(p)->kind == T_INC) { Ex *q = new_ex(p, E_POSTINC, line); advance(p); q->l = e; e = q; continue; }
    if (cur(p)->kind == T_DEC) { Ex *q = new_ex(p, E_POSTDEC, line); advance(p); q->l = e; e = q; continue; }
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

static Ex *parse_bin(HcProgram *p, int minprec) {
  Ex *l = parse_unary(p);
  for (;;) {
    int i, prec = 0;
    const char *op = NULL;
    for (i = 0; kOps[i].op; i++)
      if (kOps[i].kind == cur(p)->kind) { prec = kOps[i].prec; op = kOps[i].op; break; }
    if (!op || prec < minprec) break;
    {
      int line = cur(p)->line;
      Ex *e;
      advance(p);
      e = new_ex(p, E_BIN, line);
      e->s = (char *)op;
      e->l = l;
      e->r = parse_bin(p, prec + 1);
      l = e;
    }
  }
  return l;
}

static Ex *parse_assign(HcProgram *p) {
  Ex *l = parse_bin(p, 1);
  Tk k = cur(p)->kind;
  if (k == T_ASSIGN || k == T_PLUSEQ || k == T_MINUSEQ || k == T_STAREQ ||
      k == T_SLASHEQ || k == T_PERCENTEQ) {
    Ex *e = new_ex(p, E_ASSIGN, cur(p)->line);
    switch (k) {
      case T_ASSIGN:    e->s = "="; break;
      case T_PLUSEQ:    e->s = "+="; break;
      case T_MINUSEQ:   e->s = "-="; break;
      case T_STAREQ:    e->s = "*="; break;
      case T_SLASHEQ:   e->s = "/="; break;
      default:          e->s = "%="; break;
    }
    advance(p);
    e->l = l;
    e->r = parse_assign(p);
    return e;
  }
  return l;
}

static Ex *parse_expr(HcProgram *p) { return parse_assign(p); }

/* Parse "Type *name" and return the declarator name. */
static char *parse_declarator(HcProgram *p) {
  char *name;
  while (accept(p, T_STAR)) { }
  if (cur(p)->kind != T_IDENT) HcError(p, "line %d: expected a name", cur(p)->line);
  name = cur(p)->s;
  advance(p);
  return name;
}

static St *parse_decl(HcProgram *p, const char *type) {
  St *head = new_st(p, S_DECL, cur(p)->line), **tail = &head->body;
  for (;;) {
    St *d = new_st(p, S_DECL, cur(p)->line);
    d->type = HcStrDup(p, type);
    d->name = parse_declarator(p);
    if (accept(p, T_ASSIGN)) d->e = parse_assign(p);
    *tail = d;
    tail = &d->body;
    if (!accept(p, T_COMMA)) break;
  }
  expect(p, T_SEMI, "';' after declaration");
  return head;
}

static St *parse_block(HcProgram *p) {
  St *b = new_st(p, S_BLOCK, cur(p)->line), **tail = &b->body;
  expect(p, T_LC, "'{'");
  while (cur(p)->kind != T_RC && cur(p)->kind != T_EOF) {
    *tail = parse_stmt(p);
    tail = &(*tail)->next;
  }
  expect(p, T_RC, "'}'");
  return b;
}

static St *parse_stmt(HcProgram *p) {
  int line = cur(p)->line;

  if (cur(p)->kind == T_LC) return parse_block(p);

  if (accept(p, T_SEMI)) return new_st(p, S_BLOCK, line);   /* empty statement */

  if (is_type_tok(p)) {
    char *type = cur(p)->s;
    advance(p);
    return parse_decl(p, type);
  }

  if (accept_ident(p, "if")) {
    St *s = new_st(p, S_IF, line);
    expect(p, T_LP, "'(' after if");
    s->e = parse_expr(p);
    expect(p, T_RP, "')' after if condition");
    s->body = parse_stmt(p);
    if (accept_ident(p, "else")) s->els = parse_stmt(p);
    return s;
  }

  if (accept_ident(p, "while")) {
    St *s = new_st(p, S_WHILE, line);
    expect(p, T_LP, "'(' after while");
    s->e = parse_expr(p);
    expect(p, T_RP, "')' after while condition");
    s->body = parse_stmt(p);
    return s;
  }

  if (accept_ident(p, "do")) {
    St *s = new_st(p, S_DO, line);
    s->body = parse_stmt(p);
    if (!accept_ident(p, "while"))
      HcError(p, "line %d: expected 'while' after do-body", cur(p)->line);
    expect(p, T_LP, "'(' after while");
    s->e = parse_expr(p);
    expect(p, T_RP, "')' after do-while condition");
    expect(p, T_SEMI, "';' after do-while");
    return s;
  }

  if (accept_ident(p, "for")) {
    St *s = new_st(p, S_FOR, line);
    expect(p, T_LP, "'(' after for");
    if (cur(p)->kind != T_SEMI) {
      if (is_type_tok(p)) {
        char *type = cur(p)->s;
        advance(p);
        s->init = parse_decl(p, type);
      } else {
        s->init = new_st(p, S_EXPR, cur(p)->line);
        s->init->e = parse_expr(p);
        expect(p, T_SEMI, "';' in for-init");
      }
    } else {
      advance(p);
    }
    if (cur(p)->kind != T_SEMI) s->e = parse_expr(p);
    expect(p, T_SEMI, "';' in for-condition");
    if (cur(p)->kind != T_RP) {
      s->step = new_st(p, S_EXPR, cur(p)->line);
      s->step->e = parse_expr(p);
    }
    expect(p, T_RP, "')' after for");
    s->body = parse_stmt(p);
    return s;
  }

  if (accept_ident(p, "return")) {
    St *s = new_st(p, S_RETURN, line);
    if (cur(p)->kind != T_SEMI) s->e = parse_expr(p);
    expect(p, T_SEMI, "';' after return");
    return s;
  }

  if (accept_ident(p, "break")) {
    St *s = new_st(p, S_BREAK, line);
    expect(p, T_SEMI, "';' after break");
    return s;
  }

  if (accept_ident(p, "continue")) {
    St *s = new_st(p, S_CONTINUE, line);
    expect(p, T_SEMI, "';' after continue");
    return s;
  }

  /* HolyC: a statement beginning with a string literal prints it.
   *   "Hello\n";            -> Print("Hello\n");
   *   "%d\n",x;             -> Print("%d\n",x);
   */
  if (cur(p)->kind == T_STR) {
    St *s = new_st(p, S_PRINT, line);
    Ex **tail = &s->e;
    *tail = parse_assign(p);
    tail = &(*tail)->next;
    while (accept(p, T_COMMA)) {
      *tail = parse_assign(p);
      tail = &(*tail)->next;
    }
    expect(p, T_SEMI, "';' after print statement");
    return s;
  }

  {
    St *s = new_st(p, S_EXPR, line);
    s->e = parse_expr(p);
    expect(p, T_SEMI, "';' after expression");
    return s;
  }
}

Fun *HcParse(HcProgram *p, const char *filename, St **first_new_top) {
  St *first = NULL;
  St **top_tail;

  if (!p) return NULL;
  p->file = filename;
  p->in_parse = 1;
  p->err_at_eof = 0;
  p->tpos = 0;

  top_tail = p->top_tail;

  while (cur(p)->kind != T_EOF) {
    if (accept(p, T_SEMI)) continue;

    if (is_type_tok(p)) {
      int save = p->tpos;
      char *ret_type = cur(p)->s;
      advance(p);

      /* function definition: Type Name ( ... ) { */
      if (cur(p)->kind == T_IDENT) {
        int save2 = p->tpos;
        char *name = cur(p)->s;
        advance(p);
        if (cur(p)->kind == T_LP) {
          Fun *f = (Fun *)HcAlloc(p, sizeof(Fun));
          char **names = NULL, **types = NULL;
          int n = 0, cap = 0;
          f->name = name;
          /* Stored so callers can tell a value-returning function from a
           * U0 one: the JIT returns I64 in rax either way. */
          f->ret_type = HcStrDup(p, ret_type);
          advance(p);
          if (cur(p)->kind != T_RP) {
            for (;;) {
              const char *ptype = "I64";
              /* skip and record the parameter type: I64 n, U8 *st */
              if (cur(p)->kind == T_IDENT &&
                  (p->tok[p->tpos + 1].kind == T_IDENT ||
                   p->tok[p->tpos + 1].kind == T_STAR)) {
                ptype = cur(p)->s;
                advance(p);
              }
              while (accept(p, T_STAR)) { }
              if (cur(p)->kind != T_IDENT)
                HcError(p, "line %d: expected parameter name", cur(p)->line);
              if (n == cap) {
                char **nn;
                char **nt;
                cap = cap ? cap * 2 : 8;
                nn = (char **)realloc(names, sizeof(char *) * (size_t)cap);
                if (!nn) HcError(p, "out of memory");
                names = nn;
                nt = (char **)realloc(types, sizeof(char *) * (size_t)cap);
                if (!nt) HcError(p, "out of memory");
                types = nt;
              }
              types[n] = HcStrDup(p, ptype);
              names[n++] = cur(p)->s;
              advance(p);
              if (!accept(p, T_COMMA)) break;
            }
          }
          expect(p, T_RP, "')' after parameters");
          if (cur(p)->kind == T_LC) {
            int i;
            f->nparams = n;
            if (n) {
              f->params = (char **)HcAlloc(p, sizeof(char *) * (size_t)n);
              f->param_types = (char **)HcAlloc(p, sizeof(char *) * (size_t)n);
              for (i = 0; i < n; i++) {
                f->params[i] = names[i];
                f->param_types[i] = types[i];
              }
            }
            free(names);
            free(types);
            f->body = parse_block(p);
            f->next = p->funs;
            p->funs = f;
            continue;
          }
          free(names);
          free(types);
          HcError(p,
                  "line %d: function '%s' has no body (prototypes are not supported)",
                  cur(p)->line, name);
        }
        p->tpos = save2;
      }
      p->tpos = save;
    }

    {
      St *s = parse_stmt(p);
      *top_tail = s;
      top_tail = &s->next;
      if (!first) first = s;
    }
  }

  p->top_tail = top_tail;
  p->in_parse = 0;
  p->cur_line = cur(p)->line;
  if (first_new_top) *first_new_top = first;
  return p->funs;
}

Fun *HcLoad(HcProgram *p, const char *src, const char *filename,
            St **first_new_top) {
  HcLex(p, src, filename);
  return HcParse(p, filename, first_new_top);
}

Fun *HcFindFun(HcProgram *p, const char *name) {
  Fun *f;
  if (!p || !name) return NULL;
  for (f = p->funs; f; f = f->next)
    if (!strcmp(f->name, name)) return f;
  return NULL;
}

/* ------------------------------------------------------------------ */
/* brace counter                                                       */
/* ------------------------------------------------------------------ */

int HcBraceDepth(const char *text) {
  int depth = 0;
  const char *q = text;

  if (!text) return 0;

  while (*q) {
    if (*q == '\n') { q++; continue; }
    if (q[0] == '/' && q[1] == '/') { while (*q && *q != '\n') q++; continue; }
    if (q[0] == '/' && q[1] == '*') {
      q += 2;
      while (*q && !(q[0] == '*' && q[1] == '/')) q++;
      if (*q) q += 2;
      continue;
    }
    if (*q == '#' && (q == text || q[-1] == '\n')) {
      while (*q && *q != '\n') q++;
      continue;
    }
    if (*q == '"') {
      q++;
      while (*q && *q != '"') { if (*q == '\\' && q[1]) q++; q++; }
      if (*q) q++;
      continue;
    }
    if (*q == '\'') {
      q++;
      while (*q && *q != '\'') { if (*q == '\\' && q[1]) q++; q++; }
      if (*q) q++;
      continue;
    }
    if (*q == '$') {
      q++;
      while (*q && *q != '$') q++;
      if (*q) q++;
      continue;
    }
    if (*q == '{') { depth++; q++; continue; }
    if (*q == '}') { depth--; q++; continue; }
    q++;
  }
  return depth;
}
