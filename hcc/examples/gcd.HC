// Euclid, recursive. Compiled by the JIT, no interpreter involved.
I64 Gcd(I64 a, I64 b)
{
  if (b == 0)
    return a;
  return Gcd(b, a % b);
}

I64 Lcm(I64 a, I64 b)
{
  return a / Gcd(a, b) * b;
}

U0 Main()
{
  "gcd(1071,462)=%d\n", Gcd(1071, 462);
  "lcm(21,6)=%d\n", Lcm(21, 6);
  "gcd(17,5)=%d\n", Gcd(17, 5);
}
