/* render.c - the screen is cut into panes.  Each row of each pane is built
 * in memory, hashed and sent only when it changed.  Only printable, valid
 * text reaches the terminal: a note or a file name can never carry control
 * sequences. */
#include "render.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "layout.h"
#include "menu.h"
#include "nav.h"
#include "read.h"
#include "terminal.h"
#include "theme.h"
#include "utf8.h"
#include "util.h"

#define SEGS 3 /* a row has up to three panes; a whole row uses the first slot */

static sbuf_t L;
static uint64_t *g_hash;
static int g_rows = 0, g_force = 1, g_clear = 0;
static int g_cx = -1, g_cy = -1, g_shown = 0;
static int g_ov_top = -1, g_ov_n = -1;

void render_invalidate(int clear)
{
    g_force = 1;
    g_clear |= clear;
}

void render_free(void)
{
    sb_free(&L);
    free(g_hash);
    g_hash = NULL;
    g_rows = 0;
}

static void sgr(const app_t *a, int slot, int hl) { sb_str(&L, theme_sgr(a->theme, a->color_mode, slot, hl)); }

static void put_bad(const app_t *a, int cells)
{
    for (int i = 0; i < cells; i++)
        sb_str(&L, a->utf8 ? "\xef\xbf\xbd" : "?");
}

/* text from outside, at most max cells; returns the cells used */
static int put_safe_n(const app_t *a, const char *s, size_t n, int max)
{
    size_t i = 0;
    int col = 0;
    while (i < n) {
        int cells, pr;
        size_t l = utf8_cluster((const unsigned char *)s + i, n - i, &cells, &pr);
        if (col + cells > max)
            break;
        if (pr && (a->utf8 || (l == 1 && (unsigned char)s[i] < 0x80)))
            sb_put(&L, s + i, l);
        else
            put_bad(a, cells);
        col += cells;
        i += l;
    }
    return col;
}

static int put_safe(const app_t *a, const char *s, int max) { return put_safe_n(a, s, strlen(s), max); }

static int cells_of(const char *s)
{
    size_t n = strlen(s), i = 0;
    int col = 0;
    while (i < n) {
        int cells, pr;
        i += utf8_cluster((const unsigned char *)s + i, n - i, &cells, &pr);
        col += cells;
    }
    return col;
}

static void spaces(int n)
{
    for (int i = 0; i < n; i++)
        sb_put(&L, " ", 1);
}

enum { X_BOLD = 1, X_ITALIC = 2, X_STRIKE = 4, X_UNDER = 8 };

/* the colour of a glyph drawn in place of markup, by its first bytes */
static int glyph_slot(const char *g)
{
    const unsigned char *u = (const unsigned char *)g;
    if (u[0] == 0xe2) {
        if (u[1] == 0x80 && u[2] == 0xa2) /* bullet */
            return C_KEY;
        if (u[1] == 0x98 && u[2] == 0x90) /* open task */
            return C_NUM;
        if (u[1] == 0x98 && u[2] == 0x91) /* done task */
            return C_GOOD;
        if (u[1] == 0x96 && u[2] == 0xb8) /* embed */
            return C_KEY;
        if (u[1] == 0x94 || u[1] == 0x95) /* box drawing */
            return C_BORDER;
        return C_DIM;
    }
    switch (u[0]) {
    case '*':
    case '>': return C_KEY;
    case '[':
    case ']':
    case 'x': return C_NUM;
    case '-':
    case '+':
    case '|': return C_BORDER;
    default: return C_DIM;
    }
}

/* each heading level has its own colour */
static const int HEADING[7] = {C_KEY, C_KEY, C_ESC, C_STR, C_NUM, C_BOOL, C_NULL};

/* what a byte looks like: a colour slot and text attributes; g is the text
 * drawn, for glyphs */
static void style_of(unsigned at, int heading, const char *g, int *slot, int *x)
{
    int s = C_TEXT, e = 0;
    if (at & MD_GLYPH) {
        *slot = glyph_slot(g);
        *x = 0;
        return;
    }
    if ((at & MD_LINK) && (at & MD_COMMENT) && !(at & MD_MARK)) { /* leads nowhere */
        s = C_DIM;
        e |= X_UNDER;
    } else if (at & MD_MARK)
        s = C_DIM;
    else if (at & MD_COMMENT)
        s = C_DIM;
    else if (at & MD_CODE)
        s = C_STR;
    else if (at & MD_CALLOUT) {
        s = C_NUM;
        e |= X_BOLD;
    } else if (at & (MD_LINK | MD_URL)) {
        s = C_KEY;
        e |= X_UNDER;
    } else if (at & MD_TAG)
        s = C_ESC;
    else if (at & MD_HEADING) {
        s = HEADING[heading >= 0 && heading <= 6 ? heading : 0];
        e |= X_BOLD;
        if (heading == 1)
            e |= X_UNDER;
    } else if (at & MD_DONE) {
        s = C_DIM;
        e |= X_STRIKE;
    } else if (at & MD_QUOTE) {
        s = C_INFO;
        e |= X_ITALIC;
    } else if (at & MD_BOLD)
        s = C_TITLE;
    if ((at & MD_HIGHLIGHT) && !(at & MD_MARK))
        s = C_MATCH;
    if (!(at & MD_MARK)) {
        if (at & MD_BOLD)
            e |= X_BOLD;
        if (at & MD_ITALIC)
            e |= X_ITALIC;
        if (at & MD_STRIKE)
            e |= X_STRIKE;
    }
    *slot = s;
    *x = e;
}

