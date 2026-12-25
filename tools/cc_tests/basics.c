#include <stdio.h>
#define N 10
#define MAX(a,b) ((a) > (b) ? (a) : (b))
#define SQ(x) ((x)*(x))
enum color { RED, GREEN = 5, BLUE };
typedef struct { int x, y; char name[8]; unsigned short k; } point;
struct list { int v; struct list *next; };
static int counter;
int table[4][3] = { {1,2,3}, {4,5}, {7,8,9} };
const char *names[] = { "zero", "one", "two" };
char msg[] = "hel" "lo\n\x41\101";
point origin = { 3, -4, "orig", 65535 };
signed char sc = -3; unsigned char uc = 253; short sh = -30000; unsigned short us = 40000;
int fact(int n) { return n <= 1 ? 1 : n * fact(n - 1); }
unsigned gcd(unsigned a, unsigned b) { while (b) { unsigned t = a % b; a = b; b = t; } return a; }
void bump(int *p, int by) { *p += by; counter++; }
int is_even(int n);
int is_odd(int n) { return n == 0 ? 0 : is_even(n - 1); }
int is_even(int n) { return n == 0 ? 1 : is_odd(n - 1); }
char low(int v) { return v; }
int many(int a, int b, int c, int d, int e, int f, int g, int h) { return a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g + 8*h; }
int classify(int c) {
    switch (c) {
        case 'a': case 'e': return 1;
        case 1000000: return 2;
        case -1: { int q = 3; return q; }
        default: break;
        case 7: c++; /* fall */
        case 8: return c;
    }
    return -9;
}
int main(void)
{
    int a[N], i, sum = 0;
    for (i = 0; i < N; i++) a[i] = SQ(i) - 3;
    for (int j = 0; j < N; j += 2) { if (j == 4) continue; if (j > 7) break; sum += a[j]; }
    printf("%d %d %d\n", sum, MAX(3, 9), fact(10));
    printf("%u %s %s %d %d\n", gcd(1071, 462), names[2], msg, BLUE, (int)sizeof(point));
    bump(&sum, 100); bump(&a[3], -7);
    printf("%d %d %d\n", sum, a[3], counter);
    point p = origin, *pp = &p;
    pp->x++; ++pp->y; p.k++; pp->name[0] = 'O';
    printf("%d %d %s %d | %d %d %s %u\n", p.x, p.y, p.name, p.k, origin.x, origin.y, origin.name, origin.k);
    printf("%d %d %d %d\n", sc, uc, sh, us);
    sc -= 126; uc += 5; sh -= 5000; us <<= 1;
    printf("%d %d %d %d\n", sc, uc, sh, us);
    printf("%d %d %d\n", is_even(20), is_odd(7), low(300));
    printf("%d\n", many(1, many(1,2,3,4,5,6,7,8), 3, 4, fact(4), 6, 7, 8));
    printf("%d %d %d %d %d %d\n", classify('e'), classify(1000000), classify(-1), classify(7), classify(8), classify(55));
    struct list n3 = { 3, 0 }, n2 = { 2, &n3 }, n1 = { 1, &n2 };
    int t = 0; for (struct list *l = &n1; l; l = l->next) t = t * 10 + l->v;
    printf("%d\n", t);
    int m[3][4]; for (int r = 0; r < 3; r++) for (int c = 0; c < 4; c++) m[r][c] = r * 10 + c;
    int *q = m[1]; q += 2; printf("%d %d %d %d\n", *q, q[-1], *(q + 3), (int)(&m[2][1] - &m[0][0]));
    char buf[20] = "abc"; char *s = buf; while (*s) s++; *s++ = 'd'; *s = 0;
    printf("%s %u %d\n", buf, (unsigned)strlen(buf), buf[15]);
    unsigned u = 0x80000001u; int neg = -17;
    printf("%u %d %u %d %d %d %d\n", u >> 3, neg >> 2, u / 7, neg / 5, neg % 5, u > 5, neg < 3);
    printf("%x %d %d %d\n", ~u, !u, !!u, -neg);
    int z = 5; z = z++ + 1; int w = (z = 4, z + 2);
    printf("%d %d %d\n", w, z ? 11 : 12, (0 && 1) || (z == 4 && w != 6));
    do { z--; } while (z > 0);
    static int st[3] = { [1] = 8 }; st[2] = table[2][1] + table[1][2];
    printf("%d %d %d %d\n", z, st[0], st[1], st[2]);
    u32 h = 2166136261u; for (const char *c = "fnv hash"; *c; c++) { h ^= (u8)*c; h *= 16777619u; }
    printf("%08x %u %5d|%-6s|%c|%.2s|%%\n", h, umulh(h, h), -42, "ab", 'Z', "xyz");
    short arr[] = { -1, 2, -3 }; short *ps = arr; int acc = 0; for (i = 0; i < (int)(sizeof(arr) / sizeof(arr[0])); i++) acc = acc * 7 + *ps++;
    printf("%d %d\n", acc, (int)(ps - arr));
    int k = 0; k += k++ ? 1 : 2; i = 3; a[i++] = 9; a[--i]++; a[i] <<= 2; a[i] |= 1; a[i] ^= 0xFF; a[i] %= 100; a[i] /= 3; a[i] -= 1; a[i] *= -5;
    printf("%d %d\n", a[3], i);
    return sum & 0x7f;
}
