/* lex_fixture.HC -- in-repo lexer coverage for hcc.

   Section 7 of run_tests.ps1 lexes this file, so the test no longer needs
   anything outside this repository. Nothing here is parsed or executed: it
   only has to lex cleanly, and the comments below double as tripwires.

   Block comment: none of this may reach the token stream.
     block_sentinel_AAA  <<= >>= -> :: @ $ '"' 0xBAD
   A block comment spans lines on purpose.
*/

// Line comment: line_sentinel_BBB must vanish, and so must '\' and '*'.
// A comment may hold unbalanced quotes: " and ' are inert here.

#define LEX_MAX       0x1F2A
#define LEX_MASK      0x00FF
#define LEX_BINARY    0b1010
#define LEX_NAME      "holy"
#define LEX_CHAR      'Q'
#define LEX_MULTI     'HOLY'
#define LEX_FLOAT     2.5
#define LEX_EXP       1e10
#define LEX_NEGEXP    2.5E-3
#define LEX_SUM(a, b) \
  ((a) + (b))
// The include targets live beside this file: the preprocessor resolves a
// quoted name relative to the including file first.
#include "lex_inc.HC"

class CShape
{
  U0 Draw(I64 x, I64 y);
  I64 area;
};

U0 Main()
{
  I64 i = 0x1F2A, j = 3.5, k;
  F64 f = 2.5E-3;
  U8 *s = "a\tb\nc\"d\\e";

  /* operators, in precedence-ish order */
  i = i + 1 - 2 * 3 / 4 % 5;
  i++; j--; i += 1; j -= 2; k *= 3; k /= 4; k %= 5;
  if (i == j && i != k || !k) i = 0;
  i = (i < j) + (i <= j) + (i > j) + (i >= j);
  i = (i & 0xFF) | (i ^ 0x0F) & ~i;
  i = (i << 2) >> 1;
  i = i ? i : k;

  switch (i) {
    case 0: break;
    case 1: k = 'A'; break;
    case 2: k = '\n'; break;
    case 3: k = '\''; break;
    case 4: k = '\\'; break;
    case 5: k = 'AB'; break;      /* multi-char literal */
    dft:   k = 0;
  }

  "%d %s\n", i, s;
}
