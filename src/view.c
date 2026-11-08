/* view.c - from source bytes and attributes to display text.
 *
 * Everything after this point (wrapping, drawing) works on the display text
 * and knows nothing about hidden markup.  map[] leads back to the source. */
#include "view.h"

#include <stdlib.h>
#include <string.h>

static const char *const GLYPH[][2] = {
    [GL_BULLET] = {"\xe2\x80\xa2", "*"},          /* • */
    [GL_TODO] = {"\xe2\x98\x90", "[ ]"},          /* ☐ */
    [GL_CHECKED] = {"\xe2\x98\x91", "[x]"},       /* ☑ */
    [GL_QUOTE] = {"\xe2\x94\x82 ", "| "},         /* │ */
    [GL_RULE] = {"\xe2\x94\x80", "-"},            /* ─ */
    [GL_EMBED] = {"\xe2\x96\xb8", ">"},           /* ▸ */
};

static int reserve(view_t *v, size_t need)
{
    if (need <= v->cap)
        return 0;
    size_t nc = v->cap ? v->cap : 256;
    while (nc < need)
        nc *= 2;
    char *t = realloc(v->t, nc);
    if (t)
        v->t = t;
    uint16_t *a = realloc(v->a, nc * sizeof *a);
    if (a)
        v->a = a;
    uint32_t *map = realloc(v->map, nc * sizeof *map);
    if (map)
        v->map = map;
    if (!t || !a || !map)
        return -1;
    v->cap = nc;
    return 0;
}

static void put_glyph(view_t *v, const char *g, size_t len, uint32_t src)
{
    memcpy(v->t + v->n, g, len);
    for (size_t i = 0; i < len; i++) {
        v->a[v->n + i] = MD_MARK | MD_GLYPH;
        v->map[v->n + i] = src;
    }
    v->n += len;
}

int view_build(const char *s, size_t n, const md_line_t *m, int conceal, int width, int ascii, view_t *v)
{
    int attrs = !m->oom && m->n == n;
    int hide = conceal && attrs;
    size_t need = n + 1;
    v->n = 0;
    v->src_n = n;
    if (hide) { /* the rule takes the width; the others are short */
        size_t w = width > 0 ? (size_t)width : 1;
        need += (size_t)m->ng * 4;
        for (int k = 0; k < m->ng; k++)
            if (m->g[k].id == GL_RULE)
                need += w * 3;
    }
    if (reserve(v, need) != 0)
        return -1;
    if (!hide) {
        if (n)
            memcpy(v->t, s, n);
        for (size_t i = 0; i < n; i++) {
            v->a[i] = attrs ? m->a[i] : 0;
            v->map[i] = (uint32_t)i;
        }
        v->n = n;
        return 0;
    }
    int g = 0;
    for (size_t i = 0; i < n; i++) {
        while (g < m->ng && m->g[g].off < i)
            g++; /* a glyph on a byte that was not reached is dropped */
        if (g < m->ng && m->g[g].off == i) {
            const char *gl = GLYPH[m->g[g].id][ascii ? 1 : 0];
            size_t gn = strlen(gl);
            if (m->g[g].id == GL_RULE) {
                for (int k = 0; k < width; k++)
                    put_glyph(v, gl, gn, (uint32_t)i);
            } else {
                put_glyph(v, gl, gn, (uint32_t)i);
            }
        }
        if (m->a[i] & MD_CONCEAL)
            continue;
        v->t[v->n] = s[i];
        v->a[v->n] = m->a[i];
        v->map[v->n] = (uint32_t)i;
        v->n++;
    }
    return 0;
}

void view_free(view_t *v)
{
    free(v->t);
    free(v->a);
    free(v->map);
    memset(v, 0, sizeof *v);
}

size_t view_source(const view_t *v, size_t i) { return i < v->n ? v->map[i] : v->src_n; }
