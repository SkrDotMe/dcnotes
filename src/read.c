/* read.c - reading mode.
 *
 * Tables and embedded notes make rows that do not exist in the source, so
 * reading mode does not go through the editor's line logic.  The note is
 * laid out once into a flat list of finished rows, and scrolling is moving
 * an index.  It is laid out again only when the text, the width or the set
 * of notes changes.
 *
 * What it reads may be anybody's, so there are limits: embedding stops at
 * MAX_DEPTH and at a cycle, and a table too large is shown as plain lines. */
#include "read.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "guide.h"
#include "input.h"
#include "layout.h"
#include "nav.h"
#include "utf8.h"

#define MAX_DEPTH  4
#define MAX_COLS   32
#define MAX_ROWS   500
#define MAX_RROWS  2000000u

enum { LINK_NOTE, LINK_URL, LINK_EMBED };
enum { B_TOP, B_MID, B_BOTTOM };

typedef struct {
    app_t      *a;
    read_t     *r;
    const char *src;        /* vault path of the text being laid out, or NULL */
    uint32_t    src_id;
    uint32_t    stack[MAX_DEPTH + 1];
    int         sp, depth;
    uint32_t    parent;     /* source line of the top note, for embedded rows */
    int         top;
} ctx_t;

/* ---- the row store ---------------------------------------------------- */

static int reserve(read_t *r, size_t more)
{
    if (r->n + more <= r->cap)
        return 0;
    size_t nc = r->cap ? r->cap : 4096;
    while (nc < r->n + more)
        nc *= 2;
    char *t = realloc(r->t, nc);
    if (t)
        r->t = t;
    uint16_t *at = realloc(r->at, nc * sizeof *at);
    if (at)
        r->at = at;
    if (!t || !at)
        return -1;
    r->cap = nc;
    return 0;
}

static void put(read_t *r, const char *s, size_t n, unsigned attr, const uint16_t *each)
{
    if (reserve(r, n) != 0)
        return;
    memcpy(r->t + r->n, s, n);
    for (size_t i = 0; i < n; i++)
        r->at[r->n + i] = (uint16_t)(each ? (each[i] | attr) : attr);
    r->n += n;
}

static const char *glyph(const read_t *r, const char *utf8, const char *plain) { return r->ascii ? plain : utf8; }

static rrow_t *row_begin(ctx_t *c, int heading, uint32_t line)
{
    read_t *r = c->r;
    if (r->nrows >= MAX_RROWS)
        return NULL;
    if (r->nrows == r->rcap) {
        size_t nc = r->rcap ? r->rcap * 2 : 256;
        rrow_t *v = realloc(r->rows, nc * sizeof *v);
        if (!v)
            return NULL;
        r->rows = v;
        r->rcap = nc;
    }
    rrow_t *w = &r->rows[r->nrows++];
    w->off = (uint32_t)r->n;
    w->n = 0;
    w->heading = (uint8_t)heading;
    w->line = c->depth ? c->parent : line;
    for (int d = 0; d < c->depth; d++) { /* the bar of each embedding level */
        const char *b = glyph(r, "\xe2\x94\x82 ", "| ");
        put(r, b, strlen(b), MD_MARK | MD_GLYPH, NULL);
    }
    return w;
}

static void row_end(read_t *r) { r->rows[r->nrows - 1].n = (uint32_t)r->n - r->rows[r->nrows - 1].off; }

static int text_width(const ctx_t *c)
{
    int w = c->r->width - 2 * c->depth;
    return w < 4 ? 4 : w;
}

static void add_link(read_t *r, size_t row, uint32_t a, uint32_t b, int kind, const char *t, size_t tn, const char *sub, size_t sn)
{
    if (r->nlinks == r->lcap) {
        size_t nc = r->lcap ? r->lcap * 2 : 64;
        rlink_t *v = realloc(r->links, nc * sizeof *v);
        if (!v)
            return;
        r->links = v;
        r->lcap = nc;
    }
    rlink_t *L = &r->links[r->nlinks++];
    L->row = (uint32_t)row;
    L->a = a;
    L->b = b;
    L->kind = (uint8_t)kind;
    L->target = (uint32_t)r->str.len;
    L->tlen = (uint32_t)tn;
    sb_put(&r->str, t, tn);
    L->sub = (uint32_t)r->str.len;
    L->sublen = (uint32_t)sn;
    sb_put(&r->str, sub, sn);
}