static void set_style(const app_t *a, int slot, int x, int sel)
{
    sgr(a, sel ? C_TEXT : slot, sel);
    if (x & X_BOLD)
        sb_str(&L, "\x1b[1m");
    if (x & X_ITALIC)
        sb_str(&L, "\x1b[3m");
    if (x & X_STRIKE)
        sb_str(&L, "\x1b[9m");
    if (x & X_UNDER)
        sb_str(&L, "\x1b[4m");
}

static int build_text_row(app_t *a, size_t line_off, size_t from, size_t to)
{
    ed_t *e = &a->doc->ed;
    const view_t *v = &e->v;
    size_t sa = 0, sc = 0;
    int has = ed_sel_range(e, &sa, &sc), cs = -1, cx = -1, csel = -1, col = 0;
    for (size_t i = from; i < to;) {
        int cells, pr;
        size_t l = layout_step(v->t, v->n, i, col, e->tab, &cells, &pr);
        if (col + cells > e->width)
            break;
        size_t at = line_off + v->map[i];
        int sel = has && at >= sa && at < sc, slot, x;
        style_of(v->a[i], e->ml.heading, v->t + i, &slot, &x);
        if (find_at(a, at)) {
            slot = C_MATCH;
            x = 0;
        }
        if (slot != cs || x != cx || sel != csel) {
            set_style(a, slot, x, sel);
            cs = slot;
            cx = x;
            csel = sel;
        }
        if (v->t[i] == '\t') {
            spaces(cells);
        } else if (pr && (a->utf8 || (l == 1 && (unsigned char)v->t[i] < 0x80))) {
            sb_put(&L, v->t + i, l);
        } else {
            put_bad(a, cells);
        }
        col += cells;
        i += l;
    }
    sb_str(&L, "\x1b[0m");
    return col;
}

/* reading mode: one finished row */
static int build_read_row(app_t *a, size_t k)
{
    const read_t *r = &a->read;
    const rrow_t *w = &r->rows[k];
    const char *t = r->t + w->off;
    const rlink_t *lnk = r->sel >= 0 && (size_t)r->sel < r->nlinks && r->links[r->sel].row == k ? &r->links[r->sel] : NULL;
    int cs = -1, cx = -1, csel = -1, col = 0;
    for (size_t i = 0; i < w->n;) {
        int cells, pr, slot, x;
        size_t l = layout_step(t, w->n, i, col, r->tab, &cells, &pr);
        if (col + cells > r->width)
            break;
        size_t at = w->off + i;
        int sel = lnk && at >= lnk->a && at < lnk->b;
        style_of(r->at[at], w->heading, t + i, &slot, &x);
        if (slot != cs || x != cx || sel != csel) {
            set_style(a, slot, x, sel);
            cs = slot;
            cx = x;
            csel = sel;
        }
        if (t[i] == '\t')
            spaces(cells);
        else if (pr && (a->utf8 || (l == 1 && (unsigned char)t[i] < 0x80)))
            sb_put(&L, t + i, l);
        else
            put_bad(a, cells);
        col += cells;
        i += l;
    }
    sb_str(&L, "\x1b[0m");
    return col;
}

/* The title and status rows are bars: drawn on the cursor-line background
 * from edge to edge, one piece at a time. */
typedef struct {
    app_t *a;
    int    col;
} bar_t;

static int bar_end(const bar_t *b, int to) { return to > b->a->cols ? b->a->cols : to; }

static void bar_put(bar_t *b, int slot, const char *s, size_t n, int to)
{
    to = bar_end(b, to);
    if (to <= b->col || !n)
        return;
    sgr(b->a, slot, 1);
    b->col += put_safe_n(b->a, s, n, to - b->col);
}

static void bar_str(bar_t *b, int slot, const char *s, int to) { bar_put(b, slot, s, strlen(s), to); }

static void bar_fill(bar_t *b, int to)
{
    to = bar_end(b, to);
    if (to <= b->col)
        return;
    sgr(b->a, C_TEXT, 1);
    spaces(to - b->col);
    b->col = to;
}

/* a label in reverse colours; without colours it is bold */
static void bar_chip(bar_t *b, int slot, const char *s)
{
    int w = cells_of(s);
    if (b->col + w > b->a->cols)
        return;
    sgr(b->a, slot, 0);
    sb_str(&L, b->a->color_mode == CM_NONE ? "\x1b[1m" : "\x1b[1;7m");
    b->col += put_safe(b->a, s, w);
}

static void bar_done(bar_t *b)
{
    bar_fill(b, b->a->cols);
    sb_str(&L, "\x1b[0m");
}

