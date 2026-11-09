/* render.c - the screen is cut into panes.  Each row of each pane is built
 * in memory, hashed and sent only when it changed.  Only printable, valid
 * text reaches the terminal: a note or a file name can never carry control
 * sequences. */
#include "render.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "layout.h"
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

/* what a byte looks like: a colour slot and text attributes */
static void style_of(unsigned at, int heading, int *slot, int *x)
{
    int s = C_TEXT, e = 0;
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
        s = heading <= 2 ? C_TITLE : C_KEY;
        e |= X_BOLD;
        if (heading == 1)
            e |= X_UNDER;
    } else if (at & MD_DONE) {
        s = C_DIM;
        e |= X_STRIKE;
    } else if (at & MD_QUOTE)
        s = C_INFO;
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
        style_of(v->a[i], e->ml.heading, &slot, &x);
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
        style_of(r->at[at], w->heading, &slot, &x);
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

static void left_right(app_t *a, int slot, const char *left, const char *right)
{
    int rw = cells_of(right), room = a->cols - 2 - rw;
    sgr(a, slot, 0);
    sb_put(&L, " ", 1);
    int used = put_safe(a, left, room > 0 ? room - 1 : 0);
    if (rw && a->cols - 2 - used > rw) {
        sgr(a, C_DIM, 0);
        spaces(room - used);
        put_safe(a, right, rw);
    }
    sb_str(&L, "\x1b[0m");
}

static void build_title(app_t *a)
{
    const doc_t *d = a->doc;
    char left[PATH_MAX + 128], right[64] = "";
    const char *rel = nav_rel(a, d);
    snprintf(left, sizeof left, "%s%.*s", doc_dirty(d) ? (a->utf8 ? "\xe2\x97\x8f " : "* ") : "", PATH_MAX, rel ? rel : d->path);
    if (a->read.guide)
        snprintf(left, sizeof left, "Ohje");
    if (a->lw && a->tw) {
        /* the name of the list above the list; the note above the note */
        char pane[64], tmp[PATH_MAX + 256];
        const char *mark = a->pn.focus == FOCUS_LEFT ? (a->utf8 ? "\xe2\x96\xb8 " : "> ") : (a->utf8 ? "\xe2\x97\x86 " : "* ");
        const char *bar = a->utf8 ? "\xe2\x94\x82" : "|";
        int k = snprintf(pane, sizeof pane, "%sMuistiinpanot", mark);
        int cells = cells_of(pane);
        (void)k;
        for (int i = cells; i < a->lw - 2 && k + 1 < (int)sizeof pane; i++)
            pane[k++] = ' ';
        pane[k] = '\0';
        snprintf(tmp, sizeof tmp, "%s%s %s", pane, bar, left);
        snprintf(left, sizeof left, "%.*s", (int)sizeof left - 1, tmp);
    } else {
        char tmp[PATH_MAX + 256];
        snprintf(tmp, sizeof tmp, "%s%s", a->utf8 ? "\xe2\x97\x86 " : "* ", left);
        snprintf(left, sizeof left, "%.*s", (int)sizeof left - 1, tmp);
    }
    if (a->v && a->v->scanning)
        snprintf(right, sizeof right, "indeksoidaan %u", a->v->ix.live);
    else if (d->ed.readonly)
        snprintf(right, sizeof right, "vain luku");
    else if (a->rw && a->tw) {
        const char *mark = a->pn.focus == FOCUS_RIGHT ? (a->utf8 ? "\xe2\x96\xb8 " : "> ") : "";
        int k = snprintf(right, sizeof right, "%s %sLinkit", a->utf8 ? "\xe2\x94\x82" : "|", mark);
        for (int i = cells_of(right); i < a->rw - 1 && k + 1 < (int)sizeof right; i++)
            right[k++] = ' ';
        right[k] = '\0';
    } else if (!a->read.guide)
        snprintf(right, sizeof right, "Alt-h ohje");
    left_right(a, C_TITLE, left, right);
}

