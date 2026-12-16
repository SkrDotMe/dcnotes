/* edit.c - editing commands.
 *
 * Every change goes through replace() or line_edit(), which is where a
 * read-only note refuses it.  The cursor is a byte offset and never stops
 * inside a grapheme cluster or between the CR and LF of a line ending. */
#include "edit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "utf8.h"

/* ---- helpers ---------------------------------------------------------- */

static int reserve_scratch(ed_t *e, size_t n)
{
    if (n + 1 <= e->scap)
        return 0;
    size_t nc = e->scap ? e->scap : 256;
    while (nc < n + 1)
        nc *= 2;
    char *s = realloc(e->s, nc);
    if (!s)
        return -1;
    e->s = s;
    e->scap = nc;
    return 0;
}

void ed_fetch(ed_t *e, size_t line)
{
    size_t a = buf_line_start(&e->b, line), n = buf_line_end(&e->b, line) - a;
    if (reserve_scratch(e, n) != 0) {
        e->oom = 1;
        n = 0;
    }
    if (n)
        buf_copy(&e->b, a, n, e->s);
    e->sn = n;
    if (layout_wrap(e->s, n, e->width, e->tab, &e->wr) != 0)
        e->oom = 1;
}

/* Recompute line states from the first stale line, and stop as soon as past
 * the edited lines a state comes out as it was. */
void ed_sync_states(ed_t *e)
{
    buf_t *b = &e->b;
    if (!b->bs_dirty)
        return;
    for (size_t l = b->bs_lo; l + 1 < b->nl; l++) {
        size_t a = buf_line_start(b, l), n = buf_line_end(b, l) - a;
        if (reserve_scratch(e, n) != 0) {
            e->oom = 1;
            return; /* stays dirty: the next call tries again */
        }
        if (n)
            buf_copy(b, a, n, e->s);
        uint8_t next = md_next_state(e->s, n, b->bs[l], l == 0, &e->ml);
        int same = b->bs[l + 1] == next;
        b->bs[l + 1] = next;
        if (same && l + 1 >= b->bs_hi)
            break;
    }
    b->bs_dirty = 0;
}

static int line_is_raw(const ed_t *e, size_t line)
{
    size_t a, c;
    if (!e->preview || line == buf_line_of(&e->b, e->cur))
        return 1;
    return ed_sel_range(e, &a, &c) && line >= buf_line_of(&e->b, a) && line <= buf_line_of(&e->b, c);
}

void ed_view(ed_t *e, size_t line)
{
    ed_sync_states(e);
    size_t a = buf_line_start(&e->b, line), n = buf_line_end(&e->b, line) - a;
    if (reserve_scratch(e, n) != 0) {
        e->oom = 1;
        n = 0;
    }
    if (n)
        buf_copy(&e->b, a, n, e->s);
    e->sn = n;
    md_parse(e->s, n, e->b.bs[line], line == 0, &e->ml);
    if (e->mark_links)
        e->mark_links(e->mark_ctx, e->s, n, &e->ml);
    if (view_build(e->s, n, &e->ml, !line_is_raw(e, line), e->width, e->ascii, &e->v) != 0) {
        e->oom = 1;
        e->v.n = 0;
        e->v.src_n = 0;
    }
    if (layout_wrap(e->v.t, e->v.n, e->width, e->tab, &e->wr) != 0)
        e->oom = 1;
}

int ed_load(ed_t *e, const char *p, size_t n)
{
    if (buf_load(&e->b, p, n) != 0)
        return -1;
    size_t lf = 0, crlf = 0;
    for (size_t i = 0; i < n; i++)
        if (p[i] == '\n') {
            lf++;
            crlf += i && p[i - 1] == '\r';
        }
    e->eol = crlf * 2 > lf ? "\r\n" : "\n";
    e->cur = e->anc = 0;
    e->sel = 0;
    e->want = -1;
    e->top = e->top_row = 0;
    return 0;
}

void ed_free(ed_t *e)
{
    buf_free(&e->b);
    layout_free(&e->wr);
    md_free(&e->ml);
    view_free(&e->v);
    free(e->s);
    e->s = NULL;
    e->scap = e->sn = 0;
}

static void replace(ed_t *e, size_t off, size_t ndel, const char *ins, size_t nins, size_t after, int merge)
{
    if (e->readonly) {
        e->denied = 1;
        return;
    }
    if (buf_edit(&e->b, off, ndel, ins, nins, e->cur, after, merge) != 0) {
        e->oom = 1;
        return;
    }
    e->cur = after;
    e->sel = 0;
    e->want = -1;
}

