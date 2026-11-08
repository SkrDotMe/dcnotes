/* utf8.c - UTF-8 decoding and an approximate wcwidth().
 *
 * The width tables cover the common zero-width (combining) ranges and the
 * East Asian Wide / Fullwidth and emoji presentation ranges.  They are not
 * the full Unicode tables, but they keep columns aligned for CJK text and
 * emoji without depending on the locale of the remote machine. */
#include "utf8.h"

int utf8_decode(const unsigned char *s, size_t n, uint32_t *cp)
{
    unsigned c = s[0];
    if (c < 0x80) {
        *cp = c;
        return 1;
    }
    int len;
    uint32_t v, min;
    if (c >= 0xc2 && c <= 0xdf) {
        len = 2;
        v = c & 0x1f;
        min = 0x80;
    } else if (c >= 0xe0 && c <= 0xef) {
        len = 3;
        v = c & 0x0f;
        min = 0x800;
    } else if (c >= 0xf0 && c <= 0xf4) {
        len = 4;
        v = c & 0x07;
        min = 0x10000;
    } else {
        return 0;
    }
    if ((size_t)len > n)
        return 0;
    for (int i = 1; i < len; i++) {
        if ((s[i] & 0xc0) != 0x80)
            return 0;
        v = v << 6 | (s[i] & 0x3f);
    }
    if (v < min || v > 0x10ffff || (v >= 0xd800 && v <= 0xdfff))
        return 0;
    *cp = v;
    return len;
}

