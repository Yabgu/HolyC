// Parameter-mapping regression: each slot must observe its own argument.
I64 First(I64 a, I64 b)
{
  return a;
}

I64 Second(I64 a, I64 b)
{
  return b;
}

I64 Sub(I64 a, I64 b)
{
  return a - b;
}

U0 Main()
{
  "%d %d %d\n", First(10,3), Second(10,3), Sub(10,3);
}
