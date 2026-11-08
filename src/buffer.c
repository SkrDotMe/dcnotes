/* buffer.c - gap buffer, line table and undo log.
 *
 * Every allocation an edit needs is made before the text changes, so an
 * edit either happens completely or leaves the buffer as it was.  Each
 * state of the text has a revision number: "is this what is on disk" is a
 * comparison of two numbers, and undoing back to the saved text makes the
 * note clean again. */
#include "buffer.h"

#include <stdlib.h>
#include <string.h>

#include "util.h"

#define MIN_GAP   4096u
#define UNDO_MAX  (64u << 20)
#define MERGE_NS  NS_PER_SEC
#define MERGE_MAX 256u

/* first index whose line start is greater than off */
static size_t line_after(const buf_t *b, size_t off)
{
    size_t lo = 0, hi = b->nl;
    while (lo < hi) {
        size_t m = lo + (hi - lo) / 2;
        if (b->ls[m] > off)
            hi = m;
        else
            lo = m + 1;
    }
    return lo;
}

size_t buf_line_of(const buf_t *b, size_t off) { return line_after(b, off) - 1; }

size_t buf_line_start(const buf_t *b, size_t line) { return b->ls[line]; }

size_t buf_line_end(const buf_t *b, size_t line)
{
    if (line + 1 >= b->nl)
        return buf_len(b);
    size_t e = b->ls[line + 1] - 1;
    if (e > b->ls[line] && buf_at(b, e - 1) == '\r')
        e--;
    return e;
}

void buf_copy(const buf_t *b, size_t off, size_t n, char *out)
{
    if (off < b->gs) {
        size_t k = b->gs - off < n ? b->gs - off : n;
        memcpy(out, b->p + off, k);
        out += k;
        off += k;
        n -= k;
    }
    if (n)
        memcpy(out, b->p + off + (b->ge - b->gs), n);
}

void buf_segments(const buf_t *b, const char **a, size_t *na, const char **c, size_t *nc)
{
    *a = b->p;
    *na = b->gs;
    *c = b->p + b->ge;
    *nc = b->cap - b->ge;
}

static int reserve_gap(buf_t *b, size_t need)
{
    size_t gap = b->ge - b->gs;
    if (gap >= need)
        return 0;
    size_t len = b->cap - gap, nc = b->cap ? b->cap : MIN_GAP;
    while (nc - len < need + MIN_GAP)
        nc *= 2;
    char *p = realloc(b->p, nc);
    if (!p)
        return -1;
    size_t tail = b->cap - b->ge;
    if (tail)
        memmove(p + nc - tail, p + b->ge, tail);
    b->p = p;
    b->ge = nc - tail;
    b->cap = nc;
    return 0;
}

static void move_gap(buf_t *b, size_t off)
{
    if (off < b->gs) {
        size_t n = b->gs - off;
        memmove(b->p + b->ge - n, b->p + off, n);
        b->gs -= n;
        b->ge -= n;
    } else if (off > b->gs) {
        size_t n = off - b->gs;
        memmove(b->p + b->gs, b->p + b->ge, n);
        b->gs += n;
        b->ge += n;
    }
}

const char *buf_linear(buf_t *b)
{
    move_gap(b, buf_len(b));
    return b->p;
}

static int reserve_lines(buf_t *b, size_t need)
{
    if (need <= b->lcap)
        return 0;
    size_t nc = b->lcap ? b->lcap : 64;
    while (nc < need)
        nc *= 2;
    size_t *l = realloc(b->ls, nc * sizeof *l);
    if (!l)
        return -1;
    b->ls = l;
    uint8_t *bs = realloc(b->bs, nc);
    if (!bs)
        return -1;
    b->bs = bs;
    b->lcap = nc;
    return 0;
}

static size_t count_nl(const char *p, size_t n)
{
    size_t k = 0;
    const char *e = p + n;
    while (p < e && (p = memchr(p, '\n', (size_t)(e - p)))) {
        k++;
        p++;
    }
    return k;
}