void ed_replace_range(ed_t *e, size_t off, size_t ndel, const char *ins, size_t nins, size_t after)
{
    replace(e, off, ndel, ins, nins, after, 0);
}

int ed_sel_range(const ed_t *e, size_t *a, size_t *c)
{
    if (!e->sel || e->cur == e->anc)
        return 0;
    *a = e->cur < e->anc ? e->cur : e->anc;
    *c = e->cur < e->anc ? e->anc : e->cur;
    return 1;
}

static size_t line_of_cursor(const ed_t *e) { return buf_line_of(&e->b, e->cur); }

/* ---- position --------------------------------------------------------- */

void ed_pos(ed_t *e, size_t *line, size_t *row, int *col)
{
    size_t l = line_of_cursor(e);
    ed_fetch(e, l);
    size_t i = e->cur - buf_line_start(&e->b, l);
    if (i > e->sn)
        i = e->sn;
    size_t r = layout_row_of(&e->wr, i);
    *line = l;
    *row = r;
    *col = layout_col(e->s, &e->wr, e->sn, r, i, e->tab);
}

void ed_follow(ed_t *e, int rows)
{
    size_t l, r;
    int c;
    ed_pos(e, &l, &r, &c);
    if (l < e->top || (l == e->top && r < e->top_row)) {
        e->top = l;
        e->top_row = r;
        return;
    }
    /* Rows of a line change when it gains or loses the cursor. */
    ed_view(e, e->top);
    if (e->top_row >= e->wr.n)
        e->top_row = e->wr.n - 1;
    /* count rows from the top of the screen to the cursor */
    size_t tl = e->top, tr = e->top_row;
    long k = 0;
    while ((tl < l || tr < r) && k < rows) {
        ed_view(e, tl);
        if (tl < l) {
            k += (long)(e->wr.n - tr);
            tl++;
            tr = 0;
        } else {
            k += (long)(r - tr);
            tr = r;
        }
    }
    if (k < rows && tl == l && tr == r)
        return;
    /* below the screen: walk up from the cursor */
    tl = l;
    tr = r;
    long left = rows - 1;
    while (left > 0) {
        if (tr >= (size_t)left) {
            tr -= (size_t)left;
            left = 0;
        } else {
            left -= (long)tr + 1;
            if (tl == 0) {
                tr = 0;
                break;
            }
            tl--;
            ed_view(e, tl);
            tr = e->wr.n - 1;
        }
    }
    e->top = tl;
    e->top_row = tr;
}

int ed_cursor_row(ed_t *e, int rows)
{
    size_t l, r;
    int c;
    ed_pos(e, &l, &r, &c);
    if (l < e->top || (l == e->top && r < e->top_row))
        return -1;
    size_t tl = e->top, tr = e->top_row;
    long k = 0;
    while ((tl < l || tr < r) && k < rows) {
        ed_view(e, tl);
        if (tl < l) {
            k += (long)e->wr.n - (long)tr;
            tl++;
            tr = 0;
        } else {
            k += (long)r - (long)tr;
            tr = r;
        }
    }
    return k < rows ? (int)k : -1;
}

void ed_scroll(ed_t *e, int rows, int by)
{
    (void)rows;
    while (by > 0) {
        ed_view(e, e->top);
        if (e->top_row + 1 < e->wr.n) {
            e->top_row++;
        } else if (e->top + 1 < e->b.nl) {
            e->top++;
            e->top_row = 0;
        } else {
            return;
        }
        by--;
    }
    while (by < 0) {
        if (e->top_row > 0) {
            e->top_row--;
        } else if (e->top > 0) {
            e->top--;
            ed_view(e, e->top);
            e->top_row = e->wr.n - 1;
        } else {
            return;
        }
        by++;
    }
}

int ed_offset_at(ed_t *e, int y, int x, int rows, size_t *off)
{
    size_t l = e->top, r = e->top_row;
    if (y < 0 || y >= rows)
        return -1;
    ed_view(e, l);
    for (int k = 0; k < y; k++) {
        if (r + 1 < e->wr.n) {
            r++;
        } else if (l + 1 < e->b.nl) {
            l++;
            r = 0;
            ed_view(e, l);
        } else {
            *off = buf_len(&e->b);
            return 0;
        }
    }
    if (r >= e->wr.n)
        r = e->wr.n - 1;
    size_t d = layout_offset(e->v.t, &e->wr, e->v.n, r, x < 0 ? 0 : x, e->tab);
    *off = buf_line_start(&e->b, l) + view_source(&e->v, d);
    return 0;
}

