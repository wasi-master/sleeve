/* QR codes (ISO/IEC 18004), as much as a web address needs: byte mode,
 * versions 1 to 6, error correction M, or L when the text is long. */
#include "qr.h"

#include <stdlib.h>
#include <string.h>

/* blocks, data bytes a block, check bytes a block. All blocks of a version are the same size here. */
typedef struct { int nb, data, ec; } Layout;
static const Layout lay_m[7] = { { 0 }, { 1, 16, 10 }, { 1, 28, 16 }, { 1, 44, 26 }, { 2, 32, 18 }, { 2, 43, 24 }, { 4, 27, 16 } };
static const Layout lay_l[7] = { { 0 }, { 1, 19, 7 }, { 1, 34, 10 }, { 1, 55, 15 }, { 1, 80, 20 }, { 1, 108, 26 }, { 2, 68, 18 } };

static unsigned char gf_mul(unsigned char a, unsigned char b)
{
    unsigned r = 0, x = a;
    for (; b; b >>= 1, x = x << 1 ^ (x & 0x80 ? 0x11d : 0)) if (b & 1) r ^= x;
    return (unsigned char)r;
}

static void check_bytes(const unsigned char *d, int n, int ec, unsigned char *out)
{
    unsigned char g[32] = { 1 }, root = 1;   /* the generator, highest power first, its leading 1 included */
    for (int i = 0; i < ec; i++) {
        for (int k = i + 1; k > 0; k--) g[k] ^= gf_mul(g[k - 1], root);
        root = gf_mul(root, 2);
    }
    memset(out, 0, (size_t)ec);
    for (int i = 0; i < n; i++) {
        unsigned char f = d[i] ^ out[0];
        memmove(out, out + 1, (size_t)ec - 1);
        out[ec - 1] = 0;
        for (int k = 0; k < ec; k++) out[k] ^= gf_mul(g[k + 1], f);
    }
}

typedef struct { int n; unsigned char *m, fixed[QR_MAX * QR_MAX]; } Grid;

static void put(Grid *g, int x, int y, int on)
{
    if (x < 0 || y < 0 || x >= g->n || y >= g->n) return;
    g->m[y * g->n + x] = (unsigned char)(on != 0);
    g->fixed[y * g->n + x] = 1;
}

static void finder(Grid *g, int cx, int cy)
{
    for (int dy = -4; dy <= 4; dy++)
        for (int dx = -4; dx <= 4; dx++) {
            int r = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
            put(g, cx + dx, cy + dy, r != 2 && r != 4);
        }
}

static void format_bits(Grid *g, int low, int mask)
{
    int data = (low ? 1 : 0) << 3 | mask, rem = data;
    for (int i = 0; i < 10; i++) rem = rem << 1 ^ (rem >> 9) * 0x537;
    int b = (data << 10 | (rem & 0x3ff)) ^ 0x5412, n = g->n;
    for (int i = 0; i < 6; i++) put(g, 8, i, b >> i & 1);
    put(g, 8, 7, b >> 6 & 1);
    put(g, 8, 8, b >> 7 & 1);
    put(g, 7, 8, b >> 8 & 1);
    for (int i = 9; i < 15; i++) put(g, 14 - i, 8, b >> i & 1);
    for (int i = 0; i < 8; i++) put(g, n - 1 - i, 8, b >> i & 1);
    for (int i = 8; i < 15; i++) put(g, 8, n - 15 + i, b >> i & 1);
    put(g, 8, n - 8, 1);
}

static int masked(int k, int x, int y)
{
    switch (k) {
    case 0: return (x + y) % 2 == 0;
    case 1: return y % 2 == 0;
    case 2: return x % 3 == 0;
    case 3: return (x + y) % 3 == 0;
    case 4: return (x / 3 + y / 2) % 2 == 0;
    case 5: return x * y % 2 + x * y % 3 == 0;
    case 6: return (x * y % 2 + x * y % 3) % 2 == 0;
    default: return ((x + y) % 2 + x * y % 3) % 2 == 0;
    }
}

