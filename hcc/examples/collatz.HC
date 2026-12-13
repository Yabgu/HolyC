// Loops, branches and integer state - all compiled.
I64 Steps(I64 n)
{
  I64 c = 0;
  while (n != 1) {
    if (n % 2 == 0)
      n = n / 2;
    else
      n = 3 * n + 1;
    c++;
  }
  return c;
}

U0 Main()
{
  I64 i;
  for (i = 1; i <= 10; i++)
    "steps(%d)=%d\n", i, Steps(i);
}