static void build_title(app_t *a)
{
    const doc_t *d = a->doc;
    bar_t b = {a, 0};
    const char *rel = nav_rel(a, d);
    const char *path = a->read.guide ? "Help" : rel ? rel : d->path;
    int split = a->lw && a->tw, links = a->rw && a->tw;
    int rstart = links ? a->cols - a->rw : a->cols;
    char info[64] = "";
    int islot = C_DIM;
    if (a->v && a->v->scanning) {
        snprintf(info, sizeof info, "indexing %u", a->v->ix.live);
        islot = C_INFO;
    } else if (d->ed.readonly) {
        snprintf(info, sizeof info, "read-only");
        islot = C_ALERT;
    } else if (!links && !a->read.guide) {
        snprintf(info, sizeof info, "Esc menu");
    }
    const char *bar = a->utf8 ? "\xe2\x94\x82" : "|";
    bar_fill(&b, 1);
    if (split) { /* the name of the list above the list */
        int on = a->pn.focus == FOCUS_LEFT;
        bar_str(&b, C_KEY, on ? (a->utf8 ? "\xe2\x96\xb8 " : "> ") : (a->utf8 ? "\xe2\x97\x86 " : "* "), a->lw - 1);
        bar_str(&b, on ? C_TITLE : C_DIM, "Notes", a->lw - 1);
        bar_fill(&b, a->lw - 1);
        bar_str(&b, C_BORDER, bar, a->lw);
        bar_fill(&b, a->lw + 1);
    } else {
        bar_str(&b, C_KEY, a->utf8 ? "\xe2\x97\x86 " : "* ", rstart);
    }
    /* the note above the note; the information at its right end */
    int iw = cells_of(info), end = rstart - 1;
    int pend = iw && end - iw - 2 > b.col + 8 ? end - iw - 2 : end;
    if (pend == end)
        iw = 0;
    if (!a->read.guide && doc_dirty(d))
        bar_str(&b, C_NUM, a->utf8 ? "\xe2\x97\x8f " : "* ", pend);
    bar_str(&b, a->pn.focus == FOCUS_TEXT || !split ? C_TITLE : C_DIM, path, pend);
    if (iw) {
        bar_fill(&b, end - iw);
        bar_str(&b, islot, info, end);
    }
    if (links) { /* and the links above the links */
        int on = a->pn.focus == FOCUS_RIGHT;
        bar_fill(&b, rstart);
        bar_str(&b, C_BORDER, bar, a->cols);
        bar_fill(&b, b.col + 1);
        if (on)
            bar_str(&b, C_KEY, a->utf8 ? "\xe2\x96\xb8 " : "> ", a->cols);
        bar_str(&b, on ? C_TITLE : C_DIM, "Links", a->cols);
    }
    bar_done(&b);
}

/* the mode at the left end of the status bar */
static const char *status_chip(const app_t *a, int *slot)
{
    if (a->menu.on && !a->find.on)
        return *slot = C_NULL, " MENU ";
    if (a->read.guide)
        return *slot = C_NUM, " HELP ";
    if (a->find.on)
        return *slot = C_ESC, a->find.rep ? " REPLACE " : " FIND ";
    if (a->lv.mode != LV_OFF || a->sw.mode != SW_OFF || a->pn.focus != FOCUS_TEXT)
        return *slot = C_NULL, " LIST ";
    if (a->read.on)
        return *slot = C_GOOD, " READ ";
    if (!a->doc->ed.preview)
        return *slot = C_BOOL, " SOURCE ";
    return *slot = C_KEY, " EDIT ";
}

/* cells before the message: the chip and a space, if there is room */
static int status_lead(const app_t *a)
{
    int slot;
    return a->cols >= 40 ? cells_of(status_chip(a, &slot)) + 1 : 1;
}

/* the fields of Ctrl-F and Ctrl-R; *cx is where the cursor goes */
static void find_fields(app_t *a, bar_t *b, int *cx)
{
    const find_t *f = &a->find;
    int lim = a->cols - 1 - (f->qn ? 16 : 0); /* room for the count */
    bar_str(b, f->in_rep ? C_DIM : C_TEXT, "Find: ", lim);
    bar_put(b, f->qn && !f->nm ? C_ALERT : C_TITLE, f->q, f->qn, lim);
    if (!f->in_rep)
        *cx = b->col;
    if (f->rep) {
        bar_fill(b, b->col + 2);
        bar_str(b, f->in_rep ? C_TEXT : C_DIM, "Replace: ", lim);
        bar_put(b, C_TITLE, f->r, f->rn, lim);
        if (f->in_rep)
            *cx = b->col;
    }
}

static void build_find_status(app_t *a)
{
    const find_t *f = &a->find;
    bar_t b = {a, 0};
    int lead = status_lead(a), cx = 0;
    if (lead > 1)
        bar_chip(&b, C_ESC, f->rep ? " REPLACE " : " FIND ");
    bar_fill(&b, lead);
    find_fields(a, &b, &cx);
    char right[96] = "";
    if (f->rep && f->in_rep)
        snprintf(right, sizeof right, "Enter replaces, Ctrl-A all, Tab find  %zu / %zu", f->nm ? f->idx + 1 : 0, f->nm);
    else if (f->rep)
        snprintf(right, sizeof right, "Tab replace  %zu / %zu", f->nm ? f->idx + 1 : 0, f->nm);
    else if (f->qn)
        snprintf(right, sizeof right, "%zu / %zu", f->nm ? f->idx + 1 : 0, f->nm);
    int rw = cells_of(right);
    if (rw && a->cols - 1 - rw < b.col + 2) { /* the count alone, then */
        const char *c = strstr(right, "  ");
        while (c && strstr(c + 2, "  "))
            c = strstr(c + 2, "  ");
        if (c)
            memmove(right, c + 2, strlen(c + 2) + 1);
        rw = cells_of(right);
    }
    if (rw && a->cols - 1 - rw >= b.col + 2) {
        bar_fill(&b, a->cols - 1 - rw);
        bar_str(&b, C_DIM, right, a->cols - 1);
    }
    bar_done(&b);
}