/* Record the links of a parsed line.  Row base[k] starts at display offset
 * v_row[k].  Events are in source order, and so is the display text. */
static void record_links(ctx_t *c, const char *s, size_t first_row, const size_t *v_row, size_t nv, uint32_t prefix)
{
    read_t *r = c->r;
    const md_line_t *m = &r->ml;
    const view_t *v = &r->v;
    size_t i = 0;
    for (size_t k = 0; k < m->nev; k++) {
        const md_ev_t *e = &m->ev[k];
        if (e->kind > MD_EV_URL)
            continue;
        while (i < v->n && v->map[i] < e->off)
            i++;
        size_t a = i;
        size_t b = a;
        while (b < v->n && v->map[b] < e->off + e->len)
            b++;
        if (a == b)
            continue;
        i = b;
        char tb[4096];
        const char *raw;
        size_t rawn;
        int kind = e->kind == MD_EV_EMBED ? LINK_EMBED : LINK_NOTE;
        if (e->kind == MD_EV_URL) {
            raw = s + e->target;
            rawn = e->target_len;
            kind = LINK_URL;
        } else if (!idx_event_target(c->src ? c->src : "", e, s, tb, sizeof tb, &raw, &rawn)) {
            raw = s + e->target;
            rawn = e->target_len;
            kind = LINK_URL;
        }
        size_t rw = 0;
        while (rw + 1 < nv && v_row[rw + 1] <= a)
            rw++;
        size_t end = rw + 1 < nv ? v_row[rw + 1] : v->n;
        if (b > end)
            b = end;
        size_t base = r->rows[first_row + rw].off + prefix - v_row[rw];
        add_link(r, first_row + rw, (uint32_t)(base + a), (uint32_t)(base + b), kind, raw, rawn, s + e->sub, e->sub_len);
    }
}

/* ---- ordinary lines --------------------------------------------------- */

static void emit_line(ctx_t *c, const char *s, size_t n, uint32_t line)
{
    read_t *r = c->r;
    app_t *a = c->a;
    int w = text_width(c);
    if (!c->depth) /* links of embedded notes are judged from their own place */
        nav_mark_links(a, s, n, &r->ml);
    if (view_build(s, n, &r->ml, 1, w, r->ascii, &r->v) != 0)
        return;
    size_t k = 0;
    while (k < n && (s[k] == ' ' || s[k] == '\t'))
        k++;
    if (!r->v.n && k < n) /* nothing but a hidden comment */
        return;
    if (layout_wrap(r->v.t, r->v.n, w, r->tab, &r->wr) != 0)
        return;
    size_t first = r->nrows;
    uint32_t prefix = 0;
    for (size_t i = 0; i < r->wr.n; i++) {
        size_t f = r->wr.row[i], e = i + 1 < r->wr.n ? r->wr.row[i + 1] : r->v.n;
        size_t before = r->n;
        if (!row_begin(c, r->ml.heading, line))
            return;
        prefix = (uint32_t)(r->n - before);
        put(r, r->v.t + f, e - f, 0, r->v.a + f);
        row_end(r);
    }
    record_links(c, s, first, r->wr.row, r->wr.n, prefix);
}

/* ---- tables ----------------------------------------------------------- */

typedef struct {
    size_t a, n;
} cell_t;

