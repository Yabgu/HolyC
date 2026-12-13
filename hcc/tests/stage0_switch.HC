/* stage0_switch.HC -- switch/case/dft and loop control.
 *
 * A HolyC compiler's front end is one long switch over token kinds, so this
 * program exercises exactly the shapes that appear there: dense case labels,
 * fall-through, a default in the middle, nested switches, a switch inside a
 * loop, and break/continue at both levels.
 */

I64 Classify(I64 k)
{
  I64 out = 0;
  switch (k) {
    case 0:  out = 100; break;
    case 1:  out = 101; break;
    case 2:  out = 102; break;
    case 10: out = 110; break;
    case 11: out = 111; break;
    dft:     out = -1;  break;
  }
  return out;
}

/* Deliberate fall-through: two labels share one body. */
I64 FallThrough(I64 k)
{
  I64 n = 0;
  switch (k) {
    case 0:
    case 1:
    case 2:
      n = 30;
      break;
    case 3:
      n = 3;
      /* falls into the next case on purpose */
    case 4:
      n = n + 40;
      break;
    dft:
      n = 99;
  }
  return n;
}

/* A default label that appears before the matching case. */
I64 DefaultEarly(I64 k)
{
  I64 r;
  switch (k) {
    dft:
      r = 7;
      break;
    case 5:
      r = 55;
      break;
  }
  return r;
}

/* case labels must be constant expressions. */
#define KIND_A 20
#define KIND_B (KIND_A + 1)

I64 Labels(I64 k)
{
  switch (k) {
    case KIND_A: return 1;
    case KIND_B: return 2;
    case 'x':    return 3;
    case -4:     return 4;
    dft:         return 0;
  }
}

U0 Main()
{
  I64 i;

  "classify:";
  for (i = -1; i <= 12; i++)
    "%d,%d ", i, Classify(i);
  "\n";

  "fall:";
  for (i = 0; i <= 5; i++)
    "%d,%d ", i, FallThrough(i);
  "\n";

  "default_early=%d %d\n", DefaultEarly(5), DefaultEarly(6);
  "labels=%d %d %d %d %d\n", Labels(20), Labels(21), Labels('x'), Labels(-4), Labels(0);

  /* switch inside a loop: break leaves the switch, continue the loop */
  {
    I64 hits = 0, skips = 0;
    for (i = 0; i < 10; i++) {
      switch (i % 3) {
        case 0:
          hits++;
          break;
        case 1:
          skips++;
          continue;
        dft:
          skips += 10;
          break;
      }
      hits += 100;
    }
    "loop_switch hits=%d skips=%d\n", hits, skips;
  }

  /* nested switch */
  {
    I64 a, b, combos = 0;
    for (a = 0; a < 3; a++) {
      for (b = 0; b < 3; b++) {
        switch (a) {
          case 0:
            switch (b) {
              case 0: combos += 1; break;
              case 1: combos += 2; break;
              dft:    combos += 3; break;
            }
            break;
          case 1:
            combos += 10;
            break;
          dft:
            switch (b) {
              dft: combos += 100; break;
            }
            break;
        }
      }
    }
    "nested=%d\n", combos;
  }

  /* for(init; cond; step) with break and continue */
  {
    I64 sum = 0, seen = 0;
    I64 j;
    for (j = 0; j < 20; j++) {
      if (j % 2) continue;
      if (j > 12) break;
      sum += j;
      seen++;
    }
    "for sum=%d seen=%d\n", sum, seen;
  }

  /* a for with a declaration in the initialiser, and a comma-free step */
  {
    I64 total = 0;
    for (I64 k = 1; k <= 5; k++) total += k * k;
    "for_decl total=%d\n", total;
  }

  /* while and do-while with break/continue */
  {
    I64 n = 0, w = 0;
    while (n < 10) {
      n++;
      if (n == 3) continue;
      if (n == 8) break;
      w += n;
    }
    "while n=%d w=%d\n", n, w;

    n = 0;
    do {
      n++;
      if (n % 2 == 0) continue;
      w += 1000;
    } while (n < 5);
    "dowhile n=%d w=%d\n", n, w;
  }

  /* an empty switch body and a switch whose only label never matches */
  {
    switch (0) { }
    switch (99) {
      case 1: "unreachable\n"; break;
    }
    "empty_switch ok\n";
  }
}
