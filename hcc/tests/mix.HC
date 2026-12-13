// Pure-integer function: a candidate for the x86-64 JIT.
I64 Mix(I64 a, I64 b)
{
  return (a*b + a/b) - (a % b) + (a << 2) + (b >> 1) + (a < b) + (a == b);
}

U0 Main()
{
  "Mix(7,3)=%d\n", Mix(7, 3);
}