size_t utf8_encode(uint32_t cp, char *o)
{
    if (cp < 0x80) {
        o[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        o[0] = (char)(0xc0 | cp >> 6);
        o[1] = (char)(0x80 | (cp & 0x3f));
        return 2;
    }
    if (cp < 0x10000) {
        o[0] = (char)(0xe0 | cp >> 12);
        o[1] = (char)(0x80 | (cp >> 6 & 0x3f));
        o[2] = (char)(0x80 | (cp & 0x3f));
        return 3;
    }
    o[0] = (char)(0xf0 | cp >> 18);
    o[1] = (char)(0x80 | (cp >> 12 & 0x3f));
    o[2] = (char)(0x80 | (cp >> 6 & 0x3f));
    o[3] = (char)(0x80 | (cp & 0x3f));
    return 4;
}

typedef struct {
    uint32_t lo, hi;
} range_t;

static const range_t ZERO[] = {
    {0x0300, 0x036f}, {0x0483, 0x0489}, {0x0591, 0x05bd}, {0x05bf, 0x05bf}, {0x05c1, 0x05c2},
    {0x05c4, 0x05c5}, {0x05c7, 0x05c7}, {0x0610, 0x061a}, {0x064b, 0x065f}, {0x0670, 0x0670},
    {0x06d6, 0x06dc}, {0x06df, 0x06e4}, {0x06e7, 0x06e8}, {0x06ea, 0x06ed}, {0x0711, 0x0711},
    {0x0730, 0x074a}, {0x07a6, 0x07b0}, {0x07eb, 0x07f3}, {0x0816, 0x082d}, {0x0859, 0x085b},
    {0x08d3, 0x0902}, {0x093a, 0x093a}, {0x093c, 0x093c}, {0x0941, 0x0948}, {0x094d, 0x094d},
    {0x0951, 0x0957}, {0x0962, 0x0963}, {0x0981, 0x0981}, {0x09bc, 0x09bc}, {0x09c1, 0x09c4},
    {0x09cd, 0x09cd}, {0x0a01, 0x0a02}, {0x0a3c, 0x0a3c}, {0x0a41, 0x0a51}, {0x0abc, 0x0abc},
    {0x0ac1, 0x0ac8}, {0x0acd, 0x0acd}, {0x0b3c, 0x0b3c}, {0x0bcd, 0x0bcd}, {0x0c3e, 0x0c40},
    {0x0c46, 0x0c56}, {0x0cbc, 0x0cbc}, {0x0d41, 0x0d44}, {0x0d4d, 0x0d4d}, {0x0e31, 0x0e31},
    {0x0e34, 0x0e3a}, {0x0e47, 0x0e4e}, {0x0eb1, 0x0eb1}, {0x0eb4, 0x0ebc}, {0x0ec8, 0x0ecd},
    {0x0f18, 0x0f19}, {0x0f35, 0x0f35}, {0x0f37, 0x0f37}, {0x0f39, 0x0f39}, {0x0f71, 0x0f7e},
    {0x0f80, 0x0f84}, {0x102d, 0x1030}, {0x1032, 0x1037}, {0x1039, 0x103a}, {0x1160, 0x11ff},
    {0x135d, 0x135f}, {0x1712, 0x1714}, {0x17b4, 0x17b5}, {0x17b7, 0x17bd}, {0x17c6, 0x17c6},
    {0x17c9, 0x17d3}, {0x180b, 0x180d}, {0x1ab0, 0x1aff}, {0x1dc0, 0x1dff}, {0x200b, 0x200d},
    {0x2060, 0x2064}, {0x20d0, 0x20ff}, {0x2cef, 0x2cf1}, {0x2de0, 0x2dff}, {0x302a, 0x302d},
    {0x3099, 0x309a}, {0xa66f, 0xa672}, {0xa674, 0xa67d}, {0xa69e, 0xa69f}, {0xa6f0, 0xa6f1},
    {0xfe00, 0xfe0f}, {0xfe20, 0xfe2f}, {0xfeff, 0xfeff}, {0x1d167, 0x1d169}, {0x1d17b, 0x1d182},
    {0x1f3fb, 0x1f3ff}, {0xe0001, 0xe0001}, {0xe0020, 0xe007f}, {0xe0100, 0xe01ef},
};

static const range_t WIDE[] = {
    {0x1100, 0x115f},   {0x231a, 0x231b},   {0x2329, 0x232a},   {0x23e9, 0x23ec},
    {0x23f0, 0x23f0},   {0x23f3, 0x23f3},   {0x25fd, 0x25fe},   {0x2614, 0x2615},
    {0x2648, 0x2653},   {0x267f, 0x267f},   {0x2693, 0x2693},   {0x26a1, 0x26a1},
    {0x26aa, 0x26ab},   {0x26bd, 0x26be},   {0x26c4, 0x26c5},   {0x26ce, 0x26ce},
    {0x26d4, 0x26d4},   {0x26ea, 0x26ea},   {0x26f2, 0x26f3},   {0x26f5, 0x26f5},
    {0x26fa, 0x26fa},   {0x26fd, 0x26fd},   {0x2705, 0x2705},   {0x270a, 0x270b},
    {0x2728, 0x2728},   {0x274c, 0x274c},   {0x274e, 0x274e},   {0x2753, 0x2755},
    {0x2757, 0x2757},   {0x2795, 0x2797},   {0x27b0, 0x27b0},   {0x27bf, 0x27bf},
    {0x2b1b, 0x2b1c},   {0x2b50, 0x2b50},   {0x2b55, 0x2b55},   {0x2e80, 0x303e},
    {0x3041, 0x33ff},   {0x3400, 0x4dbf},   {0x4e00, 0x9fff},   {0xa000, 0xa4cf},
    {0xa960, 0xa97f},   {0xac00, 0xd7a3},   {0xf900, 0xfaff},   {0xfe10, 0xfe19},
    {0xfe30, 0xfe6f},   {0xff00, 0xff60},   {0xffe0, 0xffe6},   {0x16fe0, 0x16fe4},
    {0x17000, 0x18aff}, {0x1b000, 0x1b2ff}, {0x1f004, 0x1f004}, {0x1f0cf, 0x1f0cf},
    {0x1f18e, 0x1f18e}, {0x1f191, 0x1f19a}, {0x1f200, 0x1f251}, {0x1f300, 0x1f320},
    {0x1f32d, 0x1f335}, {0x1f337, 0x1f37c}, {0x1f37e, 0x1f393}, {0x1f3a0, 0x1f3ca},
    {0x1f3cf, 0x1f3d3}, {0x1f3e0, 0x1f3f0}, {0x1f3f4, 0x1f3f4}, {0x1f3f8, 0x1f43e},
    {0x1f440, 0x1f440}, {0x1f442, 0x1f4fc}, {0x1f4ff, 0x1f53d}, {0x1f54b, 0x1f54e},
    {0x1f550, 0x1f567}, {0x1f57a, 0x1f57a}, {0x1f595, 0x1f596}, {0x1f5a4, 0x1f5a4},
    {0x1f5fb, 0x1f64f}, {0x1f680, 0x1f6c5}, {0x1f6cc, 0x1f6cc}, {0x1f6d0, 0x1f6d2},
    {0x1f6d5, 0x1f6d7}, {0x1f6eb, 0x1f6ec}, {0x1f6f4, 0x1f6fc}, {0x1f7e0, 0x1f7eb},
    {0x1f90c, 0x1f93a}, {0x1f93c, 0x1f945}, {0x1f947, 0x1f9ff}, {0x1fa70, 0x1faff},
    {0x20000, 0x2fffd}, {0x30000, 0x3fffd},
};

static int in(const range_t *r, int n, uint32_t c)
{
    if (c < r[0].lo || c > r[n - 1].hi)
        return 0;
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (c < r[m].lo)
            hi = m - 1;
        else if (c > r[m].hi)
            lo = m + 1;
        else
            return 1;
    }
    return 0;
}