/* the cells of a table row; a | in code or after a backslash is not a border */
static int split_cells(const char *s, size_t n, cell_t *out, int max)
{
    size_t i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t'))
        i++;
    if (i < n && s[i] == '|')
        i++;
    int k = 0, code = 0;
    size_t st = i;
    for (; i <= n; i++) {
        if (i < n && s[i] == '\\') {
            i++;
            continue;
        }
        if (i < n && s[i] == '`')
            code = !code;
        if (i == n || (s[i] == '|' && !code)) {
            size_t a = st, e = i < n ? i : n;
            while (a < e && (s[a] == ' ' || s[a] == '\t'))
                a++;
            while (e > a && (s[e - 1] == ' ' || s[e - 1] == '\t'))
                e--;
            if (i < n || e > a) { /* nothing after the last border is no cell */
                if (k == max)
                    return -1;
                out[k].a = a;
                out[k].n = e - a;
                k++;
            }
            st = i + 1;
        }
    }
    return k;
}

static int is_delim_row(const char *s, size_t n, char *align, int *cols)
{
    cell_t c[MAX_COLS];
    if (!memchr(s, '|', n) || !memchr(s, '-', n))
        return 0;
    int k = split_cells(s, n, c, MAX_COLS);
    if (k <= 0)
        return 0;
    for (int i = 0; i < k; i++) {
        const char *p = s + c[i].a;
        size_t m = c[i].n, a = 0, e = m;
        if (!m)
            return 0;
        int left = p[0] == ':', right = p[m - 1] == ':';
        a += (size_t)left;
        e -= m > (size_t)left ? (size_t)right : 0;
        if (a >= e)
            return 0;
        for (size_t j = a; j < e; j++)
            if (p[j] != '-')
                return 0;
        align[i] = right ? (left ? 'c' : 'r') : 'l';
    }
    *cols = k;
    return 1;
}

static int cells_of_view(const read_t *r)
{
    int col = 0;
    for (size_t i = 0; i < r->v.n;) {
        int cells, pr;
        i += layout_step(r->v.t, r->v.n, i, col, r->tab, &cells, &pr);
        col += cells;
    }
    return col;
}

static void parse_cell(ctx_t *c, const char *s, size_t n)
{
    read_t *r = c->r;
    md_parse(s, n, BS_NORMAL, 0, &r->ml);
    if (!c->depth)
        nav_mark_links(c->a, s, n, &r->ml);
    view_build(s, n, &r->ml, 1, 4, r->ascii, &r->v);
}

static void pad(read_t *r, int n, unsigned attr)
{
    for (int i = 0; i < n; i++)
        put(r, " ", 1, attr, NULL);
}

static void border(ctx_t *c, const int *w, int cols, int which, uint32_t line)
{
    read_t *r = c->r;
    static const char *const U[3][3] = {
        {"\xe2\x94\x8c", "\xe2\x94\xac", "\xe2\x94\x90"},
        {"\xe2\x94\x9c", "\xe2\x94\xbc", "\xe2\x94\xa4"},
        {"\xe2\x94\x94", "\xe2\x94\xb4", "\xe2\x94\x98"},
    };
    const char *h = glyph(r, "\xe2\x94\x80", "-");
    if (!row_begin(c, 0, line))
        return;
    for (int k = 0; k < cols; k++) {
        const char *g = r->ascii ? "+" : U[which][k ? 1 : 0];
        put(r, g, strlen(g), MD_MARK | MD_GLYPH, NULL);
        for (int i = 0; i < w[k] + 2; i++)
            put(r, h, strlen(h), MD_MARK | MD_GLYPH, NULL);
    }
    const char *e = r->ascii ? "+" : U[which][2];
    put(r, e, strlen(e), MD_MARK | MD_GLYPH, NULL);
    row_end(r);
}