static void build_status(app_t *a, size_t line, int col)
{
    doc_t *d = a->doc;
    char left[PATH_MAX + 420], right[80];
    int slot = C_DIM;
    long words = doc_words(d);
    if (words >= 0)
        snprintf(right, sizeof right, "line %zu:%d %s %ld words", line + 1, col + 1, a->utf8 ? "\xe2\x94\x82" : "|", words);
    else
        snprintf(right, sizeof right, "line %zu:%d", line + 1, col + 1);

    if (a->find.on) {
        build_find_status(a);
        return;
    } else if (a->confirm[0]) {
        if (a->confirm_kind == ASK_OPEN)
            snprintf(left, sizeof left, "Open externally: %.*s ? y/n", PATH_MAX, a->confirm);
        else
            snprintf(left, sizeof left, "%s", a->confirm);
        slot = C_ALERT;
    } else if (a->msg[0] && a->msg_alert) {
        snprintf(left, sizeof left, "%s", a->msg);
        slot = C_ALERT;
    } else if (d->conflict == CONFLICT_CHANGED && !a->conflict_hidden) {
        snprintf(left, sizeof left, "File changed on disk: r reload, k keep mine, c save a copy, d diff, Esc menu");
        slot = C_ALERT;
    } else if (d->conflict == CONFLICT_GONE && !a->conflict_hidden) {
        snprintf(left, sizeof left, "File deleted on disk: s recreate, Esc menu");
        slot = C_ALERT;
    } else if (a->msg[0]) {
        snprintf(left, sizeof left, "%s", a->msg);
        slot = C_GOOD;
    } else if (d->conflict) {
        snprintf(left, sizeof left, "conflict: not saving, Ctrl-S shows the choices");
        slot = C_ALERT;
    } else if (d->save_err) {
        snprintf(left, sizeof left, "saving failed, retrying");
        slot = C_ALERT;
    } else if (d->job_on) {
        snprintf(left, sizeof left, "saving");
    } else if (a->read.guide) {
        snprintf(left, sizeof left, "help: arrows scroll, q closes, Esc menu");
        if (a->read.nrows)
            snprintf(right, sizeof right, "%zu %%", a->read.top + (size_t)app_text_rows(a) >= a->read.nrows ? 100 : (a->read.top + (size_t)app_text_rows(a)) * 100 / a->read.nrows);
    } else if (a->read.on) {
        snprintf(left, sizeof left, "reading: Tab selects a link, Enter follows, Alt-e edits");
        if (a->read.nrows)
            snprintf(right, sizeof right, "%zu %%", a->read.top + (size_t)app_text_rows(a) >= a->read.nrows ? 100 : (a->read.top + (size_t)app_text_rows(a)) * 100 / a->read.nrows);
    } else if (doc_dirty(d)) {
        snprintf(left, sizeof left, "unsaved");
        slot = C_NUM;
    } else if (!d->disk.exists) {
        snprintf(left, sizeof left, "new note");
        slot = C_KEY;
    } else {
        snprintf(left, sizeof left, "saved");
        slot = C_GOOD;
    }
    bar_t b = {a, 0};
    int lead = status_lead(a);
    if (lead > 1) {
        int cs;
        const char *chip = status_chip(a, &cs);
        bar_chip(&b, cs, chip);
    }
    bar_fill(&b, lead);
    /* the right end wins: the position is always seen */
    int rw = cells_of(right), room = a->cols - 1 - rw;
    bar_str(&b, slot, left, rw ? room - 2 : a->cols - 1);
    if (rw && room > b.col) {
        bar_fill(&b, room);
        bar_str(&b, C_DIM, right, a->cols - 1);
    }
    bar_done(&b);
}

/* A line between the header or footer and the panes, joined to the lines
 * between the panes.  The one under the text carries the program's name. */
static void build_divider(app_t *a, int top)
{
    const char *h = a->utf8 ? "\xe2\x94\x80" : "-";
    const char *join = a->utf8 ? (top ? "\xe2\x94\xac" : "\xe2\x94\xb4") : "+";
    static const char TAG[] = " dcnotes ";
    int panes = a->lv.mode == LV_OFF && a->tw; /* a list on the whole window has no panes */
    int lcol = panes && a->lw ? a->lw - 1 : -1, rcol = panes && a->rw ? a->cols - a->rw : -1;
    int tl = (int)sizeof TAG - 1 + 2;
    int tag = -1;
    if (!top && a->tw >= 24) /* at the right end of the text pane */
        tag = (rcol >= 0 ? rcol : a->cols) - tl - 2;
    sgr(a, C_BORDER, 0);
    for (int c = 0; c < a->cols; c++) {
        if (c == tag) {
            sb_str(&L, a->utf8 ? "\xe2\x94\xa4" : "[");
            sgr(a, C_KEY, 0);
            sb_str(&L, TAG);
            sgr(a, C_BORDER, 0);
            sb_str(&L, a->utf8 ? "\xe2\x94\x9c" : "]");
            c += tl - 1;
        } else {
            sb_str(&L, c == lcol || c == rcol ? join : h);
        }
    }
    sb_str(&L, "\x1b[0m");
}

/* ---- panels ----------------------------------------------------------- */

