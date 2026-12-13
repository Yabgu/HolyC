/* stage0_argv.HC -- Main(argc, argv) and Exit(code).
 *
 * The harness passes arguments after the file name. argv[0] is the script, so
 * a program that wants its first user argument reads argv[1]. With the extra
 * flag "--exit N" the program exits with status N, which is how a compiler's
 * main() reports failure.
 *
 * Prints a fixed transcript when run normally, so `run` and `interp` can be
 * compared literally.
 */

U0 Main(I64 argc, U8 **argv)
{
  I64 i;

  "argc=%d\n", argc;
  if (argc > 0 && argv[0]) {
    I64 n = StrLen(argv[0]);
    /* the file name must end in .HC, whatever the directory prefix is */
    "argv0_has_hc=%d\n",
        n >= 3 && argv[0][n - 3] == '.' && argv[0][n - 2] == 'H' && argv[0][n - 1] == 'C';
    "argv0_is_nonempty=%d\n", n > 0;
  }

  for (i = 1; i < argc; i++)
    "%d=%s\n", i, argv[i];

  /* Optional exit-status probe. */
  if (argc >= 3 && argv[1] && StrCmp(argv[1], "--exit") == 0) {
    I64 code = ToI64(argv[2]);
    "exiting=%d\n", code;
    Exit(code);
  }

  "done\n";
}
