// EXPECT_R0: 248
// Two subscripts through a pointer to an array: the second one was treated
// as another pointer step and returned the row's address instead of loading.
int m[2][3];
int cube[2][2][3];
char *names[2];
int main() {
    int i;
    int (*p)[3];
    int (*c)[2][3];
    char **pp;
    for (i = 0; i < 6; i++) m[i / 3][i % 3] = 10 * (i + 1);
    cube[1][1][2] = 77;
    names[0] = "ab"; names[1] = "cde";
    p = m; c = cube; pp = names;
    /* 40 + 30 + 77 + 'e' (101) */
    return p[1][0] + p[0][2] + c[1][1][2] + pp[1][2];
}
