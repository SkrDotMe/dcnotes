/* layout.c - word wrapping.  Works on one line at a time; nothing here
 * knows about the rest of the document. */
#include "layout.h"

#include <stdlib.h>

#include "utf8.h"

size_t layout_step(const char *s, size_t n, size_t i, int col, int tab, int *cells, int *printable)
{
    unsigned char c = (unsigned char)s[i];
    if (c == '\t') {
        *cells = tab - col % tab;
        *printable = 1;
        return 1;
    }
    if (c >= 0x20 && c < 0x7f && (i + 1 >= n || (unsigned char)s[i + 1] < 0x80)) {
        *cells = 1;
        *printable = 1;
        return 1;
    }
    return utf8_cluster((const unsigned char *)s + i, n - i, cells, printable);
}

static int push(wrap_t *w, size_t off)
{
    if (w->n == w->cap) {
        size_t nc = w->cap ? w->cap * 2 : 16;
        size_t *r = realloc(w->row, nc * sizeof *r);
        if (!r)
            return -1;
        w->row = r;
        w->cap = nc;
    }
    w->row[w->n++] = off;
    return 0;
}

int layout_wrap(const char *s, size_t n, int width, int tab, wrap_t *w)
{
    w->n = 0;
    if (width < 1)
        width = 1;
    if (push(w, 0) != 0)
        return -1;
    size_t i = 0, start = 0, brk = 0; /* brk: wrap point after the last blank */
    int col = 0;
    while (i < n) {
        int cells, pr;
        size_t l = layout_step(s, n, i, col, tab, &cells, &pr);
        if (col + cells > width && i > start) {
            if (s[i] == ' ' || s[i] == '\t') { /* blanks hang past the edge */
                i += l;
                brk = i;
                col = width; /* nothing more fits on this row */
                continue;
            }
            size_t at = brk > start ? brk : i;
            if (push(w, at) != 0)
                return -1;
            start = brk = i = at;
            col = 0;
            continue;
        }
        col += cells;
        i += l;
        if (s[i - l] == ' ' || s[i - l] == '\t')
            brk = i;
    }
    return 0;
}

void layout_free(wrap_t *w)
{
    free(w->row);
    w->row = NULL;
    w->n = w->cap = 0;
}

size_t layout_row_of(const wrap_t *w, size_t i)
{
    size_t lo = 0, hi = w->n;
    while (hi - lo > 1) {
        size_t m = lo + (hi - lo) / 2;
        if (w->row[m] <= i)
            lo = m;
        else
            hi = m;
    }
    return lo;
}

int layout_col(const char *s, const wrap_t *w, size_t n, size_t r, size_t i, int tab)
{
    int col = 0;
    size_t p = w->row[r];
    while (p < i && p < n) {
        int cells, pr;
        p += layout_step(s, n, p, col, tab, &cells, &pr);
        col += cells;
    }
    return col;
}

size_t layout_offset(const char *s, const wrap_t *w, size_t n, size_t r, int col, int tab)
{
    size_t end = r + 1 < w->n ? w->row[r + 1] : n;
    size_t p = w->row[r], prev = p;
    int c = 0;
    while (p < end) {
        int cells, pr;
        size_t l = layout_step(s, n, p, c, tab, &cells, &pr);
        if (c + cells > col)
            return p;
        c += cells;
        prev = p;
        p += l;
    }
    /* the end of a wrapped row belongs to the next row */
    return r + 1 < w->n ? prev : p;
}
