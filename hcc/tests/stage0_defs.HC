/* stage0_defs.HC -- the include target for stage0_prep.HC.
 *
 * Deliberately tiny and self-contained: it proves that #include resolves
 * relative to the including file, that a macro defined here survives into the
 * includer, and that its own conditional section is honoured.
 */
#define DEFS_LIMIT   4
#define DEFS_NAME    "defs"
#define DEFS_GREET   "included!"
#define DEFS_X_Y     6

#ifdef DEFS_LIMIT
  #define DEFS_HAS_LIMIT 1
#endif

#ifndef DEFS_MISSING
  #define DEFS_NO_MISSING 1
#endif

#ifdef DEFS_NEVER_DEFINED
  #error this branch must not be compiled
  #define DEFS_BROKEN 1
#else
  #define DEFS_ELSE_OK 1
#endif