static void build_status(app_t *a, size_t line, int col)
{
    doc_t *d = a->doc;
    char left[PATH_MAX + 420], right[80];
    int slot = C_DIM;
    long words = doc_words(d);
    if (words >= 0)
        snprintf(right, sizeof right, "rivi %zu:%d %s %ld sanaa", line + 1, col + 1, a->utf8 ? "\xe2\x94\x82" : "|", words);
    else
        snprintf(right, sizeof right, "rivi %zu:%d", line + 1, col + 1);

    if (a->find.on) {
        snprintf(left, sizeof left, "Hae: %.*s", (int)a->find.qn, a->find.q);
        if (a->find.qn)
            snprintf(right, sizeof right, "%zu / %zu", a->find.nm ? a->find.idx + 1 : 0, a->find.nm);
        slot = a->find.qn && !a->find.nm ? C_ALERT : C_TITLE;
    } else if (a->confirm[0]) {
        if (a->confirm_kind == ASK_OPEN)
            snprintf(left, sizeof left, "Avaa ulkoisesti: %.*s ? y/n", PATH_MAX, a->confirm);
        else
            snprintf(left, sizeof left, "%s", a->confirm);
        slot = C_ALERT;
    } else if (a->msg[0] && a->msg_alert) {
        snprintf(left, sizeof left, "%s", a->msg);
        slot = C_ALERT;
    } else if (d->conflict == CONFLICT_CHANGED && !a->conflict_hidden) {
        snprintf(left, sizeof left, "Tiedosto muuttui levyllä: r lataa levyltä, k pidä omani, c kopioksi, d erot, Esc myöhemmin");
        slot = C_ALERT;
    } else if (d->conflict == CONFLICT_GONE && !a->conflict_hidden) {
        snprintf(left, sizeof left, "Tiedosto poistettiin levyltä: s luo uudelleen, Esc myöhemmin");
        slot = C_ALERT;
    } else if (a->msg[0]) {
        snprintf(left, sizeof left, "%s", a->msg);
        slot = C_GOOD;
    } else if (d->conflict) {
        snprintf(left, sizeof left, "ristiriita: ei tallenneta, Ctrl-S näyttää valinnat");
        slot = C_ALERT;
    } else if (d->save_err) {
        snprintf(left, sizeof left, "tallennus epäonnistui, yritetään uudelleen");
        slot = C_ALERT;
    } else if (d->job_on) {
        snprintf(left, sizeof left, "tallennetaan");
    } else if (a->read.guide) {
        snprintf(left, sizeof left, "ohje: nuolet vierittävät, Esc sulkee");
        if (a->read.nrows)
            snprintf(right, sizeof right, "%zu %%", a->read.top + (size_t)app_text_rows(a) >= a->read.nrows ? 100 : (a->read.top + (size_t)app_text_rows(a)) * 100 / a->read.nrows);
    } else if (a->read.on) {
        snprintf(left, sizeof left, "lukutila: Tab valitsee linkin, Enter seuraa, Alt-e muokkaa");
        if (a->read.nrows)
            snprintf(right, sizeof right, "%zu %%", a->read.top + (size_t)app_text_rows(a) >= a->read.nrows ? 100 : (a->read.top + (size_t)app_text_rows(a)) * 100 / a->read.nrows);
    } else if (doc_dirty(d)) {
        snprintf(left, sizeof left, "tallentamatta");
    } else if (!d->disk.exists) {
        snprintf(left, sizeof left, "uusi muistiinpano");
    } else {
        snprintf(left, sizeof left, "tallennettu");
    }
    left_right(a, slot, left, right);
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
            sgr(a, C_DIM, 0);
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
    int inner = w - 1;
    if (!left) {
        sgr(a, focused ? C_TITLE : C_BORDER, 0);
        sb_str(&L, a->utf8 ? "\xe2\x94\x82" : "|");
    }
    int col = 0;
    if (i < l->n) {
        const pitem_t *it = &l->v[i];
        int hl = focused && i == l->sel, slot = C_TEXT;
        const char *icon = NULL;
        switch (it->kind) {
        case P_DIR:
            slot = C_INFO;
            icon = it->open ? (a->utf8 ? "\xe2\x96\xbe " : "v ") : (a->utf8 ? "\xe2\x96\xb8 " : "> ");
            break;
        case P_NOTE: icon = a->utf8 ? "\xc2\xb7 " : "- "; break;
        case P_HEAD: slot = C_TITLE; break;
        case P_BACK_NOTE: slot = C_KEY; break;
        case P_BACK_LINE: slot = C_DIM; break;
        case P_OUT: slot = C_KEY; break;
        case P_OUT_BROKEN: slot = C_DIM; break;
        default: break;
        }
        if (left && it->kind == P_NOTE && a->v) {
            const char *rel = nav_rel(a, a->doc);
            if (rel && it->note != IDX_NONE && !strcmp(rel, idx_path(&a->v->ix, &a->v->ix.notes[it->note])))
                slot = C_TITLE;
        }
        sgr(a, slot, hl);
        spaces(1);
        col = 1;
        int ind = it->depth * 2;
        if (col + ind < inner) {
            spaces(ind);
            col += ind;
        }
        if (icon && col + 2 < inner) {
            sb_str(&L, icon);
            col += 2;
        }
        col += put_safe_n(a, l->text.p ? l->text.p + it->text : "", it->len, inner - col > 0 ? inner - col : 0);
        if (hl) {
            spaces(inner - col);
            col = inner;
        }
    }
    sb_str(&L, "\x1b[0m");
    spaces(inner - col);
    if (left) {
        sgr(a, focused ? C_TITLE : C_BORDER, 0);
        sb_str(&L, a->utf8 ? "\xe2\x94\x82" : "|");
        sb_str(&L, "\x1b[0m");
    }
}