/* a parsed cell into a column of w cells */
static void put_cell(ctx_t *c, const char *s, int w, char al, unsigned attr, size_t row)
{
    read_t *r = c->r;
    int have = cells_of_view(r), cut = have > w, used = 0;
    size_t keep = r->v.n;
    if (cut) { /* cut at a character, and leave room for the mark */
        keep = 0;
        for (size_t i = 0; i < r->v.n;) {
            int cells, pr;
            size_t l = layout_step(r->v.t, r->v.n, i, used, r->tab, &cells, &pr);
            if (used + cells > w - 1)
                break;
            used += cells;
            i += l;
            keep = i;
        }
    } else {
        used = have;
    }
    int left = al == 'r' ? w - used - (cut ? 1 : 0) : al == 'c' ? (w - used) / 2 : 0;
    pad(r, left, 0);
    size_t at = r->n;
    put(r, r->v.t, keep, attr, r->v.a);
    if (cut) {
        const char *e = glyph(r, "\xe2\x80\xa6", ".");
        put(r, e, strlen(e), MD_MARK | MD_GLYPH, NULL);
        used++;
    }
    pad(r, w - used - left, 0);
    r->v.n = keep; /* a link past the cut is not followable */
    size_t zero = 0;
    uint32_t delta = (uint32_t)(at - r->rows[row].off);
    record_links(c, s, row, &zero, 1, delta);
}

/* A table starting at line s.  Returns the lines used, or 0 if it is no table
 * or too large to lay out. */
static size_t emit_table(ctx_t *c, const char *const *ls, const size_t *ln, size_t lines, uint32_t first_line)
{
    read_t *r = c->r;
    char align[MAX_COLS];
    int cols;
    if (lines < 2 || !memchr(ls[0], '|', ln[0]) || !is_delim_row(ls[1], ln[1], align, &cols))
        return 0;
    size_t used = 2;
    while (used < lines && used < MAX_ROWS && ln[used] && memchr(ls[used], '|', ln[used]))
        used++;
    int w[MAX_COLS] = {0};
    cell_t cl[MAX_COLS];
    for (size_t l = 0; l < used; l++) {
        if (l == 1)
            continue;
        int k = split_cells(ls[l], ln[l], cl, MAX_COLS);
        if (k < 0)
            return 0;
        for (int i = 0; i < k && i < cols; i++) {
            parse_cell(c, ls[l] + cl[i].a, cl[i].n);
            int cw = cells_of_view(r);
            if (cw > w[i])
                w[i] = cw;
        }
    }
    /* shrink the widest columns until the table fits */
    int avail = text_width(c) - 3 * cols - 1;
    if (avail < cols)
        return 0;
    for (int i = 0; i < cols; i++)
        if (w[i] < 1)
            w[i] = 1;
    for (;;) {
        int sum = 0, big = 0;
        for (int i = 0; i < cols; i++) {
            sum += w[i];
            if (w[i] > w[big])
                big = i;
        }
        if (sum <= avail || w[big] <= 1)
            break;
        w[big]--;
    }
    border(c, w, cols, B_TOP, first_line);
    const char *bar = glyph(r, "\xe2\x94\x82", "|");
    for (size_t l = 0; l < used; l++) {
        if (l == 1) {
            border(c, w, cols, B_MID, first_line + 1);
            continue;
        }
        int k = split_cells(ls[l], ln[l], cl, MAX_COLS);
        if (!row_begin(c, 0, first_line + (uint32_t)l))
            return used;
        size_t row = r->nrows - 1;
        for (int i = 0; i < cols; i++) {
            put(r, bar, strlen(bar), MD_MARK | MD_GLYPH, NULL);
            put(r, " ", 1, 0, NULL);
            if (i < k) {
                parse_cell(c, ls[l] + cl[i].a, cl[i].n);
                put_cell(c, ls[l] + cl[i].a, w[i], align[i], l == 0 ? MD_BOLD : 0, row);
            } else {
                pad(r, w[i], 0);
            }
            put(r, " ", 1, 0, NULL);
        }
        put(r, bar, strlen(bar), MD_MARK | MD_GLYPH, NULL);
        row_end(r);
    }
    border(c, w, cols, B_BOTTOM, first_line + (uint32_t)used - 1);
    return used;
}

/* ---- embedding -------------------------------------------------------- */

static void layout_text(ctx_t *c, const char *t, size_t n, uint32_t start_line);

