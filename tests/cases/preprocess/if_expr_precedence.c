// EXPECT_R0: 42
// Every binary operator level of the #if evaluator, with a trailing // comment.
#if 1 + 2 * 3 != 7 || (10 - 4 - 3) != 3 || 100 / 5 / 2 != 10 || 7 % 4 != 3
#error arith
#endif
#if (1 << 3 | 1) != 9 || (6 & 3 ^ 1) != 3 || !(2 < 3 && 3 <= 3 && 4 > 3 && 4 >= 4)
#error bits
#endif
#if 1 < 2 == 1 && 5 >> 1 == 2 && (1 || 0 && 0) && -3 + 5 == 2 && ~0 == -1 && 8 / 0 == 0
int ok = 1;
#else
#error mixed
#endif
#define A 3
#if defined(A) && A * A == 9 && !defined B // trailing comment
int main() { return ok + 41; }
#endif
