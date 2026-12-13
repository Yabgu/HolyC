/* stage0_prep.HC -- the preprocessor, end to end.
 *
 * Covers every directive Stage 0 promises, then uses the results in real code
 * so a macro that silently expanded to nothing would be caught:
 *   #define NAME VALUE      object-like macro
 *   #define NAME            flag macro (stands for 1 in code)
 *   #undef NAME             removes a definition
 *   #ifdef / #ifndef / #else / #endif, including nesting
 *   #include "file"         resolved relative to this file
 *
 * The guard below makes a second inclusion of the same file a no-op, which is
 * the pattern a HolyC compiler header would use.
 */
#ifndef STAGE0_PREP_HC
#define STAGE0_PREP_HC

#include "stage0_defs.HC"

/* ---- object-like macros ---- */
#define ANSWER        42
#define GREETING      "hello from a macro"
#define NEGATIVE      (-100)
#define SUM_3         1 + 2 + 3
#define NESTED        ANSWER
#define U8_MAX_VAL    255
#define MASK          0xFF
#define SHIFTED       (3 << 4)
#define NAME_SUFFIX   stage0

/* ---- a flag macro: `#define NAME` with no value ---- */
#define FLAG_ON
#define ANOTHER_FLAG

/* ---- a nested #ifdef ladder ---- */
#ifdef ANSWER
  #ifdef FLAG_ON
    #define LADDER 11
  #else
    #define LADDER 12
  #endif
#else
  #define LADDER 13
#endif

/* ---- #undef ---- */
#define GOING_AWAY 99
#undef GOING_AWAY
#ifdef GOING_AWAY
  #define UNDEF_TEST 0
#else
  #define UNDEF_TEST 1
#endif

/* Redefinition replaces the body. */
#define REASSIGNED 1
#undef REASSIGNED
#define REASSIGNED 2

/* An empty conditional block must not disturb the line numbering. */
#ifdef NEVER_SET
  this text would not even lex: @@@ ###
#endif

/* A macro used where a type is expected. */
#define COUNT 3

/* A body may carry a trailing comment. The comment is not part of the value,
 * and expanding the macro must not comment out the rest of the calling line. */
#define WITH_BLOCK_CMT 17  /* not part of the value */
#define WITH_LINE_CMT  18  // nor is this

U0 Main()
{
  I64 answer = ANSWER;
  I64 neg = NEGATIVE;
  I64 sum = SUM_3;
  I64 nested = NESTED;
  I64 flag = FLAG_ON;
  I64 nested_flag = ANOTHER_FLAG;
  I64 both_flags = FLAG_ON + ANOTHER_FLAG;
  I64 limit = DEFS_LIMIT;
  I64 from_include = DEFS_X_Y;
  I64 arr[COUNT];
  I64 i, total = 0;
  U8 *name = DEFS_NAME;
  U8 *greet = DEFS_GREET;
  I64 macro_str_len;

  "answer=%d neg=%d sum=%d nested=%d\n", answer, neg, sum, nested;
  "flags=%d %d %d\n", flag, nested_flag, both_flags;
  "ladder=%d undef_test=%d reassigned=%d\n", LADDER, UNDEF_TEST, REASSIGNED;
  "include=%d %d %d %d\n", limit, from_include, DEFS_HAS_LIMIT, DEFS_NO_MISSING;
  "else_branch=%d\n", DEFS_ELSE_OK;
  "greet=%s name=%s\n", greet, name;

  macro_str_len = StrLen(GREETING);
  "greeting_len=%d mask=%d shifted=%d u8max=%d\n", macro_str_len, MASK, SHIFTED, U8_MAX_VAL;
  "macro_comments=%d %d\n", WITH_BLOCK_CMT, WITH_LINE_CMT;

  for (i = 0; i < COUNT; i++) {
    arr[i] = i * i;
    total += arr[i];
  }
  "count=%d total=%d arr2=%d\n", COUNT, total, arr[2];
}

#endif /* STAGE0_PREP_HC */
