/* stage1/lex.HC -- the lexer.
 *
 * The Unlicense (public domain). No TempleOS code.
 *
 * Turns the preprocessed text in g_src into g_tok. Identifiers and string
 * literals are interned in the string pool, so comparing two names is an
 * integer compare. Numbers follow Stage 0 exactly: 0x hex, 0b binary, and a
 * decimal form that becomes a float the moment it carries '.' or an exponent.
 */

#ifndef STAGE1_LEX_HC
#define STAGE1_LEX_HC

#include "pp.HC"

I64 HexVal(I64 c)
{
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

U0 PushTok(I64 kind, I64 val, I64 off, I64 line)
{
  if (g_ntok >= MAX_TOK) FatalMsg("too many tokens");
  g_tok[g_ntok].kind = kind;
  g_tok[g_ntok].val = val;
  g_tok[g_ntok].off = off;
  g_tok[g_ntok].line = line;
  g_ntok = g_ntok + 1;
}

/* Punctuation at s[i]; longest match first. Returns the code (0 if none) and
 * sets *plen. */
I64 PunctAt(I64 i, I64 *plen)
{
  I64 c;
  I64 d;
  I64 e;

  c = g_src[i];
  d = 0;
  e = 0;
  if (i + 1 < g_srclen) d = g_src[i + 1];
  if (i + 2 < g_srclen) e = g_src[i + 2];

  *plen = 1;
  if (c == '(') return P_LP;
  if (c == ')') return P_RP;
  if (c == '[') return P_LB;
  if (c == ']') return P_RB;
  if (c == '{') return P_LC;
  if (c == '}') return P_RC;
  if (c == ';') return P_SEMI;
  if (c == ',') return P_COMMA;
  if (c == '?') return P_QUESTION;
  if (c == '~') return P_TILDE;
  if (c == ':') return P_COLON;
  if (c == '.') return P_DOT;
  if (c == '^') return P_CARET;
  if (c == '&') { if (d == '&') { *plen = 2; return P_ANDAND; } return P_AMP; }
  if (c == '|') { if (d == '|') { *plen = 2; return P_OROR; } return P_PIPE; }
  if (c == '=') { if (d == '=') { *plen = 2; return P_EQ; } return P_ASSIGN; }
  if (c == '!') { if (d == '=') { *plen = 2; return P_NE; } return P_NOT; }
  if (c == '<') {
    if (d == '<') { *plen = 2; return P_SHL; }
    if (d == '=') { *plen = 2; return P_LE; }
    return P_LT;
  }
  if (c == '>') {
    if (d == '>') { *plen = 2; return P_SHR; }
    if (d == '=') { *plen = 2; return P_GE; }
    return P_GT;
  }
  if (c == '+') {
    if (d == '+') { *plen = 2; return P_INC; }
    if (d == '=') { *plen = 2; return P_PLUSEQ; }
    return P_PLUS;
  }
  if (c == '-') {
    if (d == '-') { *plen = 2; return P_DEC; }
    if (d == '=') { *plen = 2; return P_MINUSEQ; }
    if (d == '>') { *plen = 2; return P_ARROW; }
    return P_MINUS;
  }
  if (c == '*') { if (d == '=') { *plen = 2; return P_STAREQ; } return P_STAR; }
  if (c == '/') { if (d == '=') { *plen = 2; return P_SLASHEQ; } return P_SLASH; }
  if (c == '%') { if (d == '=') { *plen = 2; return P_PERCENTEQ; } return P_PERCENT; }
  return 0;
}

/* One escape sequence, with *pi just past the backslash. Returns the byte. */
I64 EscChar(I64 *pi)
{
  I64 i;
  I64 c;
  I64 v;
  i = *pi;
  if (i >= g_srclen) return 0;
  c = g_src[i];
  if (c == 'n') { *pi = i + 1; return 10; }
  if (c == 't') { *pi = i + 1; return 9; }
  if (c == 'r') { *pi = i + 1; return 13; }
  if (c == '0') { *pi = i + 1; return 0; }
  if (c == '\\') { *pi = i + 1; return 92; }
  if (c == '"') { *pi = i + 1; return 34; }
  if (c == '\'') { *pi = i + 1; return 39; }
  if (c == 'b') { *pi = i + 1; return 8; }
  if (c == 'f') { *pi = i + 1; return 12; }
  if (c == 'v') { *pi = i + 1; return 11; }
  if (c == 'a') { *pi = i + 1; return 7; }
  if (c == 'x' || c == 'X') {
    i = i + 1;
    v = 0;
    while (HexVal(g_src[i]) >= 0) {
      v = v * 16 + HexVal(g_src[i]);
      i++;
    }
    *pi = i;
    return v;
  }
  *pi = i + 1;
  return c;
}

U0 LexRun()
{
  I64 i;
  I64 line;
  I64 n;
  I64 c;
  I64 st;
  I64 len;
  I64 val;
  I64 q;
  I64 plen;
  Buf sb;
  U8 num[64];

  n = g_srclen;
  i = 0;
  line = 1;
  BufInit(&sb, 256);
  g_ntok = 0;
  g_nfconst = 0;

  while (i < n) {
    c = g_src[i];

    if (c == '\n') { line = line + 1; i++; continue; }
    if (IsBlank(c)) { i++; continue; }

    if (c == '/' && i + 1 < n && g_src[i + 1] == '/') {
      while (i < n && g_src[i] != '\n') i++;
      continue;
    }
    if (c == '/' && i + 1 < n && g_src[i + 1] == '*') {
      i = i + 2;
      while (i + 1 < n && !(g_src[i] == '*' && g_src[i + 1] == '/')) {
        if (g_src[i] == '\n') line = line + 1;
        i++;
      }
      i = i + 2;
      continue;
    }

    if (c == '"') {
      BufReset(&sb);
      i++;
      while (i < n && g_src[i] != '"') {
        if (g_src[i] == '\\') {
          i++;
          BufChar(&sb, EscChar(&i));
        } else {
          if (g_src[i] == '\n') line = line + 1;
          BufChar(&sb, g_src[i]);
          i++;
        }
      }
      if (i >= n) { ErrLine(line, "unterminated string"); break; }
      i++;
      PushTok(TK_STR, sb.n, StrIntern(sb.p, sb.n), line);
      continue;
    }

    if (c == '\'') {
      I64 v;
      I64 cnt;
      i++;
      v = 0;
      cnt = 0;
      while (i < n && g_src[i] != '\'') {
        if (g_src[i] == '\\') {
          i++;
          val = EscChar(&i);
        } else {
          val = g_src[i];
          if (g_src[i] == '\n') line = line + 1;
          i++;
        }
        if (cnt >= 8) ErrLine(line, "char constant limited to 8 characters");
        v = v + (val * (1 << (8 * cnt)));
        cnt++;
      }
      if (i >= n) { ErrLine(line, "unterminated char constant"); break; }
      i++;
      PushTok(TK_CHAR, v, 0, line);
      continue;
    }

    if (c >= '0' && c <= '9') {
      st = i;
      val = 0;
      if (c == '0' && i + 1 < n && (g_src[i + 1] == 'x' || g_src[i + 1] == 'X')) {
        i = i + 2;
        while (HexVal(g_src[i]) >= 0) { val = val * 16 + HexVal(g_src[i]); i++; }
        PushTok(TK_INT, val, 0, line);
        continue;
      }
      if (c == '0' && i + 1 < n && (g_src[i + 1] == 'b' || g_src[i + 1] == 'B')) {
        i = i + 2;
        while (g_src[i] == '0' || g_src[i] == '1') {
          val = val * 2 + (g_src[i] - '0');
          i++;
        }
        PushTok(TK_INT, val, 0, line);
        continue;
      }
      {
        I64 isflt;
        I64 k;
        isflt = 0;
        while (i < n && g_src[i] >= '0' && g_src[i] <= '9') i++;
        if (i + 1 < n && g_src[i] == '.' && g_src[i + 1] >= '0' && g_src[i + 1] <= '9') {
          isflt = 1;
          i++;
          while (i < n && g_src[i] >= '0' && g_src[i] <= '9') i++;
        }
        if (i < n && (g_src[i] == 'e' || g_src[i] == 'E')) {
          isflt = 1;
          i++;
          if (i < n && (g_src[i] == '+' || g_src[i] == '-')) i++;
          while (i < n && g_src[i] >= '0' && g_src[i] <= '9') i++;
        }
        len = i - st;
        if (len > 60) len = 60;
        for (k = 0; k < len; k++) num[k] = g_src[st + k];
        num[len] = 0;
        if (isflt) {
          if (g_nfconst >= MAX_FLT) FatalMsg("too many float literals");
          g_fconst[g_nfconst] = ToF64(num);
          PushTok(TK_FLT, g_nfconst, 0, line);
          g_nfconst = g_nfconst + 1;
        } else {
          val = 0;
          for (k = 0; k < len; k++) val = val * 10 + (num[k] - '0');
          PushTok(TK_INT, val, 0, line);
        }
      }
      continue;
    }

    if (IsIdStart(c)) {
      st = i;
      while (i < n && IsIdChar(g_src[i])) i++;
      PushTok(TK_ID, 0, StrIntern(g_src + st, i - st), line);
      continue;
    }

    q = PunctAt(i, &plen);
    if (q != 0) {
      PushTok(TK_P, q, i, line);
      i = i + plen;
      continue;
    }

    {
      U8 msg[64];
      StrPrint(msg, "unexpected character '%c'", c);
      ErrLine(line, msg);
      i++;
    }
  }

  PushTok(TK_EOF, 0, 0, line);
  Free(sb.p);
}

#endif /* STAGE1_LEX_HC */