int utf8_width(uint32_t c)
{
    if (c >= 0x20 && c < 0x7f)
        return 1;
    if (c < 0x20 || (c >= 0x7f && c < 0xa0))
        return -1;
    /* bidirectional embeddings, overrides and isolates reorder the
     * terminal line; line / paragraph separators move the cursor */
    if ((c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069) || c == 0x2028 || c == 0x2029 ||
        c == 0x200e || c == 0x200f || c == 0x061c)
        return -1;
    if (c == 0x00ad)
        return 1;
    if (in(ZERO, (int)(sizeof ZERO / sizeof ZERO[0]), c))
        return 0;
    if (in(WIDE, (int)(sizeof WIDE / sizeof WIDE[0]), c))
        return 2;
    return 1;
}

#define CLUSTER_MAX 64 /* a longer run of marks is split: no zalgo bombs */

static int is_regional(uint32_t c) { return c >= 0x1f1e6 && c <= 0x1f1ff; }

size_t utf8_cluster(const unsigned char *s, size_t n, int *cells, int *printable)
{
    uint32_t cp;
    int l = utf8_decode(s, n, &cp);
    *cells = 1;
    *printable = 0;
    if (l <= 0)
        return 1;
    int w = utf8_width(cp);
    if (w <= 0)
        return (size_t)l;
    *cells = w;
    *printable = 1;
    size_t i = (size_t)l;
    uint32_t prev = cp;
    int ri = is_regional(cp);
    while (i < n) {
        uint32_t c;
        int k = utf8_decode(s + i, n - i, &c);
        if (k <= 0 || i + (size_t)k > CLUSTER_MAX)
            break;
        int cw = utf8_width(c);
        if (cw == 0 || (prev == 0x200d && cw > 0)) {
            /* marks and ZWJ joins never change the width of the first */
        } else if (ri == 1 && is_regional(c)) {
            ri = 2;
            *cells = 2;
        } else {
            break;
        }
        i += (size_t)k;
        prev = c;
    }
    return i;
}

/* ---- normalisation for comparing names -------------------------------- */

static uint32_t fold_cp(uint32_t c)
{
    if (c < 0x80)
        return c >= 'A' && c <= 'Z' ? c + 32 : c;
    if (c >= 0xc0 && c <= 0xde && c != 0xd7)
        return c + 32;
    if (c < 0x100)
        return c;
    if (c == 0x130)
        return 'i';
    if (c == 0x178)
        return 0xff;
    if ((c >= 0x100 && c <= 0x137) || (c >= 0x14a && c <= 0x177))
        return c & 1 ? c : c + 1;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17e))
        return c & 1 ? c + 1 : c;
    if (c == 0x386)
        return 0x3ac;
    if (c >= 0x388 && c <= 0x38a)
        return c + 37;
    if (c == 0x38c)
        return 0x3cc;
    if (c == 0x38e || c == 0x38f)
        return c + 63;
    if (c >= 0x391 && c <= 0x3a9 && c != 0x3a2)
        return c + 32;
    if (c == 0x3c2)
        return 0x3c3;
    if (c >= 0x400 && c <= 0x40f)
        return c + 80;
    if (c >= 0x410 && c <= 0x42f)
        return c + 32;
    if ((c >= 0x460 && c <= 0x481) || (c >= 0x48a && c <= 0x4bf) || (c >= 0x4d0 && c <= 0x52f))
        return c & 1 ? c : c + 1;
    if (c >= 0x4c1 && c <= 0x4ce)
        return c & 1 ? c + 1 : c;
    return c;
}

/* base letter + combining mark -> composed letter (lower case only: the
 * text is folded first) */