/* the one place that changes the text */
static int apply(buf_t *b, size_t off, size_t ndel, const char *ins, size_t nins)
{
    size_t nnew = count_nl(ins, nins);
    if (reserve_gap(b, nins) != 0 || reserve_lines(b, b->nl + nnew) != 0)
        return -1;
    size_t i0 = line_after(b, off), i1 = line_after(b, off + ndel);
    memmove(b->ls + i0 + nnew, b->ls + i1, (b->nl - i1) * sizeof *b->ls);
    memmove(b->bs + i0 + nnew, b->bs + i1, b->nl - i1);
    if (nnew)
        memset(b->bs + i0, 0xff, nnew);

    /* Line i0 - 1 changed, so the states of the lines after it are stale
     * through the last line this edit touched.  An earlier stale range
     * moves with the lines. */
    size_t lo = i0 - 1, hi = i0 + nnew;
    if (b->bs_dirty) {
        size_t oh = b->bs_hi >= i1 ? b->bs_hi + nnew - (i1 - i0) : b->bs_hi;
        if (b->bs_lo < lo)
            lo = b->bs_lo;
        if (oh > hi)
            hi = oh;
    }
    b->bs_lo = lo;
    b->bs_hi = hi;
    b->bs_dirty = 1;

    b->nl = b->nl - (i1 - i0) + nnew;
    for (size_t k = i0 + nnew; k < b->nl; k++)
        b->ls[k] = b->ls[k] - ndel + nins;
    size_t w = i0;
    for (size_t i = 0; i < nins; i++)
        if (ins[i] == '\n')
            b->ls[w++] = off + i + 1;
    move_gap(b, off);
    b->ge += ndel;
    if (nins)
        memcpy(b->p + b->gs, ins, nins);
    b->gs += nins;
    return 0;
}

static void op_free(buf_t *b, uop_t *o)
{
    b->ubytes -= o->ndel + o->nins;
    free(o->del);
    free(o->ins);
}

static void drop_redo(buf_t *b)
{
    while (b->nu > b->upos)
        op_free(b, &b->u[--b->nu]);
}

static void trim_undo(buf_t *b)
{
    size_t drop = 0;
    while (b->ubytes > UNDO_MAX && b->upos - drop > 1) {
        uint32_t g = b->u[drop].group;
        while (drop < b->upos - 1 && b->u[drop].group == g)
            op_free(b, &b->u[drop++]);
        if (drop >= b->upos - 1)
            break;
    }
    if (drop) {
        memmove(b->u, b->u + drop, (b->nu - drop) * sizeof *b->u);
        b->nu -= drop;
        b->upos -= drop;
    }
}

static char *dup_bytes(const char *p, size_t n)
{
    char *q = malloc(n ? n : 1);
    if (q && n)
        memcpy(q, p, n);
    return q;
}

/* Join this edit to the previous op if it continues it.  1 = joined,
 * 0 = make a new op, -1 = out of memory. */
static int try_merge(buf_t *b, size_t off, size_t ndel, const char *ins, size_t nins, size_t cur_after)
{
    if (!b->upos || b->upos != b->nu || b->group_depth)
        return 0;
    uop_t *o = &b->u[b->upos - 1];
    uint64_t now = mono_ns();
    if (!o->merge || now - o->t_ns >= MERGE_NS)
        return 0;
    if (nins && !ndel && !o->ndel && o->off + o->nins == off && o->nins < MERGE_MAX) {
        char *q = realloc(o->ins, o->nins + nins);
        if (!q)
            return -1;
        o->ins = q;
        if (apply(b, off, 0, ins, nins) != 0)
            return -1;
        memcpy(o->ins + o->nins, ins, nins);
        o->nins += nins;
        b->ubytes += nins;
    } else if (ndel && !nins && !o->nins && off + ndel == o->off && o->ndel < MERGE_MAX) {
        char *q = realloc(o->del, o->ndel + ndel);
        if (!q)
            return -1;
        o->del = q;
        memmove(o->del + ndel, o->del, o->ndel);
        buf_copy(b, off, ndel, o->del);
        if (apply(b, off, ndel, "", 0) != 0) {
            memmove(o->del, o->del + ndel, o->ndel);
            return -1;
        }
        o->ndel += ndel;
        o->off = off;
        b->ubytes += ndel;
    } else {
        return 0;
    }
    o->cur_after = cur_after;
    o->t_ns = now;
    b->rev = ++b->next_rev;
    o->rev_after = b->rev;
    return 1;
}