/* a copy of the text of a note: the open buffer if there is one */
static char *note_text(app_t *a, const char *rel, size_t *n)
{
    for (int i = 0; i < a->ndocs; i++) {
        const char *r = nav_rel(a, a->docs[i]);
        if (r && !strcmp(r, rel)) {
            *n = buf_len(&a->docs[i]->ed.b);
            char *p = malloc(*n + 1);
            if (p)
                buf_copy(&a->docs[i]->ed.b, 0, *n, p);
            return p;
        }
    }
    if (vault_read(a->v, rel) != 0)
        return NULL;
    *n = a->v->rb.len;
    char *p = malloc(*n + 1);
    if (p && *n)
        memcpy(p, a->v->rb.p, *n);
    return p;
}

/* the bytes of the heading's section or the block's line; 0 if not there */
static int find_section(read_t *r, const char *t, size_t n, const char *sub, size_t sn, size_t *from, size_t *to)
{
    char want[600], got[600];
    int block = sn && sub[0] == '^';
    if (sn - (size_t)block >= sizeof want)
        return 0;
    size_t wn = utf8_norm(sub + block, sn - (size_t)block, want);
    uint8_t st = BS_NORMAL;
    int found = 0, level = 0, first = 1;
    size_t p = 0;
    for (;;) {
        const char *q = n > p ? memchr(t + p, '\n', n - p) : NULL;
        size_t e = q ? (size_t)(q - t) : n, len = e - p;
        const char *line = n ? t + p : "";
        if (len && q && line[len - 1] == '\r')
            len--;
        st = md_parse(line, len, st, first, &r->ml);
        first = 0;
        for (size_t k = 0; k < r->ml.nev; k++) {
            const md_ev_t *v = &r->ml.ev[k];
            if (found && !block && v->kind == MD_EV_HEADING && v->level <= level) {
                *to = p;
                return 1;
            }
            if (found || v->kind != (block ? MD_EV_BLOCKID : MD_EV_HEADING) || v->target_len >= sizeof got)
                continue;
            size_t gn = utf8_norm(line + v->target, v->target_len, got);
            if (gn == wn && !memcmp(got, want, wn)) {
                found = 1;
                level = v->level;
                *from = p;
                if (block) {
                    *to = e;
                    return 1;
                }
            }
        }
        if (!q)
            break;
        p = e + 1;
    }
    if (found)
        *to = n;
    return found;
}

/* a line that is nothing but ![[note]]: lay the note out here.  1 = done */
static int try_embed(ctx_t *c, const char *s, size_t n, uint32_t line)
{
    app_t *a = c->a;
    read_t *r = c->r;
    if (!a->v || r->ml.nev != 1 || r->ml.ev[0].kind != MD_EV_EMBED || c->depth >= MAX_DEPTH || !r->ml.ev[0].target_len)
        return 0;
    md_ev_t e = r->ml.ev[0];
    size_t k = 0, en = n;
    while (k < n && (s[k] == ' ' || s[k] == '\t'))
        k++;
    while (en > k && (s[en - 1] == ' ' || s[en - 1] == '\t'))
        en--;
    if (e.off != k || e.off + e.len != en)
        return 0;
    index_t *ix = &a->v->ix;
    char tb[4096], sub[600];
    const char *raw;
    size_t rawn;
    if (e.sub_len >= sizeof sub || !idx_event_target(c->src ? c->src : "", &e, s, tb, sizeof tb, &raw, &rawn) || !rawn)
        return 0;
    memcpy(sub, s + e.sub, e.sub_len);
    uint32_t id = idx_resolve_text(ix, raw, rawn, c->src_id);
    if (id == IDX_NONE || (ix->notes[id].flags & NOTE_ATTACH))
        return 0;
    for (int i = 0; i < c->sp; i++)
        if (c->stack[i] == id)
            return 0;
    char rel[PATH_MAX];
    snprintf(rel, sizeof rel, "%s", idx_path(ix, &ix->notes[id]));
    size_t tn = 0;
    char *t = note_text(a, rel, &tn);
    if (!t)
        return 0;
    size_t from = 0, to = tn;
    if (e.sub_len && !find_section(r, t, tn, sub, e.sub_len, &from, &to)) {
        free(t);
        return 0;
    }
    ctx_t in = *c;
    in.src = rel;
    in.src_id = id;
    in.stack[in.sp++] = id;
    in.depth = c->depth + 1;
    in.parent = c->depth ? c->parent : line;
    /* the name of the note it came from */
    if (row_begin(&in, 0, line)) {
        size_t nl = strlen(rel);
        if (nl >= 3 && !strcasecmp(rel + nl - 3, ".md"))
            nl -= 3;
        put(r, rel, nl, MD_MARK, NULL);
        row_end(r);
    }
    layout_text(&in, t + from, to - from, 0);
    free(t);
    return 1;
}