/* ---- motion ----------------------------------------------------------- */

static void place(ed_t *e, size_t off, int extend, int keep_want)
{
    if (extend && !e->sel) {
        e->sel = 1;
        e->anc = e->cur;
    } else if (!extend) {
        e->sel = 0;
    }
    e->cur = off;
    if (e->sel && e->cur == e->anc)
        e->sel = 0;
    if (!keep_want)
        e->want = -1;
}

void ed_set_cursor(ed_t *e, size_t off, int extend)
{
    size_t len = buf_len(&e->b);
    if (off > len)
        off = len;
    size_t l = buf_line_of(&e->b, off), end = buf_line_end(&e->b, l);
    if (off > end) /* inside the line ending */
        off = end;
    place(e, off, extend, 0);
}

static size_t prev_stop(ed_t *e)
{
    size_t l = line_of_cursor(e), a = buf_line_start(&e->b, l);
    if (e->cur == a)
        return l ? buf_line_end(&e->b, l - 1) : 0;
    ed_fetch(e, l);
    size_t want = e->cur - a, p = 0, last = 0;
    int col = 0;
    while (p < want && p < e->sn) {
        int cells, pr;
        last = p;
        p += layout_step(e->s, e->sn, p, col, e->tab, &cells, &pr);
        col += cells;
    }
    return a + last;
}

static size_t next_stop(ed_t *e)
{
    size_t l = line_of_cursor(e), a = buf_line_start(&e->b, l), end = buf_line_end(&e->b, l);
    if (e->cur >= end)
        return l + 1 < e->b.nl ? buf_line_start(&e->b, l + 1) : e->cur;
    ed_fetch(e, l);
    int cells, pr;
    return e->cur + layout_step(e->s, e->sn, e->cur - a, 0, e->tab, &cells, &pr);
}

void ed_left(ed_t *e, int extend)
{
    size_t a, c;
    if (!extend && ed_sel_range(e, &a, &c)) {
        place(e, a, 0, 0);
        return;
    }
    place(e, prev_stop(e), extend, 0);
}

void ed_right(ed_t *e, int extend)
{
    size_t a, c;
    if (!extend && ed_sel_range(e, &a, &c)) {
        place(e, c, 0, 0);
        return;
    }
    place(e, next_stop(e), extend, 0);
}

