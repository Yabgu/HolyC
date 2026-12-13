/* stage0_ptr_class.HC -- types, globals, pointers, arrays, casts and classes.
 *
 * Everything here is written the way a compiler would use it: a linked list of
 * heap nodes, a string buffer walked byte by byte, a union used for type
 * punning, and a table of structs indexed arithmetically. The program prints a
 * fixed transcript so `hcc run` and `hcc interp` can be compared literally.
 */

/* ---- classes: self-referential, nested, and a union ---- */
class Node
{
  I64 val;
  Node *next;
};

class Point
{
  I64 x;
  I64 y;
};

class Rect
{
  Point lo;
  Point hi;
  I64 tag;
};

union Bits
{
  I64 whole;
  U8  bytes[8];
};

struct Pair
{
  U8 a;
  U8 b;
};

/* ---- top-level globals: scalars, arrays, pointers ---- */
I64 g_x = 1;
I64 g_y;
U8 g_buf[256];
Node *g_head;
I64 g_table[4] = { 10, 20, 30, 40 };

U0 Push(I64 v)
{
  Node *n = (Node *)MAlloc(sizeof(Node));
  n->val = v;
  n->next = g_head;
  g_head = n;
}

I64 SumList()
{
  Node *p = g_head;
  I64 total = 0;
  while (p) {
    total += p->val;
    p = p->next;
  }
  return total;
}

U0 PrintPoint(Point *p)
{
  "point=(%d,%d)\n", p->x, p->y;
}

U0 Main()
{
  /* sizeof on primitives, pointers and classes */
  "sizes=%d %d %d %d %d %d %d\n",
      sizeof(U8), sizeof(I16), sizeof(I32), sizeof(I64),
      sizeof(U8 *), sizeof(Node), sizeof(Bits);

  /* globals and comma declarations */
  I64 a = 3, b = 4, c;
  c = a + b;
  g_y = c * 2;
  "globals=%d %d\n", g_x, g_y;

  /* a global array, indexed, and its address arithmetic */
  g_table[2] = g_table[0] + g_table[1];
  "table=%d %d %d %d sum=%d\n",
      g_table[0], g_table[1], g_table[2], g_table[3],
      g_table[0] + g_table[1] + g_table[2] + g_table[3];

  /* local arrays of several element sizes */
  {
    U8 buf[64];
    I64 arr[8];
    I64 i;
    for (i = 0; i < 8; i++) arr[i] = i * i;
    for (i = 0; i < 5; i++) buf[i] = (U8)('a' + i);
    buf[5] = 0;
    "local=%s arr5=%d arr7=%d\n", buf, arr[5], arr[7];
    "sum_arr=%d\n", arr[0] + arr[1] + arr[2] + arr[3] + arr[4] + arr[5] + arr[6] + arr[7];
  }

  /* address-of, dereference, pointer arithmetic */
  {
    I64 v = 1234;
    I64 *p = &v;
    I64 **pp = &p;
    *p = *p + 1;
    "deref=%d via_pp=%d\n", v, **pp;
    *p += 10;
    "*p after +=10: %d\n", v;

    I64 arr[5];
    I64 *q = arr;
    I64 i;
    for (i = 0; i < 5; i++) *(q + i) = i * 10;
    q++;
    "ptrarith=%d %d diff=%d\n", *q, q[2], (I64)(&arr[4] - &arr[0]);
    q--;
    "after_dec=%d\n", *q;
  }

  /* typed loads and stores: each width must round-trip through its own slot */
  {
    U8  u8 = 300;
    I8  i8 = -5;
    U16 u16 = 70000;
    I16 i16 = -30000;
    U32 u32 = 4000000000;
    I32 i32 = -2000000000;
    U64 u64 = 1234567890123;
    I64 i64 = -1234567890123;
    F64 f = 2.5;
    "typed=%d %d %d %d %d %d %d %d %f\n",
        u8, i8, u16, i16, u32, i32, u64, i64, f * 2.0;
    "cast8=%d cast32=%d\n", (U8)300, (I32)3000000000;
  }

  /* ---- classes ---- */
  {
    Rect r;
    Point *pp = &r.hi;
    r.lo.x = 1;
    r.lo.y = 2;
    r.hi.x = 30;
    r.hi.y = 40;
    r.tag = 7;
    PrintPoint(&r.lo);
    PrintPoint(pp);
    "rect area=%d tag=%d\n", (r.hi.x - r.lo.x) * (r.hi.y - r.lo.y), r.tag;
    "offsets: Rect=%d Point=%d Pair=%d\n", sizeof(Rect), sizeof(Point), sizeof(Pair);
  }

  /* a union aliases its members */
  {
    Bits bits;
    bits.whole = 0;
    bits.bytes[0] = 1;
    bits.bytes[1] = 2;
    "union=%d %d %d\n", bits.whole, bits.bytes[0], bits.bytes[1];
  }

  /* a class with a pointer member, allocated from the heap */
  {
    Point *pts = (Point *)MAlloc(sizeof(Point) * 3);
    Point *walk = pts;
    I64 i;
    for (i = 0; i < 3; i++) {
      walk->x = i;
      walk->y = i * i;
      walk++;
    }
    "pts=%d %d %d %d\n", pts[0].x, pts[1].y, pts[2].x, pts[2].y;
    Free((U8 *)pts);
  }

  /* a linked list of heap nodes, built and walked */
  Push(10);
  Push(20);
  Push(30);
  "list_sum=%d head=%d next=%d\n", SumList(),
      g_head->val, g_head->next->val;

  /* the head of the list is a class pointer in a global */
  {
    Node *n = g_head;
    while (n->next) n = n->next;
    "tail=%d\n", n->val;
  }

  /* a string buffer walked with typed stores */
  {
    U8 *s = g_buf;
    I64 i;
    for (i = 0; i < 6; i++) s[i] = (U8)('0' + i);
    s[6] = 0;
    "g_buf=%s len=%d\n", s, StrLen(s);
  }

  /* casts between pointer types */
  {
    I64 v = 0x0000000100000002;
    U8 *bytes = (U8 *)&v;
    "little_endian=%d %d\n", bytes[0], bytes[7];
    "roundtrip=%d\n", *(I64 *)bytes == v;
  }

  /* sizeof an expression, not just a type */
  {
    I64 x = 0;
    U8 *p = 0;
    "sizeof_expr=%d %d %d\n", sizeof x, sizeof p, sizeof(g_table);
  }
}