/* ---- overlays --------------------------------------------------------- */

static void item_label(const app_t *a, const sw_item_t *it, char *out, size_t cap)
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
    } else {
        snprintf(out, cap, "%.*s", pn, p);
    }
}

static void build_item_row(app_t *a, const sw_item_t *it, int hl)
{
    char label[PATH_MAX + 1100];
    item_label(a, it, label, sizeof label);
    sgr(a, C_TEXT, hl);
    sb_put(&L, " ", 1);
    int c = 1 + put_safe(a, label, a->cols - 2);
    if (hl)
        spaces(a->cols - c);
    sb_str(&L, "\x1b[0m");
}

static const char *sw_label(int mode)
{
    return mode == SW_NEW ? " Uusi muistiinpano: " : mode == SW_RENAME ? " Nimeä: " : " Avaa: ";
}

static const char *lv_title(int mode)
{
    switch (mode) {
    case LV_SEARCH: return " Hae vaultista: ";
    case LV_TAGS: return " Tagit: ";
    case LV_ORPHANS: return " Orvot: ";
    case LV_BROKEN: return " Rikkin\xc3\xa4iset linkit: ";
    case LV_TASKS: return " Teht\xc3\xa4v\xc3\xa4t ";
    case LV_OUTLINE: return " Outline: ";
    case LV_NEIGHBOURS: return " Naapurusto: ";
    case LV_PALETTE: return " Komento: ";
    case LV_MENTIONS: return " Linkitt\xc3\xa4m\xc3\xa4tt\xc3\xb6m\xc3\xa4t maininnat ";
    case LV_TEMPLATES: return " Malli: ";
    case LV_DIFF: return " Erot ";
    case LV_UNSAVED: return " Tallentamattomat ";
    case LV_REPORT: return " Nimeäminen ";
    case LV_THEMES: return " Teema: ";
    default: return " ";
    }
}

static void build_list_row(app_t *a, int k)
{
    const lv_t *l = &a->lv;
    if (k == 0) {
        const char *title = lv_title(l->mode);
        char right[48] = "";
        if (l->running)
            snprintf(right, sizeof right, "haetaan… %zu", l->nvis);
        else if (l->nvis || l->qn)
            snprintf(right, sizeof right, "%zu", l->nvis);
        int rw = cells_of(right), tw = cells_of(title);
        sgr(a, C_TITLE, 0);
        sb_str(&L, title);
        sgr(a, C_TEXT, 0);
        int qc = put_safe_n(a, l->q, l->qn, a->cols - tw - rw - 2);
        if (rw) {
            sgr(a, C_DIM, 0);
            spaces(a->cols - tw - qc - rw - 1);
            put_safe(a, right, rw);
        }
        sb_str(&L, "\x1b[0m");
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
    int col = 1, ind = it->depth * 2;
    if (col + ind < a->cols) {
        spaces(ind);
        col += ind;
    }
    col += put_safe_n(a, l->all.text.p ? l->all.text.p + it->text : "", it->len, a->cols - col - 1);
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
            const char *label = sw_label(a->sw.mode);
            sgr(a, C_TITLE, 0);
            sb_str(&L, label);
            sgr(a, C_TEXT, 0);
            put_safe_n(a, a->sw.q, a->sw.qn, a->cols - cells_of(label) - 1);
            sb_str(&L, "\x1b[0m");
        } else if (k - 1 < a->sw.n) {
            build_item_row(a, &a->sw.it[k - 1], k - 1 == a->sw.sel);
        }
    } else if (k < a->comp.n) {
        build_item_row(a, &a->comp.it[k], k == a->comp.sel);
    }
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

    int cx, want_cursor;
    if (a->lv.mode != LV_OFF && a->sw.mode == SW_OFF) {
        L.len = 0;
        cx = cells_of(lv_title(a->lv.mode)) + put_safe_n(a, a->lv.q, a->lv.qn, a->cols - cells_of(lv_title(a->lv.mode)) - 1);
        cy = app_text_top(a);
        want_cursor = 1;
    } else if (a->find.on) {
        char head[8] = " Hae: ";
        L.len = 0;
        cx = cells_of(head) + put_safe_n(a, a->find.q, a->find.qn, a->cols - 8);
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
