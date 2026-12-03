// EXPECT_R0: 405
// A phi created by frame promotion sat on a critical edge that was split
// before the phi existed; out-of-SSA then put its copy on the loop exit path too.
struct S { int a; int b; };
int g;
int main() {
    struct S s;
    int old;
    s.a = 0;
    s.b = 7;
    do {
        old = s.a;
        s.a = old + 1;
        g++;
    } while (g < 5);
    return old * 100 + g;      /* expect 405 */
}
