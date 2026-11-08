/* layout.h - from the bytes of one line to rows and columns on screen */
#ifndef DN_LAYOUT_H
#define DN_LAYOUT_H

#include <stddef.h>

typedef struct {
    size_t *row;  /* byte offset where each visual row starts; row[0] = 0 */
    size_t  n, cap;
} wrap_t;

/* One drawing step at s[i]: returns its length in bytes, *cells its width
 * at column col, *printable as for utf8_cluster.  A tab is printable: the
 * renderer draws it as spaces. */
size_t layout_step(const char *s, size_t n, size_t i, int col, int tab, int *cells, int *printable);

/* Word-wrap s[0..n) to width columns.  0, or -1 (out of memory: w holds one
 * row). */
int    layout_wrap(const char *s, size_t n, int width, int tab, wrap_t *w);
void   layout_free(wrap_t *w);

/* the row of w that offset i is on */
size_t layout_row_of(const wrap_t *w, size_t i);
/* column of offset i within row r */
int    layout_col(const char *s, const wrap_t *w, size_t n, size_t r, size_t i, int tab);
/* the cursor offset in row r nearest to column col */
size_t layout_offset(const char *s, const wrap_t *w, size_t n, size_t r, int col, int tab);

#endif