static void build_panel_row(app_t *a, const plist_t *l, int row, int w, int focused, int left)
{
    size_t i = l->top + (size_t)row;
    int inner = w - 1, border = focused ? C_KEY : C_BORDER;
    if (!left) {
        sgr(a, border, 0);
        sb_str(&L, a->utf8 ? "\xe2\x94\x82" : "|");
    }
    int col = 0;
    if (i < l->n) {
        const pitem_t *it = &l->v[i];
        int hl = focused && i == l->sel, slot = C_TEXT, islot = C_DIM, bold = 0;
        const char *icon = NULL;
        switch (it->kind) {
        case P_DIR:
            slot = islot = C_NUM;
            icon = it->open ? (a->utf8 ? "\xe2\x96\xbe " : "v ") : (a->utf8 ? "\xe2\x96\xb8 " : "> ");
            break;
        case P_NOTE: icon = a->utf8 ? "\xc2\xb7 " : "- "; break;
        case P_HEAD: slot = C_TITLE; break;
        case P_BACK_NOTE: slot = C_KEY; break;
        case P_BACK_LINE: slot = C_DIM; break;
        case P_OUT: slot = C_KEY; break;
        case P_OUT_BROKEN: slot = C_ALERT; break;
        default: break;
        }
        if (left && it->kind == P_NOTE && a->v) { /* the open note */
            const char *rel = nav_rel(a, a->doc);
            if (rel && it->note != IDX_NONE && !strcmp(rel, idx_path(&a->v->ix, &a->v->ix.notes[it->note]))) {
                slot = islot = C_GOOD;
                bold = 1;
                icon = a->utf8 ? "\xe2\x80\xa2 " : "* ";
            }
        }
        sgr(a, C_TEXT, hl);
        spaces(1);
        col = 1;
        int ind = it->depth * 2;
        if (col + ind < inner) {
            spaces(ind);
            col += ind;
        }
        if (icon && col + 2 < inner) {
            sgr(a, islot, hl);
            sb_str(&L, icon);
            col += 2;
        }
        sgr(a, slot, hl);
        if (bold)
            sb_str(&L, "\x1b[1m");
        col += put_safe_n(a, l->text.p ? l->text.p + it->text : "", it->len, inner - col > 0 ? inner - col : 0);
        if (hl) {
            spaces(inner - col);
            col = inner;
        }
    }
    sb_str(&L, "\x1b[0m");
    spaces(inner - col);
    if (left) {
        sgr(a, border, 0);
        sb_str(&L, a->utf8 ? "\xe2\x94\x82" : "|");
        sb_str(&L, "\x1b[0m");
    }
}

/* ---- overlays --------------------------------------------------------- */

/* the label of a name; *name is the length of the part before the path */
static void item_label(const app_t *a, const sw_item_t *it, char *out, size_t cap, size_t *name)
{
    const index_t *ix = &a->v->ix;
    const note_t *N = &ix->notes[it->note];
    const char *p = idx_path(ix, N);
    int pn = (int)N->path_len;
    if (pn >= 3 && !strcasecmp(p + pn - 3, ".md"))
        pn -= 3;
    if (it->alias >= 0) {
        const uint32_t *al = &N->aliases[(size_t)it->alias * 3];
        snprintf(out, cap, "%.*s  (%.*s)", (int)al[1], ix->str + al[0], pn, p);
        *name = al[1];
    } else {
        snprintf(out, cap, "%.*s", pn, p);
        *name = strlen(out);
    }
    if (*name > strlen(out))
        *name = strlen(out);
}

static void build_item_row(app_t *a, const sw_item_t *it, int hl)
{
    char label[PATH_MAX + 1100];
    size_t name;
    item_label(a, it, label, sizeof label, &name);
    sgr(a, C_TEXT, hl);
    sb_put(&L, " ", 1);
    int c = 1 + put_safe_n(a, label, name, a->cols - 2);
    if (label[name]) { /* the path of an alias */
        sgr(a, C_DIM, hl);
        c += put_safe(a, label + name, a->cols - 1 - c);
    }
    if (hl)
        spaces(a->cols - c);
    sb_str(&L, "\x1b[0m");
}

static const char *sw_label(int mode)
{
    return mode == SW_NEW ? " New note: " : mode == SW_RENAME ? " Rename: " : " Open: ";
}

static const char *lv_title(int mode)
{
    switch (mode) {
    case LV_SEARCH: return " Search vault: ";
    case LV_TAGS: return " Tags: ";
    case LV_ORPHANS: return " Orphans: ";
    case LV_BROKEN: return " Broken links: ";
    case LV_TASKS: return " Tasks ";
    case LV_OUTLINE: return " Outline: ";
    case LV_NEIGHBOURS: return " Neighbours: ";
    case LV_PALETTE: return " Command: ";
    case LV_MENTIONS: return " Unlinked mentions ";
    case LV_TEMPLATES: return " Template: ";
    case LV_DIFF: return " Differences ";
    case LV_UNSAVED: return " Unsaved ";
    case LV_REPORT: return " Rename ";
    case LV_THEMES: return " Theme: ";
    default: return " ";
    }
}

/* text with the words of a search marked */
static int put_marked(app_t *a, const lv_t *l, const char *s, size_t n, int slot, int hl, int max)
{
    unsigned char mark[512] = {0};
    if (n > sizeof mark)
        n = sizeof mark;
    for (int k = 0; k < l->nt; k++) {
        const term_t *T = &l->t[k];
        if ((T->kind != T_TEXT && T->kind != T_LINE) || !T->n)
            continue;
        size_t p = 0, x, y;
        while (p < n && utf8_find(s, n, p, T->q, T->n, &x, &y) && y > x) {
            memset(mark + x, 1, (y < n ? y : n) - x);
            p = y;
        }
    }
    int col = 0;
    for (size_t i = 0; i < n;) {
        size_t j = i;
        while (j < n && mark[j] == mark[i])
            j++;
        sgr(a, mark[i] ? C_MATCH : slot, hl);
        int c = put_safe_n(a, s + i, j - i, max - col);
        col += c;
        if (col >= max)
            break;
        i = j;
    }
    sgr(a, slot, hl);
    return col;
}

