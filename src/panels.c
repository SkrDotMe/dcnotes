/* panels.c - the file tree on the left, links on the right.
 *
 * Both are flat lists rebuilt from the index when it has changed, at most a
 * few times a second and only while they are on screen. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "input.h"
#include "nav.h"
#include "save.h"

#define REBUILD_NS (250 * NS_PER_MS)
#define MAX_BACK   200

pitem_t *plist_add(plist_t *l, const char *t, size_t n, int depth, int kind)
{
    if (l->n == l->cap) {
        size_t nc = l->cap ? l->cap * 2 : 128;
        pitem_t *v = realloc(l->v, nc * sizeof *v);
        if (!v)
            return NULL;
        l->v = v;
        l->cap = nc;
    }
    pitem_t *p = &l->v[l->n];
    memset(p, 0, sizeof *p);
    p->text = (uint32_t)l->text.len;
    p->len = (uint32_t)n;
    p->depth = (uint16_t)depth;
    p->kind = (uint8_t)kind;
    p->note = IDX_NONE;
    if (sb_put(&l->text, t, n) != 0)
        return NULL;
    l->n++;
    return p;
}

void plist_clear(plist_t *l)
{
    l->n = 0;
    l->text.len = 0;
}

/* ---- the tree --------------------------------------------------------- */

static int is_open(const panels_t *p, uint64_t key)
{
    for (size_t i = 0; i < p->nopened; i++)
        if (p->opened[i] == key)
            return 1;
    return 0;
}

static void set_open(panels_t *p, uint64_t key, int on)
{
    for (size_t i = 0; i < p->nopened; i++)
        if (p->opened[i] == key) {
            if (!on)
                p->opened[i] = p->opened[--p->nopened];
            return;
        }
    if (!on)
        return;
    if (p->nopened == p->opened_cap) {
        size_t nc = p->opened_cap ? p->opened_cap * 2 : 32;
        uint64_t *o = realloc(p->opened, nc * sizeof *o);
        if (!o)
            return;
        p->opened = o;
        p->opened_cap = nc;
    }
    p->opened[p->nopened++] = key;
}

static const index_t *g_ix;

/* folders before notes on every level */
static int path_cmp(const void *pa, const void *pb)
{
    const note_t *A = &g_ix->notes[*(const uint32_t *)pa], *B = &g_ix->notes[*(const uint32_t *)pb];
    const sym_t *x = &g_ix->sym[A->path_sym], *y = &g_ix->sym[B->path_sym];
    const char *a = g_ix->str + x->off, *b = g_ix->str + y->off, *ae = a + x->len, *be = b + y->len;
    for (;;) {
        const char *as = memchr(a, '/', (size_t)(ae - a)), *bs = memchr(b, '/', (size_t)(be - b));
        size_t al = (size_t)((as ? as : ae) - a), bl = (size_t)((bs ? bs : be) - b);
        if (!as != !bs)
            return as ? -1 : 1;
        int c = memcmp(a, b, al < bl ? al : bl);
        if (c)
            return c;
        if (al != bl)
            return al < bl ? -1 : 1;
        if (!as)
            return 0;
        a = as + 1;
        b = bs + 1;
    }
}

static void build_tree(app_t *a)
{
    panels_t *p = &a->pn;
    index_t *ix = &a->v->ix;
    plist_clear(&p->tree);
    if (p->order_gen != ix->gen) {
        if (ix->live > p->order_cap) {
            size_t nc = (size_t)ix->live * 2;
            uint32_t *o = realloc(p->order, nc * sizeof *o);
            if (!o)
                return;
            p->order = o;
            p->order_cap = nc;
        }
        p->order_gen = ix->gen;
    }
    size_t n = 0;
    for (uint32_t i = 0; i < ix->nnotes; i++)
        if ((ix->notes[i].flags & NOTE_LIVE) && !(ix->notes[i].flags & NOTE_ATTACH))
            p->order[n++] = i;
    g_ix = ix;
    qsort(p->order, n, sizeof *p->order, path_cmp);

    char prev[PATH_MAX] = "";
    for (size_t k = 0; k < n; k++) {
        const note_t *N = &ix->notes[p->order[k]];
        const char *path = idx_path(ix, N);
        /* the folders this note adds to what the previous one opened */
        int depth = 0, shown = 1;
        const char *s = path;
        size_t common = 0;
        while (path[common] && path[common] == prev[common])
            common++;
        for (const char *sl; (sl = strchr(s, '/')); s = sl + 1) {
            size_t end = (size_t)(sl - path);
            uint64_t key = save_hash(SAVE_HASH_INIT, path, end);
            int op = is_open(p, key);
            if (end >= common && shown) {
                pitem_t *it = plist_add(&p->tree, s, (size_t)(sl - s), depth, P_DIR);
                if (it) {
                    it->key = key;
                    it->open = (uint8_t)op;
                }
            }
            shown = shown && op;
            depth++;
        }
        snprintf(prev, sizeof prev, "%s", path);
        if (!shown)
            continue;
        size_t bl = strlen(s);
        if (bl >= 3 && !strcasecmp(s + bl - 3, ".md"))
            bl -= 3;
        pitem_t *it = plist_add(&p->tree, s, bl, depth, P_NOTE);
        if (it)
            it->note = p->order[k];
    }
    if (p->tree.sel >= p->tree.n)
        p->tree.sel = p->tree.n ? p->tree.n - 1 : 0;
}

