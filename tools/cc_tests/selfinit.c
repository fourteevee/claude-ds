// Initializers that use the variable itself, and bool.
struct N { struct N *next; int v; struct N *prev; };
struct N one = { &one, 5, &one };
struct N ring[3] = { { &ring[1], 1, &ring[2] }, { &ring[2], 2, &ring[0] }, { &ring[0], 3, &ring[1] } };
int self_size[4] = { sizeof(self_size), sizeof self_size[0] };
void *me = &me;
int text_before = 7;
struct T { char *name; int *p; bool on; } table[2] = { { "first", &text_before, 0x100 }, { "second", &table[0].on ? &text_before : 0, 0 } };
bool gflag = 0x4000, gptr = &one, gzero = 0;
bool gbits[5] = { 1, 2, 256, 0, -1 };

bool has(unsigned flags, unsigned bit) { return flags & bit; }
bool nonnull(void *p) { return p; }
int as_int(bool b) { return b + b; }
int sum(struct N *n, int k) { int s = 0; while (k--) { s = s * 10 + n->v; n = n->next; } return s; }

int main(void)
{
    printf("%d %d %d\n", one.next == &one, one.prev->next->v, sum(&one, 3));
    printf("%d %d\n", sum(ring, 7), ring[1].prev == ring);
    printf("%d %d %d\n", self_size[0], self_size[1], me == &me);
    printf("%s %d %d %s %d %d\n", table[0].name, *table[0].p, table[0].on, table[1].name, *table[1].p, table[1].on);
    printf("%d %d %d %d %d %d %d %d\n", gflag, gptr, gzero, gbits[0], gbits[1], gbits[2], gbits[3], gbits[4]);

    struct N l = { &l, 8, &l };
    struct N lr[2] = { { &lr[1], 1, 0 }, { &lr[0], 2, lr } };
    static struct N st = { &st, 9, 0 };
    int *cell[2] = { (int *)&cell[1], 0 };
    int n = sizeof(n), *pn = (int *)&pn;
    printf("%d %d %d %d\n", l.next == &l, sum(&l, 2), sum(lr, 4), lr[1].prev == &lr[0]);
    printf("%d %d %d %d\n", sum(&st, 2), cell[0] == (int *)&cell[1], n, pn == (int *)&pn);

    unsigned flags = 0x800, i;
    bool a = flags & 0x800, b = flags & 0x400, c = (void *)&flags, d = 256, e = !a;
    printf("%d %d %d %d %d %d\n", a, b, c, d, e, (int)sizeof(bool));
    printf("%d %d %d %d\n", has(flags, 0x800), has(flags, 1), nonnull(&one), nonnull(NULL));
    printf("%d %d %d\n", as_int(flags), as_int(0), as_int((int)&flags & ~0xff));
    printf("%d %d\n", (bool)flags, (int)(bool)(flags << 20));

    bool *p = &b;
    *p = 512; printf("%d ", *p);
    *p &= 256; printf("%d ", *p);
    *p |= 0x7f00; printf("%d ", *p);
    *p ^= 1; printf("%d ", *p);
    *p += 255; printf("%d ", *p);
    *p <<= 3; printf("%d\n", *p);
    a++; printf("%d ", a); printf("%d %d ", a--, 1); printf("%d ", a); printf("%d %d ", a--, 1); printf("%d\n", a);
    ++*p; printf("%d ", *p); --*p; printf("%d ", *p); --*p; printf("%d ", *p); (*p)++; (*p)++; printf("%d ", *p); (*p)--; printf("%d ", *p); (*p)--; printf("%d\n", *p);

    struct { int k; bool f; bool g[3]; } s = { 1, 0x100, { 0x200, 0, 3 } };
    printf("%d %d %d %d\n", s.f, s.g[0], s.g[1], s.g[2]);
    s.f = s.k & 2; s.g[1] = &s; s.g[2] = s.f = 0x10000;
    printf("%d %d %d\n", s.f, s.g[1], s.g[2]);
    int count = 0;
    for (i = 0; i < 32; i++) { bool bit = 0x80010101u & 1u << i; if (bit) count++; count += bit * 100; }
    printf("%d %d\n", count, a ? 1 : (bool)0x300);
    unsigned char low = flags; bool from_low = low, from_neg = -256;
    printf("%d %d %d\n", low, from_low, from_neg);
    return as_int(0x100) + (d == 1);
}
