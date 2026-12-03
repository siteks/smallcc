// EXPECT_R0: -2147483438
// Jump threading sent a predecessor past a block that still held live copies
// (a signedness-changing copy survives copy propagation), so they never ran.
int g;
int f(int q, int a, int b, int y) {
    int c;
    if (q) c = a < b; else c = a > b;
    unsigned x = (unsigned)y;
    if (c) return x >> 1;
    return 5;
}
int h(int q, int a, int b, int y) {
    int c;
    unsigned char x;
    if (q) c = a < b; else c = a > b;
    x = 7;
    if (c) return x + y;
    return 5;
}
int main() {
    g = 1;
    return f(g - 1, 2, 1, -8) + h(g - 1, 2, 1, 100) * 2;   /* 0x7ffffffc + 214 */
}