/* ---- a whole text ----------------------------------------------------- */

static void layout_text(ctx_t *c, const char *t, size_t n, uint32_t start_line)
{
    read_t *r = c->r;
    /* the lines, so a table can look ahead */
    size_t nl = 1;
    for (const char *p = t, *e = t + n; n && (p = memchr(p, '\n', (size_t)(e - p))); p++)
        nl++;
    const char **ls = malloc(nl * sizeof *ls);
    size_t *ln = malloc(nl * sizeof *ln);
    if (!ls || !ln) {
        free(ls);
        free(ln);
        return;
    }
    size_t k = 0, p = 0;
    for (;;) {
        const char *q = n > p ? memchr(t + p, '\n', n - p) : NULL;
        size_t e = q ? (size_t)(q - t) : n, len = e - p;
        ls[k] = n ? t + p : "";
        if (len && q && ls[k][len - 1] == '\r')
            len--;
        ln[k++] = len;
        if (!q)
            break;
        p = e + 1;
    }
    if (k > 1 && !ln[k - 1]) /* the end of the last line is not a line */
        k--;
    uint8_t st = BS_NORMAL;
    for (size_t l = 0; l < k; l++) {
        const char *s = ls[l];
        size_t len = ln[l];
        uint32_t line = start_line + (uint32_t)l;
        int first = l == 0 && !start_line;
        if (md_state_text(st) && len && memchr(s, '|', len) && len <= MD_MAX_LINE) {
            size_t used = emit_table(c, ls + l, ln + l, k - l, line);
            if (used) {
                for (size_t i = 0; i < used; i++)
                    st = md_next_state(ls[l + i], ln[l + i], st, l + i == 0, &r->ml);
                l += used - 1;
                continue;
            }
        }
        uint8_t was = st;
        st = md_parse(s, len, st, first, &r->ml);
        int fence_edge = (st != was && ((st & (BS_FENCE | BS_TILDE)) || (was & (BS_FENCE | BS_TILDE)))) && st != BS_UNKNOWN && was != BS_UNKNOWN;
        int front = was == BS_FRONT || was == BS_FRONT_TAGS || was == BS_FRONT_ALIASES || st == BS_FRONT;
        if (front || fence_edge)
            continue;
        if (md_state_text(was) && r->ml.nev == 1 && r->ml.ev[0].kind == MD_EV_EMBED) {
            if (try_embed(c, s, len, line))
                continue;
            md_parse(s, len, was, first, &r->ml); /* looking used the parser */
        }
        emit_line(c, s, len, line);
    }
    free(ls);
    free(ln);
}

static void lay_out(app_t *a)
{
    read_t *r = &a->read;
    ed_t *e = &a->doc->ed;
    r->n = r->nrows = r->nlinks = 0;
    r->str.len = 0;
    r->width = e->width;
    r->tab = e->tab ? e->tab : 4;
    r->ascii = !a->utf8;
    r->rev = e->b.rev;
    r->doc = a->doc;
    r->gen = a->v ? a->v->ix.gen : 0;
    ctx_t c;
    memset(&c, 0, sizeof c);
    c.a = a;
    c.r = r;
    c.src = nav_rel(a, a->doc);
    c.src_id = a->v && c.src ? idx_find(&a->v->ix, c.src) : IDX_NONE;
    if (c.src_id != IDX_NONE)
        c.stack[c.sp++] = c.src_id;
    size_t n = buf_len(&e->b);
    const char *t = n ? buf_linear(&e->b) : "";
    layout_text(&c, t, n, 0);
}

