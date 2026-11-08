/* view.h - the text of one line as it is drawn in live preview */
#ifndef DN_VIEW_H
#define DN_VIEW_H

#include <stddef.h>
#include <stdint.h>

#include "md.h"

typedef struct {
    char     *t;     /* display text                                */
    uint16_t *a;     /* attribute of each display byte              */
    uint32_t *map;   /* source offset of each display byte          */
    size_t    n, cap, src_n;
} view_t;

/* Build the display text of s[0..n).  conceal = hide markup and draw glyphs;
 * width is the length of a horizontal rule.  0, or -1 (out of memory: v
 * holds no text). */
int    view_build(const char *s, size_t n, const md_line_t *m, int conceal, int width, int ascii, view_t *v);
void   view_free(view_t *v);

/* the source offset of display offset i (i may be v->n) */
size_t view_source(const view_t *v, size_t i);

#endif
