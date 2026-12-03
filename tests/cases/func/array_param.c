// EXPECT_R0: 1094
// A parameter declared as an array is a pointer: it was left as an array
// type, so its "address" was taken from a stack offset it does not have.
int sum(int a[], int n) { int s = 0; int i; for (i = 0; i < n; i++) s += a[i]; return s; }
int sum4(int a[4]) { return a[0] + a[1] + a[2] + a[3]; }
int row(int m[][3], int r) { return m[r][0] + m[r][1] + m[r][2]; }
int size(char s[]) { return sizeof(s); }
int set(int a[], int i, int v) { a[i] = v; return a[i]; }
int main() {
    int v[4];
    int m[2][3];
    char c[10];
    int i;
    v[0] = 1; v[1] = 2; v[2] = 3; v[3] = 4;
    for (i = 0; i < 6; i++) m[i / 3][i % 3] = 10 * (i + 1);
    /* 10 + 10 + 150 + 4 + 900 + 20 */
    return sum(v, 4) + sum4(v) + row(m, 1) + size(c) + set(v, 2, 900) + sum(v, 2) * 0 + 20;
}
