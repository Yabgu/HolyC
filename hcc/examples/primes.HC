// Nested loops, early returns, a Bool function.
Bool IsPrime(I64 n)
{
  I64 d;
  if (n < 2)
    return FALSE;
  for (d = 2; d * d <= n; d++)
    if (n % d == 0)
      return FALSE;
  return TRUE;
}

U0 Main()
{
  I64 n, cnt = 0;
  for (n = 2; n < 100; n++)
    if (IsPrime(n))
      cnt++;
  "primes below 100: %d\n", cnt;
}