void panels_reveal(app_t *a)
{
    if (!a->v || !a->doc)
        return;
    const char *rel = nav_rel(a, a->doc);
    if (!rel)
        return;
    for (const char *s = rel; (s = strchr(s, '/')); s++)
        set_open(&a->pn, save_hash(SAVE_HASH_INIT, rel, (size_t)(s - rel)), 1);
    a->pn.tree_gen = 0;
    a->pn.links_doc = NULL;
}

/* ---- links ------------------------------------------------------------ */

/* the text of one line of what vault_read returned */
static void add_snippet(app_t *a, plist_t *l, uint32_t note, uint32_t line)
{
    const char *t = a->v->rb.p ? a->v->rb.p : "", *e = t + a->v->rb.len;
    for (uint32_t i = 0; i < line && t < e; i++) {
        const char *q = memchr(t, '\n', (size_t)(e - t));
        t = q ? q + 1 : e;
    }
    const char *q = memchr(t, '\n', (size_t)(e - t));
    size_t n = (size_t)((q ? q : e) - t);
    while (n && (*t == ' ' || *t == '\t')) {
        t++;
        n--;
    }
    if (n && t[n - 1] == '\r')
        n--;
    if (n > 200)
        n = 200;
    pitem_t *it = plist_add(l, t, n, 1, P_BACK_LINE);
    if (it) {
        it->note = note;
        it->line = line;
    }
}

static int back_cmp(const void *pa, const void *pb)
{
    const uint32_t *a = pa, *b = pb;
    return strcmp(g_ix->str + g_ix->notes[a[0]].path, g_ix->str + g_ix->notes[b[0]].path);
}

static void build_links(app_t *a)
{
    plist_t *l = &a->pn.links;
    index_t *ix = &a->v->ix;
    plist_clear(l);
    const char *rel = nav_rel(a, a->doc);
    uint32_t me = rel ? idx_find(ix, rel) : IDX_NONE;
    char head[64];

    /* backlinks: every link that leads here */
    uint32_t (*src)[2] = malloc(MAX_BACK * sizeof *src);
    size_t nsrc = 0, more = 0;
    if (me != IDX_NONE && src) {
        for (uint32_t i = 0; i < ix->nnotes; i++) {
            const note_t *N = &ix->notes[i];
            if (!(N->flags & NOTE_LIVE) || i == me)
                continue;
            for (uint32_t k = 0; k < N->nlinks; k++) {
                if (idx_resolve(ix, N->links[k].target, i) != me)
                    continue;
                if (nsrc < MAX_BACK) {
                    src[nsrc][0] = i;
                    src[nsrc][1] = N->links[k].line;
                    nsrc++;
                } else {
                    more++;
                }
            }
        }
    }
    g_ix = ix;
    if (nsrc)
        qsort(src, nsrc, sizeof *src, back_cmp);
    int k = snprintf(head, sizeof head, "Takaisinviittaukset (%zu)", nsrc + more);
    plist_add(l, head, (size_t)k, 0, P_HEAD);
    uint32_t cur = IDX_NONE;
    int readable = 0;
    for (size_t i = 0; i < nsrc; i++) {
        if (src[i][0] != cur) {
            cur = src[i][0];
            const char *p = idx_path(ix, &ix->notes[cur]);
            size_t pn = ix->notes[cur].path_len;
            if (pn >= 3 && !strcasecmp(p + pn - 3, ".md"))
                pn -= 3;
            pitem_t *it = plist_add(l, p, pn, 0, P_BACK_NOTE);
            if (it)
                it->note = cur;
            readable = vault_read(a->v, idx_path(ix, &ix->notes[cur])) == 0;
        }
        if (readable)
            add_snippet(a, l, cur, src[i][1]);
    }
    free(src);

    /* outgoing links, each target once */
    plist_add(l, "", 0, 0, P_HEAD);
    const note_t *M = me != IDX_NONE ? &ix->notes[me] : NULL;
    size_t mark = l->n;
    k = snprintf(head, sizeof head, "Lähtevät");
    pitem_t *hp = plist_add(l, head, (size_t)k, 0, P_HEAD);
    (void)hp;
    for (uint32_t i = 0; M && i < M->nlinks; i++) {
        uint32_t y = M->links[i].target;
        int dup = 0;
        for (uint32_t j = 0; j < i && !dup; j++)
            dup = M->links[j].target == y;
        if (dup)
            continue;
        uint32_t to = idx_resolve(ix, y, me);
        if (to != IDX_NONE) {
            const note_t *T = &ix->notes[to];
            const char *p = idx_path(ix, T);
            size_t pn = T->path_len;
            if (pn >= 3 && !strcasecmp(p + pn - 3, ".md"))
                pn -= 3;
            pitem_t *it = plist_add(l, p, pn, 0, P_OUT);
            if (it)
                it->note = to;
        } else {
            const sym_t *S = &ix->sym[y];
            plist_add(l, ix->str + (S->raw_len ? S->raw : S->off), S->raw_len ? S->raw_len : S->len, 0, P_OUT_BROKEN);
        }
    }
    (void)mark;
    if (l->sel >= l->n)
        l->sel = l->n ? l->n - 1 : 0;
}