static size_t max_top(const app_t *a)
{
    size_t h = (size_t)app_text_rows(a);
    return a->read.nrows > h ? a->read.nrows - h : 0;
}

/* the row where a source line is, or the first after it */
static size_t row_of_line(const read_t *r, uint32_t line)
{
    size_t lo = 0, hi = r->nrows;
    while (lo < hi) {
        size_t m = lo + (hi - lo) / 2;
        if (r->rows[m].line < line)
            lo = m + 1;
        else
            hi = m;
    }
    return lo;
}

static void lay_out_guide(app_t *a)
{
    read_t *r = &a->read;
    ed_t *e = &a->doc->ed;
    r->n = r->nrows = r->nlinks = 0;
    r->str.len = 0;
    r->width = e->width;
    r->tab = e->tab ? e->tab : 4;
    r->ascii = !a->utf8;
    r->guide_built = 1;
    ctx_t c;
    memset(&c, 0, sizeof c);
    c.a = a;
    c.r = r;
    c.src_id = IDX_NONE;
    const char *t = guide_text();
    layout_text(&c, t, strlen(t), 0);
}

void read_sync(app_t *a)
{
    read_t *r = &a->read;
    ed_t *e = &a->doc->ed;
    if (r->guide) {
        if (!r->guide_built || r->width != e->width) {
            lay_out_guide(a);
            if (r->top > max_top(a))
                r->top = max_top(a);
        }
        return;
    }
    int fresh = r->doc != a->doc;
    if (!fresh && r->rev == e->b.rev && r->width == e->width && (!a->v || r->gen == a->v->ix.gen))
        return;
    lay_out(a);
    r->sel = -1;
    if (fresh)
        r->top = row_of_line(r, (uint32_t)buf_line_of(&e->b, e->cur));
    if (r->top > max_top(a))
        r->top = max_top(a);
}

void read_toggle(app_t *a)
{
    read_t *r = &a->read;
    ed_t *e = &a->doc->ed;
    if (r->on) {
        r->on = 0;
        if (r->top < r->nrows && r->rows[r->top].line < e->b.nl) {
            ed_set_cursor(e, buf_line_start(&e->b, r->rows[r->top].line), 0);
            e->top = r->rows[r->top].line;
            e->top_row = 0;
        }
        a->follow = 1;
        return;
    }
    r->on = 1;
    r->doc = NULL;
    r->sel = -1;
    a->comp.on = 0;
    read_sync(a);
}

void read_scroll(app_t *a, int by)
{
    read_t *r = &a->read;
    size_t m = max_top(a);
    if (by < 0)
        r->top = r->top > (size_t)-by ? r->top - (size_t)-by : 0;
    else
        r->top = r->top + (size_t)by < m ? r->top + (size_t)by : m;
}

static void select_link(app_t *a, int dir)
{
    read_t *r = &a->read;
    size_t h = (size_t)app_text_rows(a);
    if (!r->nlinks)
        return;
    long i = r->sel;
    if (i < 0) { /* start from what is on screen */
        i = dir > 0 ? -1 : (long)r->nlinks;
        for (size_t k = 0; k < r->nlinks; k++) {
            if (dir > 0 && r->links[k].row < r->top)
                i = (long)k;
            if (dir < 0 && r->links[k].row >= r->top + h) {
                i = (long)k;
                break;
            }
        }
    }
    i += dir;
    if (i < 0 || i >= (long)r->nlinks)
        i = dir > 0 ? 0 : (long)r->nlinks - 1;
    r->sel = (int)i;
    uint32_t row = r->links[i].row;
    if (row < r->top)
        r->top = row;
    else if (row >= r->top + h)
        r->top = row - h + 1;
    if (r->top > max_top(a))
        r->top = max_top(a);
}

