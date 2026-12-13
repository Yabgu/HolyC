U0 Main()
{
  I64 i = 0, sum = 0;
  F64 x = 2.0;
  U8 *greeting = "holy";

  while (i < 5) {
    sum += i;
    i++;
  }
  "sum=%d\n", sum;

  do {
    sum--;
  } while (sum > 7);
  "after do-while sum=%d\n", sum;

  if (x * x == 4.0)
    "sqrt-ish ok: %s %d %f\n", greeting, 0x1F + 'B', x * 1.5;
  else
    "unexpected\n";

  "%X %c %s\n", 255, 'H', greeting;
}