static void build_list_row(app_t *a, int k)
{
    const lv_t *l = &a->lv;
    if (k == 0) {
        const char *title = lv_title(l->mode);
        char right[48] = "";
        if (l->running)
            snprintf(right, sizeof right, "searching… %zu", l->nvis);
        else if (l->nvis || l->qn)
            snprintf(right, sizeof right, "%zu", l->nvis);
        int rw = cells_of(right);
        bar_t b = {a, 0};
        bar_str(&b, C_TITLE, title, a->cols);
        bar_put(&b, C_TEXT, l->q, l->qn, a->cols - rw - 2);
        if (rw) {
            bar_fill(&b, a->cols - rw - 1);
            bar_str(&b, C_DIM, right, a->cols - 1);
        }
        bar_done(&b);
        return;
    }
    size_t i = l->top + (size_t)k - 1;
    if (i >= l->nvis)
        return;
    const pitem_t *it = &l->all.v[l->vis[i]];
    int hl = i == l->sel, slot = C_TEXT;
    switch (it->kind) {
    case P_BACK_NOTE: slot = C_KEY; break;
    case P_BACK_LINE: slot = C_DIM; break;
    case P_OUT_BROKEN: slot = C_ALERT; break;
    case P_TAG: slot = C_ESC; break;
    case P_HEAD: slot = C_TITLE; break;
    case P_DIFF_DISK: slot = C_ALERT; break;
    case P_DIFF_MINE: slot = C_GOOD; break;
    default: break;
    }
    sgr(a, slot, hl);
    spaces(1);
    int col = 1, ind = it->depth * 2, max = a->cols - 1;
    if (col + ind < a->cols) {
        spaces(ind);
        col += ind;
    }
    const char *s = l->all.text.p ? l->all.text.p + it->text : "";
    size_t n = it->len;
    if (it->kind == P_CMD) { /* the name, then the key in dim */
        size_t nk = 0;
        while (nk + 2 < n && memcmp(s + nk, "  (", 3))
            nk++;
        if (nk + 2 >= n)
            nk = n;
        col += put_safe_n(a, s, nk, max - col);
        sgr(a, C_DIM, hl);
        col += put_safe_n(a, s + nk, n - nk, max - col);
    } else if (it->kind == P_BACK_LINE && (l->mode == LV_SEARCH || l->mode == LV_MENTIONS) && l->nt) {
        col += put_marked(a, l, s, n, slot, hl, max - col);
    } else {
        col += put_safe_n(a, s, n, max - col);
    }
    if (hl)
        spaces(a->cols - col);
    sb_str(&L, "\x1b[0m");
}

/* which screen rows the overlay takes, if any */
static void overlay_rows(app_t *a, int *top, int *n)
{
    *top = 0;
    *n = 0;
    int tr = app_text_rows(a);
    if (a->lv.mode != LV_OFF && a->sw.mode == SW_OFF) {
        *top = app_text_top(a);
        *n = tr;
    } else if (a->sw.mode != SW_OFF) {
        *top = app_text_top(a);
        *n = 1 + a->sw.n;
        if (a->sw.mode != SW_OPEN)
            *n = 1;
        if (*n > tr)
            *n = tr;
    } else if (a->comp.on && !a->pn.focus) {
        *n = a->comp.n < tr ? a->comp.n : tr;
        int row = ed_cursor_row(&a->doc->ed, tr);
        /* below the cursor if there is room, otherwise above it */
        if (row >= 0 && row + 1 + *n <= tr)
            *top = app_text_top(a) + row + 1;
        else
            *top = row >= *n ? app_text_top(a) + row - *n : app_text_top(a);
    }
}

static void build_overlay_row(app_t *a, int k)
{
    if (a->lv.mode != LV_OFF && a->sw.mode == SW_OFF) {
        build_list_row(a, k);
    } else if (a->sw.mode != SW_OFF) {
        if (k == 0) {
            bar_t b = {a, 0};
            bar_str(&b, C_TITLE, sw_label(a->sw.mode), a->cols);
            bar_put(&b, C_TEXT, a->sw.q, a->sw.qn, a->cols - 1);
            bar_done(&b);
        } else if (k - 1 < a->sw.n) {
            build_item_row(a, &a->sw.it[k - 1], k - 1 == a->sw.sel);
        }
    } else if (k < a->comp.n) {
        build_item_row(a, &a->comp.it[k], k == a->comp.sel);
    }
}

/* ---- the Esc menu ----------------------------------------------------- */

static struct { int x, y, w, h; uint64_t hash; } g_box; /* on the screen now; h = 0: none */

static void rule(const app_t *a, int n)
{
    for (int i = 0; i < n; i++)
        sb_str(&L, a->utf8 ? "\xe2\x94\x80" : "-");
}

/* a border with a text in it, w cells */
static void menu_edge(app_t *a, int w, const char *l, const char *r, int slot, const char *text)
{
    int n = (int)strlen(text);
    if (n > w - 6)
        n = w > 6 ? w - 6 : 0;
    sgr(a, C_KEY, 0);
    sb_str(&L, a->utf8 ? l : "+");
    rule(a, 1);
    sgr(a, slot, 0);
    sb_put(&L, " ", 1);
    put_safe_n(a, text, (size_t)n, n);
    sb_put(&L, " ", 1);
    sgr(a, C_KEY, 0);
    rule(a, w - n - 5);
    sb_str(&L, a->utf8 ? r : "+");
}

