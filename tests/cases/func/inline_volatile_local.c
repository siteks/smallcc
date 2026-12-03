// EXPECT_R0: 42
// An inlined function's volatile local lives in memory, but the plain inliner
// gave it no slot in the caller's frame: the store landed below sp and the
// next call's pushes overwrote it.
int deep(int n) { return n ? deep(n - 1) + 1 : 0; }   /* a real call: recursion is not inlined */
int scale(int x, int k)
{
    volatile int t = x * k;
    deep(x);
    return t + 10;
}
int g;
int main(void)
{
    g = 4;
    return scale(g, 8);
}