/* How hard a grid is to read: long runs, blocks, finder look-alikes, too much of one colour. */
static int penalty(const unsigned char *m, int n)
{
    static const unsigned char like[2][11] = { { 1, 0, 1, 1, 1, 0, 1, 0, 0, 0, 0 }, { 0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 1 } };
    int p = 0, dark = 0;
    for (int turn = 0; turn < 2; turn++)
        for (int a = 0; a < n; a++) {
            int run = 0, last = -1;
            for (int b = 0; b < n; b++) {
                int v = turn ? m[b * n + a] : m[a * n + b];
                run = v == last ? run + 1 : 1;
                last = v;
                if (run == 5) p += 3;
                else if (run > 5) p++;
                for (int k = 0; k < 2 && b + 11 <= n; k++) {
                    int same = 1;
                    for (int i = 0; i < 11 && same; i++) same = (turn ? m[(b + i) * n + a] : m[a * n + b + i]) == like[k][i];
                    if (same) p += 40;
                }
            }
        }
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) {
            int v = m[y * n + x];
            dark += v;
            if (x + 1 < n && y + 1 < n && m[y * n + x + 1] == v && m[(y + 1) * n + x] == v && m[(y + 1) * n + x + 1] == v) p += 3;
        }
    return p + abs(dark * 20 - n * n * 10) / (n * n) * 10;
}

int qr_make(const char *text, unsigned char m[QR_MAX * QR_MAX])
{
    int len = (int)strlen(text), ver = 0, low = 0;
    const Layout *l = NULL;
    for (low = 0; low < 2 && !ver; low++)
        for (int v = 1; v <= 6 && !ver; v++) {
            l = low ? &lay_l[v] : &lay_m[v];
            if (len + 2 <= l->nb * l->data) ver = v;   /* 4 bits of mode, 8 of length, 4 to end */
        }
    low--;
    if (!ver) return 0;

    unsigned char data[140] = { 0 }, all[180];
    int nd = l->nb * l->data, total = l->nb * (l->data + l->ec);
    data[0] = (unsigned char)(0x40 | len >> 4);
    data[1] = (unsigned char)(len << 4);
    for (int i = 0; i < len; i++) {
        unsigned char c = (unsigned char)text[i];
        data[1 + i] |= c >> 4;
        data[2 + i] = (unsigned char)(c << 4);
    }
    for (int i = len + 2, k = 0; i < nd; i++, k++) data[i] = k & 1 ? 0x11 : 0xec;
    for (int b = 0; b < l->nb; b++) {
        unsigned char ec[32];
        check_bytes(data + b * l->data, l->data, l->ec, ec);
        for (int i = 0; i < l->data; i++) all[i * l->nb + b] = data[b * l->data + i];
        for (int i = 0; i < l->ec; i++) all[nd + i * l->nb + b] = ec[i];
    }

    Grid g = { .n = 17 + 4 * ver, .m = m };
    int n = g.n;
    memset(m, 0, QR_MAX * QR_MAX);
    for (int i = 0; i < n; i++) { put(&g, 6, i, i % 2 == 0); put(&g, i, 6, i % 2 == 0); }
    finder(&g, 3, 3);
    finder(&g, n - 4, 3);
    finder(&g, 3, n - 4);
    if (ver > 1)
        for (int dy = -2; dy <= 2; dy++)
            for (int dx = -2; dx <= 2; dx++) put(&g, n - 7 + dx, n - 7 + dy, abs(dx) == 2 || abs(dy) == 2 || (!dx && !dy));
    format_bits(&g, low, 0);   /* keeps its place; the real ones come with the mask */

    int bit = 0;   /* up and down in pairs of columns, right to left, past the timing column */
    for (int right = n - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int v = 0; v < n; v++)
            for (int j = 0; j < 2; j++) {
                int x = right - j, y = ((right + 1) & 2) == 0 ? n - 1 - v : v;
                if (g.fixed[y * n + x]) continue;
                if (bit < total * 8) m[y * n + x] = all[bit >> 3] >> (7 - (bit & 7)) & 1;
                bit++;
            }
    }

    int best = 0, least = 1 << 30;
    for (int pass = 0; pass < 9; pass++) {   /* each mask tried, then the best one put on for good */
        int k = pass < 8 ? pass : best;
        for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) if (!g.fixed[y * n + x] && masked(k, x, y)) m[y * n + x] ^= 1;
        format_bits(&g, low, k);
        if (pass == 8) break;
        int p = penalty(m, n);
        if (p < least) { least = p; best = k; }
        for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) if (!g.fixed[y * n + x] && masked(k, x, y)) m[y * n + x] ^= 1;
    }
    return n;
}