static void menu_item(app_t *a, int i, int w, const char *right)
{
    const mitem_t *it = &a->menu.it[i];
    int hl = i == a->menu.sel, in = w - 2;
    sgr(a, C_KEY, 0);
    if (!it->label) {
        sb_str(&L, a->utf8 ? "\xe2\x94\x9c" : "+");
        rule(a, in);
        sb_str(&L, a->utf8 ? "\xe2\x94\xa4" : "+");
        return;
    }
    sb_str(&L, a->utf8 ? "\xe2\x94\x82" : "|");
    sgr(a, C_KEY, hl);
    sb_str(&L, !hl ? "   " : a->utf8 ? " \xe2\x96\xb8 " : " > ");
    sgr(a, hl ? C_TITLE : C_TEXT, hl);
    int kn = (int)strlen(it->name), col = 3 + put_safe(a, it->label, in - 3);
    if (in - 1 - kn > col) {
        spaces(in - 1 - kn - col);
        sgr(a, C_DIM, hl);
        sb_str(&L, it->name);
        col = in - 1;
    }
    spaces(in - col);
    sgr(a, C_KEY, 0);
    sb_str(&L, right);
}

/* over the panes; sent again when anything under it was */
static void draw_menu(app_t *a, int *hidden, int *changed)
{
    const menu_t *m = &a->menu;
    L.len = 0;
    for (int k = 0; k < g_box.h; k++) {
        char pos[32];
        snprintf(pos, sizeof pos, "\x1b[%d;%dH", g_box.y + k + 1, g_box.x + 1);
        sb_str(&L, pos);
        if (k == 0) {
            menu_edge(a, g_box.w, "\xe2\x94\x8c", "\xe2\x94\x90", C_TITLE, m->title);
        } else if (k == g_box.h - 1) {
            menu_edge(a, g_box.w, "\xe2\x94\x94", "\xe2\x94\x98", C_DIM, "Enter does it, Esc goes back");
        } else {
            const char *right = a->utf8 ? "\xe2\x94\x82" : "|"; /* or that there is more */
            if (k == 1 && m->top > 0)
                right = a->utf8 ? "\xe2\x96\xb4" : "^";
            else if (k == g_box.h - 2 && m->top + g_box.h - 2 < m->n)
                right = a->utf8 ? "\xe2\x96\xbe" : "v";
            menu_item(a, m->top + k - 1, g_box.w, right);
        }
    }
    sb_str(&L, "\x1b[0m");
    uint64_t h = save_hash(SAVE_HASH_INIT, L.p ? L.p : "", L.len);
    if (!*changed && h == g_box.hash)
        return;
    g_box.hash = h;
    if (!*hidden)
        ob_str("\x1b[?25l");
    *hidden = *changed = 1;
    ob_write(L.p ? L.p : "", L.len);
}

/* ---- drawing ---------------------------------------------------------- */

/* with last set, the rest of the terminal row is erased first */
static void send_row(int y, int x, int last)
{
    char pos[32];
    int k = snprintf(pos, sizeof pos, "\x1b[%d;%dH", y + 1, x + 1);
    ob_write(pos, (size_t)k);
    /* Erase first: with autowrap off the cursor stays on the last column
     * after a full row, and erasing then would remove the last character. */
    if (last)
        ob_str("\x1b[K");
    ob_write(L.p ? L.p : "", L.len);
}

static void flush_seg(int y, int seg, int x, int last, int *hidden, int *changed)
{
    uint64_t h = save_hash(SAVE_HASH_INIT, L.p ? L.p : "", L.len) ^ (uint64_t)x;
    if (g_force || h != g_hash[y * SEGS + seg]) {
        if (!*hidden) {
            ob_str("\x1b[?25l");
            *hidden = 1;
        }
        g_hash[y * SEGS + seg] = h;
        send_row(y, x, last);
        *changed = 1;
    }
}

