/* lex_inc.HC -- an in-repo target for #include in lex_fixture.HC.
 *
 * The fixture must lex without depending on anything outside this repository,
 * so the two names it includes live here beside it. Keeping it tiny makes it
 * obvious that a token from this file appearing in the lexer dump means the
 * include really was spliced in.
 */
#define LEX_INC_MARK 1