static int is_word(unsigned char c)
{
    return c >= 0x80 || c == '_' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static size_t word_left_of(const ed_t *e, size_t p)
{
    while (p && !is_word(buf_at(&e->b, p - 1)))
        p--;
    while (p && is_word(buf_at(&e->b, p - 1)))
        p--;
    return p;
}

static size_t word_right_of(const ed_t *e, size_t p)
{
    size_t len = buf_len(&e->b);
    while (p < len && !is_word(buf_at(&e->b, p)))
        p++;
    while (p < len && is_word(buf_at(&e->b, p)))
        p++;
    return p;
}

void ed_word_left(ed_t *e, int extend) { ed_set_cursor(e, word_left_of(e, e->cur), extend); }

void ed_word_right(ed_t *e, int extend) { ed_set_cursor(e, word_right_of(e, e->cur), extend); }

void ed_vertical(ed_t *e, int dir, int extend)
{
    size_t l, r;
    int c;
    ed_pos(e, &l, &r, &c);
    if (e->want < 0)
        e->want = c;
    if (dir < 0) {
        if (r > 0) {
            r--;
        } else if (l > 0) {
            l--;
            ed_fetch(e, l);
            r = e->wr.n - 1;
        } else {
            place(e, 0, extend, 1);
            return;
        }
    } else {
        if (r + 1 < e->wr.n) {
            r++;
        } else if (l + 1 < e->b.nl) {
            l++;
            r = 0;
            ed_fetch(e, l);
        } else {
            place(e, buf_len(&e->b), extend, 1);
            return;
        }
    }
    size_t off = buf_line_start(&e->b, l) + layout_offset(e->s, &e->wr, e->sn, r, e->want, e->tab);
    place(e, off, extend, 1);
}

void ed_page(ed_t *e, int dir, int rows, int extend)
{
    for (int i = 0; i < (rows > 1 ? rows - 1 : 1); i++)
        ed_vertical(e, dir, extend);
}

void ed_home(ed_t *e, int extend)
{
    size_t l, r;
    int c;
    ed_pos(e, &l, &r, &c);
    place(e, buf_line_start(&e->b, l) + e->wr.row[r], extend, 0);
}

void ed_end(ed_t *e, int extend)
{
    size_t l, r;
    int c;
    ed_pos(e, &l, &r, &c);
    size_t off = layout_offset(e->s, &e->wr, e->sn, r, 1 << 30, e->tab);
    place(e, buf_line_start(&e->b, l) + off, extend, 0);
}

void ed_doc_home(ed_t *e, int extend) { place(e, 0, extend, 0); }

void ed_doc_end(ed_t *e, int extend) { place(e, buf_len(&e->b), extend, 0); }

void ed_select_all(ed_t *e)
{
    e->anc = 0;
    e->cur = buf_len(&e->b);
    e->sel = e->cur > 0;
    e->want = -1;
}

/* ---- text ------------------------------------------------------------- */

void ed_insert(ed_t *e, const char *p, size_t n)
{
    size_t a = e->cur, c = e->cur;
    ed_sel_range(e, &a, &c);
    replace(e, a, c - a, p, n, a + n, 0);
}

void ed_delete_selection(ed_t *e)
{
    size_t a, c;
    if (ed_sel_range(e, &a, &c))
        replace(e, a, c - a, "", 0, a, 0);
}

char *ed_selection(ed_t *e, size_t *n)
{
    size_t a, c;
    if (!ed_sel_range(e, &a, &c))
        return NULL;
    char *p = malloc(c - a + 1);
    if (!p) {
        e->oom = 1;
        return NULL;
    }
    buf_copy(&e->b, a, c - a, p);
    *n = c - a;
    return p;
}

static int byte_at(const ed_t *e, size_t i) { return i < buf_len(&e->b) ? buf_at(&e->b, i) : -1; }

void ed_type(ed_t *e, unsigned cp)
{
    char u[4];
    size_t l = utf8_encode(cp, u), a, c;
    int has = ed_sel_range(e, &a, &c);
    int close = cp == '[' ? ']' : cp == '(' ? ')' : 0;

    if (!has && (cp == ']' || cp == ')') && byte_at(e, e->cur) == (int)cp) {
        ed_right(e, 0);
        return;
    }
    if (close && has) { /* wrap the selection */
        size_t n = c - a;
        char *t = malloc(n + 2);
        if (!t) {
            e->oom = 1;
            return;
        }
        t[0] = (char)cp;
        buf_copy(&e->b, a, n, t + 1);
        t[n + 1] = (char)close;
        replace(e, a, n, t, n + 2, a + n + 1, 0);
        free(t);
        return;
    }
    if (close && !has) {
        int nx = byte_at(e, e->cur);
        if (nx < 0 || !is_word((unsigned char)nx)) {
            char t[2] = {(char)cp, (char)close};
            replace(e, e->cur, 0, t, 2, e->cur + 1, 0);
            return;
        }
    }
    if (has) {
        replace(e, a, c - a, u, l, a + l, 0);
        return;
    }
    replace(e, e->cur, 0, u, l, e->cur + l, 1);
}

/* Parse a list or quote marker at the start of s[0..n).  *content is where
 * the text after the marker starts.  The prefix of the next line goes to
 * next.  Returns 1 if there is a marker. */
static int list_prefix(const char *s, size_t n, char *next, size_t cap, size_t *content)
{
    size_t i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t'))
        i++;
    size_t ind = i;
    char tail[32];
    tail[0] = '\0';
    if (i + 1 < n && (s[i] == '-' || s[i] == '*' || s[i] == '+') && s[i + 1] == ' ') {
        snprintf(tail, sizeof tail, "%c ", s[i]);
        i += 2;
    } else if (i + 1 < n && s[i] == '>' && s[i + 1] == ' ') {
        snprintf(tail, sizeof tail, "> ");
        i += 2;
    } else {
        size_t d = i;
        unsigned long v = 0;
        while (d < n && s[d] >= '0' && s[d] <= '9' && d - i < 9)
            v = v * 10 + (unsigned long)(s[d++] - '0');
        if (d == i || d + 1 >= n || (s[d] != '.' && s[d] != ')') || s[d + 1] != ' ') {
            *content = ind;
            if (ind < cap) {
                memcpy(next, s, ind);
                next[ind] = '\0';
            } else {
                next[0] = '\0';
            }
            return 0;
        }
        snprintf(tail, sizeof tail, "%lu%c ", v + 1, s[d]);
        i = d + 2;
    }
    int task = i + 3 < n && s[i] == '[' && (s[i + 1] == ' ' || s[i + 1] == 'x' || s[i + 1] == 'X') &&
               s[i + 2] == ']' && s[i + 3] == ' ';
    if (task)
        i += 4;
    *content = i;
    if (ind + strlen(tail) + 5 > cap) {
        next[0] = '\0';
        return 1;
    }
    memcpy(next, s, ind);
    snprintf(next + ind, cap - ind, "%s%s", tail, task ? "[ ] " : "");
    return 1;
}

void ed_newline(ed_t *e)
{
    size_t a, c;
    char pre[128], out[140];
    size_t content = 0;
    pre[0] = '\0';
    int list = 0;
    if (!ed_sel_range(e, &a, &c)) {
        size_t l = line_of_cursor(e), st = buf_line_start(&e->b, l);
        ed_sync_states(e);
        int plain = md_state_text(e->b.bs[l]);
        ed_fetch(e, l);
        list = list_prefix(e->s, e->sn, pre, sizeof pre, &content);
        if (!plain) { /* in code and frontmatter only the indentation carries */
            size_t k = 0;
            while (k < e->sn && k + 1 < sizeof pre && (e->s[k] == ' ' || e->s[k] == '\t'))
                k++;
            memcpy(pre, e->s, k);
            pre[k] = '\0';
            list = 0;
            content = k;
        }
        size_t rel = e->cur - st;
        if (list && content == e->sn && rel == e->sn) { /* empty item: end the list */
            replace(e, st, e->sn, "", 0, st, 0);
            return;
        }
        if (rel < content) /* cursor inside the marker or indentation */
            pre[0] = '\0';
    }
    int k = snprintf(out, sizeof out, "%s%s", e->eol, pre);
    ed_insert(e, out, (size_t)k);
}

void ed_backspace(ed_t *e)
{
    size_t a, c;
    if (ed_sel_range(e, &a, &c)) {
        replace(e, a, c - a, "", 0, a, 0);
        return;
    }
    if (!e->cur)
        return;
    size_t p = prev_stop(e), n = e->cur - p;
    int prev = byte_at(e, p), next = byte_at(e, e->cur);
    if (n == 1 && ((prev == '[' && next == ']') || (prev == '(' && next == ')')))
        n = 2;
    replace(e, p, n, "", 0, p, 1);
}

void ed_delete(ed_t *e)
{
    size_t a, c;
    if (ed_sel_range(e, &a, &c)) {
        replace(e, a, c - a, "", 0, a, 0);
        return;
    }
    size_t l = line_of_cursor(e), end = buf_line_end(&e->b, l);
    size_t nx = next_stop(e);
    if (e->cur >= end && l + 1 >= e->b.nl)
        return;
    replace(e, e->cur, nx - e->cur, "", 0, e->cur, 0);
}

void ed_delete_word_left(ed_t *e)
{
    size_t a, c;
    if (ed_sel_range(e, &a, &c)) {
        replace(e, a, c - a, "", 0, a, 0);
        return;
    }
    size_t p = word_left_of(e, e->cur);
    if (p < e->cur)
        replace(e, p, e->cur - p, "", 0, p, 0);
}

/* the lines the selection covers (or the cursor's line) */
static void line_span(const ed_t *e, size_t *first, size_t *last)
{
    size_t a, c;
    if (!ed_sel_range(e, &a, &c)) {
        *first = *last = line_of_cursor(e);
        return;
    }
    *first = buf_line_of(&e->b, a);
    *last = buf_line_of(&e->b, c);
    if (*last > *first && buf_line_start(&e->b, *last) == c)
        --*last;
}

/* a change in one line that keeps the cursor and the selection */
void ed_patch(ed_t *e, size_t off, size_t ndel, const char *ins, size_t nins)
{
    if (e->readonly) {
        e->denied = 1;
        return;
    }
    size_t cur = e->cur, anc = e->anc;
#define SHIFT(x) ((x) >= off + ndel ? (x) - ndel + nins : (x) > off ? off : (x))
    size_t after = SHIFT(cur);
    if (buf_edit(&e->b, off, ndel, ins, nins, cur, after, 0) != 0) {
        e->oom = 1;
        return;
    }
    e->cur = after;
    e->anc = SHIFT(anc);
#undef SHIFT
    e->want = -1;
}

static void indent_lines(ed_t *e, size_t first, size_t last)
{
    buf_group_begin(&e->b);
    for (size_t l = last + 1; l-- > first;)
        ed_patch(e, buf_line_start(&e->b, l), 0, "\t", 1);
    buf_group_end(&e->b);
}

void ed_tab(ed_t *e)
{
    size_t first, last, a, c, content;
    char pre[128];
    if (ed_sel_range(e, &a, &c)) {
        line_span(e, &first, &last);
        indent_lines(e, first, last);
        return;
    }
    first = line_of_cursor(e);
    ed_fetch(e, first);
    if (list_prefix(e->s, e->sn, pre, sizeof pre, &content))
        indent_lines(e, first, first);
    else
        replace(e, e->cur, 0, "\t", 1, e->cur + 1, 0);
}

void ed_outdent(ed_t *e)
{
    size_t first, last;
    line_span(e, &first, &last);
    buf_group_begin(&e->b);
    for (size_t l = last + 1; l-- > first;) {
        size_t st = buf_line_start(&e->b, l), end = buf_line_end(&e->b, l), k = 0;
        if (st < end && buf_at(&e->b, st) == '\t')
            k = 1;
        else
            while (k < (size_t)e->tab && st + k < end && buf_at(&e->b, st + k) == ' ')
                k++;
        if (k)
            ed_patch(e, st, k, "", 0);
    }
    buf_group_end(&e->b);
}

int ed_task(ed_t *e)
{
    size_t content;
    char pre[128];
    ed_fetch(e, line_of_cursor(e));
    if (!list_prefix(e->s, e->sn, pre, sizeof pre, &content) || content < 4 || e->s[content - 4] != '[' || e->s[content - 2] != ']')
        return 0;
    return e->s[content - 3] == ' ' ? 1 : 2;
}

void ed_toggle_task(ed_t *e)
{
    size_t l = line_of_cursor(e), st = buf_line_start(&e->b, l), content;
    char pre[128];
    ed_fetch(e, l);
    int list = list_prefix(e->s, e->sn, pre, sizeof pre, &content);
    /* a task line ends its marker with "[?] " */
    if (list && content >= 4 && e->s[content - 4] == '[' && e->s[content - 2] == ']') {
        char v = e->s[content - 3] == ' ' ? 'x' : ' ';
        ed_patch(e, st + content - 3, 1, &v, 1);
    } else if (list && e->s[content - 2] != '>' && pre[0] != '>') {
        ed_patch(e, st + content, 0, "[ ] ", 4);
    } else {
        ed_patch(e, st + content, 0, "- [ ] ", 6);
    }
}

void ed_format(ed_t *e, const char *mark)
{
    size_t m = strlen(mark), a, c;
    if (e->readonly) {
        e->denied = 1;
        return;
    }
    if (!ed_sel_range(e, &a, &c)) {
        char t[8];
        snprintf(t, sizeof t, "%s%s", mark, mark);
        replace(e, e->cur, 0, t, 2 * m, e->cur + m, 0);
        return;
    }
    size_t n = c - a;
    int wrapped = a >= m && byte_at(e, c) == mark[0] && c + m <= buf_len(&e->b);
    for (size_t i = 0; wrapped && i < m; i++)
        wrapped = byte_at(e, a - m + i) == mark[i] && byte_at(e, c + i) == mark[i];
    if (wrapped && m == 1) /* the star of a bold run is not italics */
        wrapped = !(a >= 2 && byte_at(e, a - 2) == '*') && byte_at(e, c + 1) != '*';
    char *t = malloc(n + 2 * m);
    if (!t) {
        e->oom = 1;
        return;
    }
    if (wrapped) {
        buf_copy(&e->b, a, n, t);
        replace(e, a - m, n + 2 * m, t, n, c - m, 0);
        e->anc = a - m;
    } else {
        memcpy(t, mark, m);
        buf_copy(&e->b, a, n, t + m);
        memcpy(t + m + n, mark, m);
        replace(e, a, n, t, n + 2 * m, c + m, 0);
        e->anc = a + m;
    }
    if (!e->oom && !e->denied)
        e->sel = n > 0;
    free(t);
}

void ed_undo(ed_t *e)
{
    if (e->readonly) {
        e->denied = 1;
        return;
    }
    if (buf_undo(&e->b, &e->cur) < 0)
        e->oom = 1;
    e->sel = 0;
    e->want = -1;
}

void ed_redo(ed_t *e)
{
    if (e->readonly) {
        e->denied = 1;
        return;
    }
    if (buf_redo(&e->b, &e->cur) < 0)
        e->oom = 1;
    e->sel = 0;
    e->want = -1;
}
