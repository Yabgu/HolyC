#!/bin/sh
# check_warnings.sh -- compile every Stage 0 translation unit at the warning
# level this project promises and report anything that is not clean.
#
#   sh hcc/tests/check_warnings.sh
#
# The promise (CMakeLists.txt, holyc_warnings) is MSVC /W4 and, on GCC/Clang,
# -Wall -Wextra. That is what this script enforces and what must be zero.
#
# -Wpedantic is reported separately and is NOT a failure, because a JIT must
# convert between function and object pointers to bake code addresses into its
# own instruction stream, and ISO C forbids that by definition. Everything else
# at -Wpedantic should still be clean, so the section remains useful.
#
# Exit status is the number of units that warned at the promised level.
set -u

root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root" || exit 1

sources="libholyc/src/hc_front.c libholyc/src/hc_interp.c libholyc/src/hc_jit.c spike/src/hcrt.c spike/src/jit.c hcc/hcc_main.c holyshell/main.c libholyc/tests/test_session.c spike/tests/test_main.c"

fail=0
for cc in gcc clang; do
  command -v "$cc" >/dev/null 2>&1 || continue

  echo "== $cc -std=c99 -Wall -Wextra (the promised level)"
  for f in $sources; do
    out=$("$cc" -std=c99 -Wall -Wextra -O2 \
          -Ilibholyc/include -Ispike/include -fsyntax-only "$f" 2>&1)
    if [ -n "$out" ]; then
      echo "--- $f"
      echo "$out"
      fail=$((fail + 1))
    fi
  done

  echo "== $cc -std=c99 -Wall -Wextra -Wpedantic (informational)"
  for f in $sources; do
    out=$("$cc" -std=c99 -Wall -Wextra -Wpedantic -O2 \
          -Ilibholyc/include -Ispike/include -fsyntax-only "$f" 2>&1)
    if [ -n "$out" ]; then
      echo "--- $f"
      echo "$out"
    fi
  done
done

if [ "$fail" -eq 0 ]; then
  echo "clean: no warnings at -Wall -Wextra"
fi
exit "$fail"