void read_follow(app_t *a)
{
    read_t *r = &a->read;
    if (r->sel < 0 || (size_t)r->sel >= r->nlinks) {
        set_msg(a, "Valitse linkki Tab-näppäimellä.", 0);
        return;
    }
    const rlink_t L = r->links[r->sel];
    char t[4096], sub[600];
    if (L.tlen >= sizeof t || L.sublen >= sizeof sub)
        return;
    memcpy(t, r->str.p + L.target, L.tlen);
    memcpy(sub, r->str.p + L.sub, L.sublen);
    t[L.tlen] = sub[L.sublen] = '\0';
    doc_t *was = a->doc;
    nav_follow_target(a, L.kind == LINK_URL ? 1 : L.kind == LINK_EMBED ? 2 : 0, t, L.tlen, sub);
    if (a->doc == was) { /* a heading of this note */
        ed_t *e = &a->doc->ed;
        r->top = row_of_line(r, (uint32_t)buf_line_of(&e->b, e->cur));
        if (r->top > max_top(a))
            r->top = max_top(a);
    } else if (!a->doc->disk.exists) { /* a new note is for writing */
        r->on = 0;
    }
}

void read_click(app_t *a, int row, int col)
{
    read_t *r = &a->read;
    size_t rw = r->top + (size_t)row;
    if (rw >= r->nrows || col < 0)
        return;
    const rrow_t *w = &r->rows[rw];
    int c = 0;
    size_t i = w->off, end = w->off + w->n;
    while (i < end) {
        int cells, pr;
        size_t l = layout_step(r->t + w->off, w->n, i - w->off, c, r->tab, &cells, &pr);
        if (c + cells > col)
            break;
        c += cells;
        i += l;
    }
    for (size_t k = 0; k < r->nlinks; k++)
        if (r->links[k].row == rw && i >= r->links[k].a && i < r->links[k].b) {
            r->sel = (int)k;
            read_follow(a);
            return;
        }
}

int read_key(app_t *a, int key)
{
    read_t *r = &a->read;
    int h = app_text_rows(a);
    switch (key) {
    case KEY_UP: read_scroll(a, -1); return 1;
    case KEY_DOWN: read_scroll(a, 1); return 1;
    case KEY_PGUP: read_scroll(a, -(h - 1)); return 1;
    case KEY_PGDN:
    case ' ': read_scroll(a, h - 1); return 1;
    case KEY_HOME: r->top = 0; return 1;
    case KEY_END: r->top = max_top(a); return 1;
    case '\t': select_link(a, 1); return 1;
    case KEY_BTAB: select_link(a, -1); return 1;
    case KEY_ENTER: read_follow(a); return 1;
    case KEY_ESC:
        if (r->sel >= 0)
            r->sel = -1;
        else
            read_toggle(a);
        return 1;
    default:
        return 0;
    }
}

void guide_toggle(app_t *a)
{
    read_t *r = &a->read;
    if (!r->guide) {
        r->was_on = r->on;
        r->was_top = r->top;
        r->guide = 1;
        r->guide_built = 0;
        r->on = 1;
        r->top = 0;
        r->sel = -1;
        a->comp.on = 0;
        if (a->pn.focus != FOCUS_TEXT) {
            a->pn.focus = FOCUS_TEXT;
            app_geometry(a);
        }
        read_sync(a);
        return;
    }
    r->guide = 0;
    r->on = r->was_on;
    r->doc = NULL; /* what is in the store is the guide */
    r->rev = 0;
    r->top = 0;
    if (r->on) {
        read_sync(a);
        r->top = r->was_top > max_top(a) ? max_top(a) : r->was_top;
    }
    a->follow = 1;
}

void guide_key(app_t *a, int key)
{
    switch (key) {
    case KEY_ESC:
    case KEY_F1:
    case 'q':
        guide_toggle(a);
        break;
    case KEY_UP:
    case KEY_DOWN:
    case KEY_PGUP:
    case KEY_PGDN:
    case KEY_HOME:
    case KEY_END:
    case ' ':
        read_key(a, key);
        break;
    default:
        break;
    }
}

void read_free(app_t *a)
{
    read_t *r = &a->read;
    free(r->t);
    free(r->at);
    free(r->rows);
    free(r->links);
    sb_free(&r->str);
    md_free(&r->ml);
    view_free(&r->v);
    layout_free(&r->wr);
}