static void keep_visible(const app_t *a, plist_t *l);

/* the bar of the list stays on the open note while the list is not in use */
static void tree_follow(app_t *a)
{
    plist_t *l = &a->pn.tree;
    const char *rel = nav_rel(a, a->doc);
    uint32_t me = rel ? idx_find(&a->v->ix, rel) : IDX_NONE;
    if (a->pn.focus == FOCUS_LEFT || me == IDX_NONE)
        return;
    for (size_t i = 0; i < l->n; i++)
        if (l->v[i].kind == P_NOTE && l->v[i].note == me) {
            l->sel = i;
            keep_visible(a, l);
            return;
        }
}

void panels_refresh(app_t *a, uint64_t now)
{
    panels_t *p = &a->pn;
    if (!a->v)
        return;
    index_t *ix = &a->v->ix;
    int stale_tree = a->lw > 0 && p->tree_gen != ix->gen;
    int stale_links = a->rw > 0 && (p->links_gen != ix->links_gen || p->links_doc != a->doc);
    if (!stale_tree && !stale_links)
        return;
    if (p->built_ns && now - p->built_ns < REBUILD_NS && p->links_doc == a->doc && p->tree_gen)
        return;
    if (stale_tree) {
        build_tree(a);
        p->tree_gen = ix->gen;
        tree_follow(a);
    }
    if (stale_links) {
        build_links(a);
        p->links_gen = ix->links_gen;
        p->links_doc = a->doc;
    }
    p->built_ns = now;
}

/* ---- keys ------------------------------------------------------------- */

static plist_t *focused(app_t *a) { return a->pn.focus == FOCUS_LEFT ? &a->pn.tree : &a->pn.links; }

static void keep_visible(const app_t *a, plist_t *l)
{
    size_t h = (size_t)app_text_rows(a);
    if (l->sel < l->top)
        l->top = l->sel;
    else if (l->sel >= l->top + h)
        l->top = l->sel - h + 1;
}

static void activate(app_t *a, plist_t *l)
{
    if (l->sel >= l->n)
        return;
    pitem_t *it = &l->v[l->sel];
    index_t *ix = &a->v->ix;
    if (it->kind == P_DIR) {
        set_open(&a->pn, it->key, !it->open);
        a->pn.tree_gen = 0;
        a->pn.built_ns = 0;
        return;
    }
    if (it->kind == P_HEAD)
        return;
    if (it->kind == P_OUT_BROKEN) {
        const char *t = l->text.p + it->text;
        size_t n = it->len;
        char b[PATH_MAX];
        if (n >= sizeof b)
            return;
        memcpy(b, t, n);
        a->pn.focus = FOCUS_TEXT;
        nav_create(a, b, n, NULL);
        app_geometry(a);
        return;
    }
    if (it->note == IDX_NONE || !(ix->notes[it->note].flags & NOTE_LIVE))
        return;
    char rel[PATH_MAX];
    uint32_t line = it->line;
    int snippet = it->kind == P_BACK_LINE;
    snprintf(rel, sizeof rel, "%s", idx_path(ix, &ix->notes[it->note]));
    if (ix->notes[it->note].flags & NOTE_ATTACH)
        return;
    a->pn.focus = FOCUS_TEXT;
    if (nav_open_rel(a, rel, NULL) == 0 && snippet && line < a->doc->ed.b.nl)
        ed_set_cursor(&a->doc->ed, buf_line_start(&a->doc->ed.b, line), 0);
    app_geometry(a);
    a->follow = 1;
}