int buf_edit(buf_t *b, size_t off, size_t ndel, const char *ins, size_t nins, size_t cur_before,
             size_t cur_after, int merge)
{
    size_t len = buf_len(b);
    if (off > len || ndel > len - off)
        return -1;
    if (!ndel && !nins)
        return 0;
    if (merge) {
        int r = try_merge(b, off, ndel, ins, nins, cur_after);
        if (r)
            return r > 0 ? 0 : -1;
    }
    if (b->upos + 1 > b->ucap) {
        size_t nc = b->ucap ? b->ucap * 2 : 64;
        uop_t *u = realloc(b->u, nc * sizeof *u);
        if (!u)
            return -1;
        b->u = u;
        b->ucap = nc;
    }
    char *del = malloc(ndel ? ndel : 1), *cp = dup_bytes(ins, nins);
    if (!del || !cp) {
        free(del);
        free(cp);
        return -1;
    }
    if (ndel)
        buf_copy(b, off, ndel, del);
    if (apply(b, off, ndel, ins, nins) != 0) {
        free(del);
        free(cp);
        return -1;
    }
    drop_redo(b);
    uop_t *o = &b->u[b->nu++];
    b->upos = b->nu;
    o->off = off;
    o->del = del;
    o->ins = cp;
    o->ndel = ndel;
    o->nins = nins;
    o->cur_before = cur_before;
    o->cur_after = cur_after;
    o->rev_before = b->rev;
    b->rev = ++b->next_rev;
    o->rev_after = b->rev;
    o->t_ns = mono_ns();
    o->group = b->group_depth ? b->group_cur : ++b->group_next;
    o->merge = merge && !b->group_depth;
    b->ubytes += ndel + nins;
    trim_undo(b);
    return 0;
}

void buf_group_begin(buf_t *b)
{
    if (b->group_depth++ == 0)
        b->group_cur = ++b->group_next;
}

void buf_group_end(buf_t *b)
{
    if (b->group_depth > 0)
        b->group_depth--;
}

int buf_undo(buf_t *b, size_t *cur)
{
    if (!b->upos)
        return 0;
    uint32_t g = b->u[b->upos - 1].group;
    while (b->upos && b->u[b->upos - 1].group == g) {
        const uop_t *o = &b->u[b->upos - 1];
        if (apply(b, o->off, o->nins, o->del, o->ndel) != 0)
            return -1;
        b->rev = o->rev_before;
        *cur = o->cur_before;
        b->upos--;
    }
    return 1;
}

int buf_redo(buf_t *b, size_t *cur)
{
    if (b->upos >= b->nu)
        return 0;
    uint32_t g = b->u[b->upos].group;
    while (b->upos < b->nu && b->u[b->upos].group == g) {
        const uop_t *o = &b->u[b->upos];
        if (apply(b, o->off, o->ndel, o->ins, o->nins) != 0)
            return -1;
        b->rev = o->rev_after;
        *cur = o->cur_after;
        b->upos++;
    }
    return 1;
}

int buf_load(buf_t *b, const char *p, size_t n)
{
    size_t cap = n + MIN_GAP;
    char *q = malloc(cap);
    if (!q)
        return -1;
    size_t nl = 1 + count_nl(p, n);
    size_t lcap = nl < 64 ? 64 : nl;
    size_t *ls = malloc(lcap * sizeof *ls);
    uint8_t *bs = calloc(lcap, 1);
    if (!ls || !bs) {
        free(q);
        free(ls);
        free(bs);
        return -1;
    }
    if (n)
        memcpy(q, p, n);
    size_t w = 0;
    ls[w++] = 0;
    for (size_t i = 0; i < n; i++)
        if (p[i] == '\n')
            ls[w++] = i + 1;

    uint64_t next = b->next_rev;
    uint32_t g = b->group_next;
    buf_free(b);
    b->p = q;
    b->cap = cap;
    b->gs = n;
    b->ge = cap;
    b->ls = ls;
    b->bs = bs;
    b->nl = nl;
    b->lcap = lcap;
    b->bs_dirty = 1;
    b->bs_lo = 0;
    b->bs_hi = nl - 1;
    b->next_rev = next;
    b->group_next = g;
    b->rev = ++b->next_rev;
    return 0;
}

void buf_free(buf_t *b)
{
    drop_redo(b);
    b->upos = 0;
    while (b->nu)
        op_free(b, &b->u[--b->nu]);
    free(b->u);
    free(b->ls);
    free(b->bs);
    free(b->p);
    memset(b, 0, sizeof *b);
}