static const struct {
    uint16_t    mark;
    const char *base;
    uint16_t    out[14];
} COMPOSE[] = {
    {0x300, "aeiou", {0xe0, 0xe8, 0xec, 0xf2, 0xf9}},
    {0x301, "aeiouyclnrsz", {0xe1, 0xe9, 0xed, 0xf3, 0xfa, 0xfd, 0x107, 0x13a, 0x144, 0x155, 0x15b, 0x17a}},
    {0x302, "aeioucghjswy", {0xe2, 0xea, 0xee, 0xf4, 0xfb, 0x109, 0x11d, 0x125, 0x135, 0x15d, 0x175, 0x177}},
    {0x303, "anoiu", {0xe3, 0xf1, 0xf5, 0x129, 0x169}},
    {0x304, "aeiou", {0x101, 0x113, 0x12b, 0x14d, 0x16b}},
    {0x306, "aegiou", {0x103, 0x115, 0x11f, 0x12d, 0x14f, 0x16d}},
    {0x307, "cegz", {0x10b, 0x117, 0x121, 0x17c}},
    {0x308, "aeiouy", {0xe4, 0xeb, 0xef, 0xf6, 0xfc, 0xff}},
    {0x30a, "au", {0xe5, 0x16f}},
    {0x30b, "ou", {0x151, 0x171}},
    {0x30c, "cdenrstz", {0x10d, 0x10f, 0x11b, 0x148, 0x159, 0x161, 0x165, 0x17e}},
    {0x327, "csgklnrt", {0xe7, 0x15f, 0x123, 0x137, 0x13c, 0x146, 0x157, 0x163}},
    {0x328, "aeiu", {0x105, 0x119, 0x12f, 0x173}},
};

static uint32_t compose(uint32_t base, uint32_t mark)
{
    if (base >= 0x80 || mark < 0x300 || mark > 0x328)
        return 0;
    for (size_t i = 0; i < sizeof COMPOSE / sizeof COMPOSE[0]; i++) {
        if (COMPOSE[i].mark != mark)
            continue;
        for (int k = 0; COMPOSE[i].base[k]; k++)
            if ((uint32_t)(unsigned char)COMPOSE[i].base[k] == base)
                return COMPOSE[i].out[k];
    }
    return 0;
}

size_t utf8_norm(const char *s, size_t n, char *out)
{
    size_t i = 0, o = 0, prev_at = 0;
    uint32_t prev = 0;
    while (i < n) {
        uint32_t c;
        int l = utf8_decode((const unsigned char *)s + i, n - i, &c);
        if (l <= 0) { /* invalid bytes compare as they are */
            out[o++] = s[i++];
            prev = 0;
            continue;
        }
        i += (size_t)l;
        if (prev) {
            uint32_t m = compose(prev, c);
            if (m) {
                o = prev_at + utf8_encode(m, out + prev_at);
                prev = 0;
                continue;
            }
        }
        c = fold_cp(c);
        prev_at = o;
        prev = c;
        o += utf8_encode(c, out + o);
    }
    return o;
}

/* ---- case-insensitive search ------------------------------------------ */

/* one folded (and composed) character at s[i]; returns the bytes it took */
static size_t norm_next(const unsigned char *s, size_t n, size_t i, uint32_t *out)
{
    uint32_t c;
    int l = utf8_decode(s + i, n - i, &c);
    if (l <= 0) {
        *out = 0x110000u + s[i]; /* an invalid byte only equals itself */
        return 1;
    }
    c = fold_cp(c);
    if ((size_t)l < n - i) {
        uint32_t m;
        int k = utf8_decode(s + i + (size_t)l, n - i - (size_t)l, &m);
        uint32_t comp = k > 0 ? compose(c, m) : 0;
        if (comp) {
            *out = comp;
            return (size_t)l + (size_t)k;
        }
    }
    *out = c;
    return (size_t)l;
}

int utf8_find(const char *hay, size_t n, size_t from, const char *q, size_t qn, size_t *a, size_t *b)
{
    const unsigned char *s = (const unsigned char *)hay, *uq = (const unsigned char *)q;
    uint32_t qc[256];
    size_t nq = 0;
    for (size_t i = 0; i < qn && nq < 256;) {
        i += norm_next(uq, qn, i, &qc[nq]);
        nq++;
    }
    if (!nq)
        return 0;
    /* An ASCII first letter can only start at itself, in either case
     * (U+0130 folds to 'i', so 'i' takes the slow path). */
    int quick = qc[0] < 0x80 && qc[0] != 'i';
    unsigned char lo = (unsigned char)qc[0];
    unsigned char up = lo >= 'a' && lo <= 'z' ? (unsigned char)(lo - 32) : lo;
    for (size_t i = from; i < n; i++) {
        if (quick ? (s[i] != lo && s[i] != up) : (s[i] & 0xc0) == 0x80)
            continue;
        size_t j = i, k = 0;
        for (; k < nq && j < n; k++) {
            uint32_t c;
            j += norm_next(s, n, j, &c);
            if (c != qc[k])
                break;
        }
        if (k == nq) {
            *a = i;
            *b = j;
            return 1;
        }
    }
    return 0;
}