void panels_key(app_t *a, int key)
{
    plist_t *l = focused(a);
    size_t h = (size_t)app_text_rows(a);
    switch (key) {
    case KEY_ESC:
        a->pn.focus = FOCUS_TEXT;
        app_geometry(a);
        return;
    case '\t':
        panels_cycle(a);
        return;
    case KEY_UP:
        if (l->sel)
            l->sel--;
        break;
    case KEY_DOWN:
        if (l->sel + 1 < l->n)
            l->sel++;
        break;
    case KEY_PGUP:
        l->sel = l->sel > h ? l->sel - h : 0;
        break;
    case KEY_PGDN:
        l->sel = l->sel + h < l->n ? l->sel + h : (l->n ? l->n - 1 : 0);
        break;
    case KEY_HOME:
        l->sel = 0;
        break;
    case KEY_END:
        l->sel = l->n ? l->n - 1 : 0;
        break;
    case KEY_ENTER:
    case ' ':
        activate(a, l);
        return;
    case KEY_RIGHT:
        if (l->sel < l->n && l->v[l->sel].kind == P_DIR && !l->v[l->sel].open)
            activate(a, l);
        break;
    case KEY_LEFT:
        if (l->sel < l->n && l->v[l->sel].kind == P_DIR && l->v[l->sel].open)
            activate(a, l);
        break;
    default:
        break;
    }
    keep_visible(a, l);
}

static void save_opt(app_t *a, const char *key, const char *value)
{
    char err[160], msg[220];
    if (a->cfg.no_config)
        return;
    if (cli_config_save(a->cfg.config, key, value, err, sizeof err) != 0) {
        snprintf(msg, sizeof msg, "asetus ei tallentunut: %.160s", err);
        set_msg(a, msg, 1);
    }
}

static void focus_changed(app_t *a)
{
    a->pn.built_ns = 0;
    app_geometry(a);
    panels_refresh(a, mono_ns());
}

void panels_toggle(app_t *a, int left)
{
    panels_t *p = &a->pn;
    int *open = left ? &p->left_open : &p->right_open, f = left ? FOCUS_LEFT : FOCUS_RIGHT, was = *open;
    if (!a->v) {
        set_msg(a, "Tämä toimii vain vaultissa.", 1);
        return;
    }
    if (*open && p->focus == f) {
        *open = 0;
        p->focus = FOCUS_TEXT;
    } else {
        *open = 1;
        p->focus = f;
    }
    focus_changed(a);
    if (left && was != *open) /* it stays as you left it */
        save_opt(a, "file-panel", *open ? "on" : "off");
}

void panels_cycle(app_t *a)
{
    panels_t *p = &a->pn;
    if (!a->v)
        return;
    int f = p->focus;
    for (int i = 0; i < 3; i++) {
        f = (f + 1) % 3;
        if (f == FOCUS_TEXT || (f == FOCUS_LEFT && p->left_open) || (f == FOCUS_RIGHT && p->right_open))
            break;
    }
    p->focus = f;
    focus_changed(a);
}

void panels_resize(app_t *a, int by)
{
    panels_t *p = &a->pn;
    if (!a->v || a->cols < 80)
        return;
    int right = p->focus == FOCUS_RIGHT || (!a->lw && a->rw);
    if (right ? !a->rw : !a->lw)
        return;
    int w = (right ? a->rw : a->lw) + by;
    int most = a->cols - (right ? a->lw : a->rw) - 41;
    if (w > most)
        w = most;
    if (w < 16)
        w = 16;
    *(right ? &p->right_w : &p->left_w) = w;
    app_geometry(a);
    char v[16];
    snprintf(v, sizeof v, "%d", w);
    save_opt(a, right ? "right-width" : "left-width", v);
}

void panels_click(app_t *a, int left, int row)
{
    plist_t *l = left ? &a->pn.tree : &a->pn.links;
    size_t i = l->top + (size_t)row;
    if (i >= l->n)
        return;
    l->sel = i;
    a->pn.focus = left ? FOCUS_LEFT : FOCUS_RIGHT;
    activate(a, l);
}

void panels_wheel(app_t *a, int left, int by)
{
    plist_t *l = left ? &a->pn.tree : &a->pn.links;
    size_t h = (size_t)app_text_rows(a), max = l->n > h ? l->n - h : 0;
    if (by < 0)
        l->top = l->top > (size_t)-by ? l->top - (size_t)-by : 0;
    else
        l->top = l->top + (size_t)by < max ? l->top + (size_t)by : max;
}

void panels_free(app_t *a)
{
    panels_t *p = &a->pn;
    free(p->tree.v);
    free(p->links.v);
    sb_free(&p->tree.text);
    sb_free(&p->links.text);
    free(p->opened);
    free(p->order);
}