void render_frame(app_t *a)
{
    if (a->rows != g_rows) {
        uint64_t *h = realloc(g_hash, (size_t)a->rows * SEGS * sizeof *h);
        if (!h)
            return;
        g_hash = h;
        g_rows = a->rows;
        g_force = 1;
    }
    ed_t *e = &a->doc->ed;
    int ov_top, ov_n;
    overlay_rows(a, &ov_top, &ov_n);
    if (ov_top != g_ov_top || ov_n != g_ov_n) {
        for (int y = g_ov_top; g_ov_n > 0 && y < g_ov_top + g_ov_n && y < a->rows; y++) {
            char pos[32];
            int k = snprintf(pos, sizeof pos, "\x1b[%d;1H\x1b[0m\x1b[K", y + 1);
            ob_write(pos, (size_t)k);
        }
        g_force = 1;
        g_ov_top = ov_top;
        g_ov_n = ov_n;
    }
    int bx = 0, by = 0, bw = 0, bh = 0;
    menu_box(a, &bx, &by, &bw, &bh);
    if (bx != g_box.x || by != g_box.y || bw != g_box.w || bh != g_box.h) {
        for (int y = g_box.y; y < g_box.y + g_box.h && y < a->rows; y++) {
            char pos[32];
            int k = snprintf(pos, sizeof pos, "\x1b[%d;1H\x1b[0m\x1b[K", y + 1);
            ob_write(pos, (size_t)k);
        }
        if (g_box.h)
            g_force = 1;
        g_box.x = bx;
        g_box.y = by;
        g_box.w = bw;
        g_box.h = bh;
        g_box.hash = 0;
    }
    if (g_clear) {
        ob_str("\x1b[0m\x1b[2J");
        g_clear = 0;
        g_force = 1;
    }
    size_t cl, cr;
    int cc, cy = -1, hidden = 0, changed = 0;
    ed_pos(e, &cl, &cr, &cc);

    if (a->read.on)
        read_sync(a);
    size_t l = e->top, r = e->top_row;
    int have = 0, framed = a->rows > 3;
    int text_last = a->rw == 0;
    for (int y = 0; y < a->rows; y++) {
        if (framed && (y == 0 || y == a->rows - 1)) {
            L.len = 0;
            if (y == 0)
                build_title(a);
            else
                build_status(a, cl, cc);
            flush_seg(y, 0, 0, 1, &hidden, &changed);
            continue;
        }
        if (app_divided(a) && (y == 1 || y == a->rows - 2)) {
            L.len = 0;
            build_divider(a, y == 1);
            flush_seg(y, 0, 0, 1, &hidden, &changed);
            continue;
        }
        /* the text moves on under an overlay too */
        int on_doc = 0;
        for (; !a->read.on;) {
            if (l >= e->b.nl)
                break;
            if (!have) {
                ed_view(e, l);
                have = 1;
            }
            if (r < e->wr.n) {
                on_doc = 1;
                break;
            }
            l++;
            r = 0;
            have = 0;
        }
        int text_y = y - app_text_top(a);
        if (y >= ov_top && y < ov_top + ov_n && ov_n) {
            L.len = 0;
            build_overlay_row(a, y - ov_top);
            flush_seg(y, 0, 0, 1, &hidden, &changed);
            if (on_doc) {
                if (l == cl && r == cr)
                    cy = -2; /* covered */
                r++;
            }
            continue;
        }
        if (a->lw) {
            L.len = 0;
            build_panel_row(a, &a->pn.tree, text_y, a->lw, a->pn.focus == FOCUS_LEFT, 1);
            flush_seg(y, 0, 0, a->tw == 0 && a->rw == 0, &hidden, &changed);
        }
        if (a->tw) {
            L.len = 0;
            int x = a->x0, col = 0;
            if (!text_last)
                spaces(a->margin);
            else
                x += a->margin;
            if (on_doc) {
                if (l == cl && r == cr)
                    cy = y;
                size_t to = r + 1 < e->wr.n ? e->wr.row[r + 1] : e->v.n;
                col = build_text_row(a, buf_line_start(&e->b, l), e->wr.row[r], to);
            } else if (a->read.on && a->read.top + (size_t)text_y < a->read.nrows) {
                col = build_read_row(a, a->read.top + (size_t)text_y);
            } else {
                x = text_last ? a->x0 : x;
            }
            if (!text_last)
                spaces(a->tw - a->margin - col);
            flush_seg(y, 1, x, text_last, &hidden, &changed);
        }
        if (on_doc)
            r++;
        if (a->rw) {
            L.len = 0;
            build_panel_row(a, &a->pn.links, text_y, a->rw, a->pn.focus == FOCUS_RIGHT, 0);
            flush_seg(y, 2, a->cols - a->rw, 1, &hidden, &changed);
        }
    }
    g_force = 0;
    if (g_box.h)
        draw_menu(a, &hidden, &changed);

    int cx, want_cursor;
    if (a->lv.mode != LV_OFF && a->sw.mode == SW_OFF) {
        L.len = 0;
        cx = cells_of(lv_title(a->lv.mode)) + put_safe_n(a, a->lv.q, a->lv.qn, a->cols - cells_of(lv_title(a->lv.mode)) - 1);
        cy = app_text_top(a);
        want_cursor = 1;
    } else if (a->find.on) {
        bar_t b = {a, status_lead(a)};
        find_fields(a, &b, &cx); /* drawn nowhere: L is thrown away */
        L.len = 0;
        cy = a->rows - 1;
        want_cursor = 1;
    } else if (a->sw.mode != SW_OFF) {
        char head[32];
        snprintf(head, sizeof head, "%s", sw_label(a->sw.mode));
        L.len = 0;
        cx = cells_of(head) + put_safe_n(a, a->sw.q, a->sw.qn, a->cols - cells_of(head) - 1);
        cy = app_text_top(a);
        want_cursor = 1;
    } else {
        cx = a->x0 + a->margin + (cc >= e->width ? e->width - 1 : cc);
        want_cursor = cy >= 0 && a->pn.focus == FOCUS_TEXT && a->tw;
    }
    if (cx >= a->cols)
        cx = a->cols - 1;
    if (g_box.h)
        want_cursor = 0;
    if (want_cursor) {
        if (changed || cx != g_cx || cy != g_cy || !g_shown) {
            char pos[48];
            int k = snprintf(pos, sizeof pos, "\x1b[%d;%dH\x1b[?25h", cy + 1, cx + 1);
            ob_write(pos, (size_t)k);
        }
        g_shown = 1;
    } else if (g_shown || hidden) {
        if (!hidden)
            ob_str("\x1b[?25l");
        g_shown = 0;
    }
    g_cx = cx;
    g_cy = cy;
    ob_flush();
}
