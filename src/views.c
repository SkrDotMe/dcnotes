/* views.c - everything that is a list on the whole window: search results,
 * tags, the outline, the neighbourhood of a note, commands.  And Ctrl-F,
 * daily notes and templates.
 *
 * A search reads the files in slices.  Results appear as they are found and
 * the next key press starts over, so there is no index of words to keep. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "input.h"
#include "nav.h"
#include "read.h"
#include "render.h"
#include "theme.h"
#include "utf8.h"

#define MAX_ITEMS  5000
#define PER_NOTE   5
#define MAX_NEAR   1500
#define FIND_MAX   100000

/* ---- the list --------------------------------------------------------- */

static void vis_push(lv_t *l, size_t i)
{
    if (l->nvis == l->vis_cap) {
        size_t nc = l->vis_cap ? l->vis_cap * 2 : 256;
        size_t *v = realloc(l->vis, nc * sizeof *v);
        if (!v)
            return;
        l->vis = v;
        l->vis_cap = nc;
    }
    l->vis[l->nvis++] = i;
}

static pitem_t *item(lv_t *l, const char *t, size_t n, int depth, int kind)
{
    pitem_t *it = plist_add(&l->all, t, n, depth, kind);
    if (it)
        vis_push(l, l->all.n - 1);
    return it;
}

static int filtered_mode(int m)
{
    return m == LV_TAGS || m == LV_ORPHANS || m == LV_BROKEN || m == LV_OUTLINE || m == LV_NEIGHBOURS || m == LV_PALETTE || m == LV_TEMPLATES || m == LV_THEMES;
}

static void refilter(lv_t *l)
{
    char q[1024], t[2048];
    size_t qn = l->qn < sizeof q ? utf8_norm(l->q, l->qn, q) : 0;
    l->nvis = 0;
    l->sel = l->top = 0;
    int best = -1;
    for (size_t i = 0; i < l->all.n; i++) {
        const pitem_t *it = &l->all.v[i];
        if (qn && it->len < sizeof t) {
            size_t tn = utf8_norm(l->all.text.p + it->text, it->len, t);
            int s = fuzzy_score(q, qn, t, tn);
            if (s < 0)
                continue;
            if (s > best) { /* the best match gets the bar */
                best = s;
                l->sel = l->nvis;
            }
        }
        vis_push(l, i);
    }
}

static const char *note_name(const index_t *ix, const note_t *N, size_t *n)
{
    const char *p = idx_path(ix, N);
    *n = N->path_len;
    if (*n >= 3 && !strcasecmp(p + *n - 3, ".md"))
        *n -= 3;
    return p;
}

static void item_note(lv_t *l, const index_t *ix, uint32_t id, int depth, int kind)
{
    size_t n;
    const char *p = note_name(ix, &ix->notes[id], &n);
    pitem_t *it = item(l, p, n, depth, kind);
    if (it)
        it->note = id;
}

/* ---- search ----------------------------------------------------------- */

static size_t parse_token(const char *s, size_t n, size_t i, char *out, size_t cap, size_t *len)
{
    size_t o = 0;
    if (i < n && s[i] == '"') {
        i++;
        while (i < n && s[i] != '"') {
            if (o + 1 < cap)
                out[o++] = s[i];
            i++;
        }
        i += i < n;
    } else {
        while (i < n && s[i] != ' ') {
            if (o + 1 < cap)
                out[o++] = s[i];
            i++;
        }
    }
    *len = o;
    return i;
}

/* tag:a path:b file:c line:d "two words" */
static void parse_query(lv_t *l)
{
    const char *s = l->q;
    size_t n = l->qn, i = 0;
    l->nt = 0;
    while (i < n && l->nt < SEARCH_TERMS) {
        while (i < n && s[i] == ' ')
            i++;
        if (i >= n)
            break;
        int kind = T_TEXT;
        static const struct {
            const char *p;
            size_t      l;
            int         k;
        } PF[] = {{"tag:", 4, T_TAG}, {"path:", 5, T_PATH}, {"file:", 5, T_FILE}, {"line:", 5, T_LINE}};
        for (size_t k = 0; k < ARRAY_LEN(PF); k++)
            if (n - i >= PF[k].l && !memcmp(s + i, PF[k].p, PF[k].l)) {
                kind = PF[k].k;
                i += PF[k].l;
                break;
            }
        char raw[256];
        size_t rn;
        i = parse_token(s, n, i, raw, sizeof raw, &rn);
        const char *r = raw;
        if (kind == T_TAG && rn && raw[0] == '#') {
            r++;
            rn--;
        }
        if (!rn)
            continue;
        term_t *t = &l->t[l->nt++];
        t->kind = kind;
        t->n = utf8_norm(r, rn, t->q);
    }
}

static int substr(const char *h, size_t hn, const char *q, size_t qn)
{
    return qn <= hn && memmem(h, hn, q, qn) != NULL;
}

/* the filters that the index can answer */
static int note_passes(const lv_t *l, const index_t *ix, const note_t *N)
{
    const sym_t *ps = &ix->sym[N->path_sym], *ns = &ix->sym[N->name_sym];
    for (int k = 0; k < l->nt; k++) {
        const term_t *t = &l->t[k];
        if (t->kind == T_PATH && !substr(ix->str + ps->off, ps->len, t->q, t->n))
            return 0;
        if (t->kind == T_FILE && !substr(ix->str + ns->off, ns->len, t->q, t->n))
            return 0;
        if (t->kind == T_TAG) {
            int hit = 0;
            for (uint32_t i = 0; i < N->ntags && !hit; i++) {
                const sym_t *y = &ix->sym[N->tags[i]];
                hit = (y->len == t->n && !memcmp(ix->str + y->off, t->q, t->n)) ||
                      (y->len > t->n && !memcmp(ix->str + y->off, t->q, t->n) && ix->str[y->off + t->n] == '/');
            }
            if (!hit)
                return 0;
        }
    }
    return 1;
}

static void add_line(lv_t *l, uint32_t note, uint32_t line, const char *t, size_t n, const char *prefix)
{
    while (n && (*t == ' ' || *t == '\t')) {
        t++;
        n--;
    }
    char b[260];
    int k = snprintf(b, sizeof b, "%s%.*s", prefix, (int)(n > 200 ? 200 : n), t);
    pitem_t *it = item(l, b, (size_t)k, 1, P_BACK_LINE);
    if (it) {
        it->note = note;
        it->line = line;
    }
}

/* the text of a note: what is being edited if it is open */
static const char *text_of(app_t *a, const char *rel, size_t *n)
{
    for (int i = 0; i < a->ndocs; i++) {
        const char *r = nav_rel(a, a->docs[i]);
        if (r && !strcmp(r, rel)) {
            *n = buf_len(&a->docs[i]->ed.b);
            return buf_linear(&a->docs[i]->ed.b);
        }
    }
    if (vault_read(a->v, rel) != 0)
        return NULL;
    *n = a->v->rb.len;
    return a->v->rb.p ? a->v->rb.p : "";
}

typedef struct {
    const char *t;
    size_t      n, ls, le;
    uint32_t    line;
} lines_t;

/* move to the line holding offset p; p only grows */
static void line_at(lines_t *c, size_t p)
{
    while (c->le < c->n && c->le < p) {
        c->ls = c->le + 1;
        const char *q = c->ls < c->n ? memchr(c->t + c->ls, '\n', c->n - c->ls) : NULL;
        c->le = q ? (size_t)(q - c->t) : c->n;
        c->line++;
    }
}

static void lines_init(lines_t *c, const char *t, size_t n)
{
    c->t = t;
    c->n = n;
    c->ls = 0;
    const char *q = n ? memchr(t, '\n', n) : NULL;
    c->le = q ? (size_t)(q - t) : n;
    c->line = 0;
}

static size_t line_len(const lines_t *c)
{
    size_t e = c->le;
    if (e > c->ls && c->t[e - 1] == '\r')
        e--;
    return e - c->ls;
}

static void search_note(app_t *a, uint32_t id, const note_t *N, const char *t, size_t n)
{
    lv_t *l = &a->lv;
    const index_t *ix = &a->v->ix;
    const term_t *first = NULL, *lines[SEARCH_TERMS];
    int nl = 0;
    for (int k = 0; k < l->nt; k++) {
        const term_t *T = &l->t[k];
        size_t x, y;
        if (T->kind == T_TEXT) {
            if (!utf8_find(t, n, 0, T->q, T->n, &x, &y))
                return;
            if (!first)
                first = T;
        } else if (T->kind == T_LINE) {
            lines[nl++] = T;
        }
    }
    if (nl)
        first = lines[0];
    if (!first) { /* only filters: the note itself is the result */
        item_note(l, ix, id, 0, P_NOTE);
        return;
    }
    lines_t c;
    lines_init(&c, t, n);
    int shown = 0;
    size_t p = 0, x, y;
    size_t head = l->all.n;
    uint32_t last = (uint32_t)-1;
    while (shown < PER_NOTE && utf8_find(t, n, p, first->q, first->n, &x, &y)) {
        p = y > x ? y : x + 1;
        line_at(&c, x);
        if (c.line == last)
            continue;
        int all = 1;
        for (int k = 1; k < nl && all; k++) {
            size_t u, v;
            all = utf8_find(t + c.ls, c.le - c.ls, 0, lines[k]->q, lines[k]->n, &u, &v);
        }
        if (!all)
            continue;
        last = c.line;
        if (!shown)
            item_note(l, ix, id, 0, P_BACK_NOTE);
        add_line(l, id, c.line, t + c.ls, line_len(&c), "");
        shown++;
        if (l->all.n - head > 100)
            break;
        l->found++;
    }
    (void)N;
}

static void tasks_note(app_t *a, uint32_t id, const char *t, size_t n)
{
    lv_t *l = &a->lv;
    md_line_t *m = &a->v->ix.ml;
    lines_t c;
    lines_init(&c, t, n);
    uint8_t st = BS_NORMAL;
    int shown = 0;
    for (;;) {
        size_t ln = line_len(&c);
        st = md_parse(t + c.ls, ln, st, c.line == 0, m);
        for (size_t k = 0; k < m->nev; k++)
            if (m->ev[k].kind == MD_EV_TASK && !m->ev[k].level) {
                if (!shown++)
                    item_note(l, &a->v->ix, id, 0, P_BACK_NOTE);
                /* the text after "- [ ] " */
                size_t off = m->ev[k].off + 6;
                add_line(l, id, c.line, t + c.ls + off, off < ln ? ln - off : 0, "");
                l->found++;
            }
        if (c.le >= n)
            break;
        line_at(&c, c.le + 1);
    }
}

static int word_char(unsigned char c)
{
    return c >= 0x80 || c == '_' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

/* the name of the note where it is plain text, not already a link */
static void mentions_note(app_t *a, uint32_t id, const char *t, size_t n)
{
    lv_t *l = &a->lv;
    md_line_t *m = &a->v->ix.ml;
    lines_t c;
    lines_init(&c, t, n);
    uint8_t st = BS_NORMAL;
    int shown = 0;
    for (;;) {
        size_t ln = line_len(&c);
        const char *s = t + c.ls;
        int parsed = 0, hit = 0;
        uint8_t next = st;
        for (int k = 0; k < l->nt && !hit; k++) {
            size_t p = 0, x, y;
            while (!hit && utf8_find(s, ln, p, l->t[k].q, l->t[k].n, &x, &y)) {
                p = y;
                if ((x && word_char((unsigned char)s[x - 1])) || (y < ln && word_char((unsigned char)s[y])))
                    continue;
                if (!parsed) {
                    next = md_parse(s, ln, st, c.line == 0, m);
                    parsed = 1;
                }
                if (m->oom || !(m->a[x] & (MD_LINK | MD_URL | MD_CODE | MD_COMMENT | MD_CONCEAL | MD_TAG)))
                    hit = 1;
            }
        }
        if (!parsed)
            next = md_next_state(s, ln, st, c.line == 0, m);
        if (hit) {
            if (!shown++)
                item_note(l, &a->v->ix, id, 0, P_BACK_NOTE);
            add_line(l, id, c.line, s, ln, "");
            l->found++;
        }
        st = next;
        if (c.le >= n || shown > PER_NOTE)
            break;
        line_at(&c, c.le + 1);
    }
}

int views_step(app_t *a, uint64_t budget_ns)
{
    lv_t *l = &a->lv;
    if (!l->running)
        return 0;
    index_t *ix = &a->v->ix;
    uint64_t t0 = mono_ns();
    size_t before = l->all.n;
    while (l->next < ix->nnotes) {
        uint32_t id = l->next++;
        const note_t *N = &ix->notes[id];
        if (!(N->flags & NOTE_LIVE) || (N->flags & NOTE_ATTACH) || id == l->me)
            continue;
        if (l->job == 0 && !note_passes(l, ix, N))
            continue;
        int needs_text = l->job != 0;
        for (int k = 0; k < l->nt && !needs_text; k++)
            needs_text = l->t[k].kind == T_TEXT || l->t[k].kind == T_LINE;
        if (!needs_text) {
            item_note(l, ix, id, 0, P_NOTE);
        } else {
            char rel[PATH_MAX];
            snprintf(rel, sizeof rel, "%s", idx_path(ix, N));
            size_t n = 0;
            const char *t = text_of(a, rel, &n);
            if (t) {
                N = &ix->notes[id];
                if (l->job == 1)
                    tasks_note(a, id, t, n);
                else if (l->job == 2)
                    mentions_note(a, id, t, n);
                else
                    search_note(a, id, N, t, n);
            }
        }
        if (l->all.n >= MAX_ITEMS) {
            l->next = ix->nnotes;
            break;
        }
        if (mono_ns() - t0 >= budget_ns)
            break;
    }
    if (l->next >= ix->nnotes)
        l->running = 0;
    return l->all.n != before || !l->running;
}

static void search_start(app_t *a);

void views_search(app_t *a, const char *q, size_t n)
{
    lv_t *l = &a->lv;
    if (n >= sizeof l->q)
        n = sizeof l->q - 1;
    memcpy(l->q, q, n);
    l->qn = n;
    search_start(a);
}

void views_report(app_t *a, const char *lines, size_t n)
{
    lv_t *l = &a->lv;
    views_open(a, LV_REPORT);
    a->msg[0] = '\0';
    static const char HEAD[] = "These files were not updated:";
    item(l, HEAD, sizeof HEAD - 1, 0, P_HEAD);
    for (size_t i = 0; i < n;) {
        const char *q = memchr(lines + i, '\n', n - i);
        size_t e = q ? (size_t)(q - lines) : n;
        item(l, lines + i, e - i, 1, P_HEAD);
        i = e + 1;
    }
}

/* What differs between the disk and the buffer: the common start and end are
 * left out and the middle is shown whole.  A conflict is usually one place,
 * and this needs no diff algorithm. */
static void build_diff(app_t *a)
{
    lv_t *l = &a->lv;
    doc_t *d = a->doc;
    char *disk;
    size_t dn;
    if (doc_read_disk(d, &disk, &dn) != 0)
        return;
    size_t mn = buf_len(&d->ed.b);
    const char *mine = buf_linear(&d->ed.b);
    if (!mine)
        mine = "";
    size_t a0 = 0, m = dn < mn ? dn : mn;
    while (a0 < m && disk[a0] == mine[a0])
        a0++;
    while (a0 && disk[a0 - 1] != '\n') /* back to the start of the line */
        a0--;
    size_t e = 0;
    while (e < m - a0 && disk[dn - 1 - e] == mine[mn - 1 - e])
        e++;
    while (e && disk[dn - e] != '\n')
        e--;
    if (e)
        e--; /* keep the line break with the common end */
    static const struct {
        const char *title;
        int         kind;
    } SIDE[2] = {{"On disk:", P_DIFF_DISK}, {"Mine:", P_DIFF_MINE}};
    for (int k = 0; k < 2; k++) {
        const char *t = k ? mine : disk;
        size_t end = (k ? mn : dn) - e, shown = 0;
        item(l, SIDE[k].title, strlen(SIDE[k].title), 0, P_HEAD);
        for (size_t i = a0; i < end && shown < 1000; shown++) {
            const char *q = memchr(t + i, '\n', end - i);
            size_t le = q ? (size_t)(q - t) : end;
            size_t len = le - i;
            if (len && t[i + len - 1] == '\r')
                len--;
            item(l, t + i, len > 400 ? 400 : len, 1, SIDE[k].kind);
            i = le + 1;
        }
    }
    free(disk);
}

static void build_themes(app_t *a)
{
    for (int i = 0; i < theme_count(); i++) {
        pitem_t *it = item(&a->lv, theme_name(i), strlen(theme_name(i)), 0, P_THEME);
        if (it)
            it->note = (uint32_t)i;
    }
    a->lv.sel = (size_t)a->theme;
}

static void set_theme(app_t *a, int t)
{
    char msg[200], err[160];
    a->theme = t;
    render_invalidate(1);
    if (a->cfg.no_config)
        snprintf(msg, sizeof msg, "theme %s (not saved: --no-config)", theme_name(t));
    else if (cli_config_save(a->cfg.config, "theme", theme_name(t), err, sizeof err) == 0)
        snprintf(msg, sizeof msg, "theme %s saved", theme_name(t));
    else
        snprintf(msg, sizeof msg, "theme %s (not saved: %.120s)", theme_name(t), err);
    set_msg(a, msg, 0);
}

static void build_unsaved(app_t *a)
{
    for (int i = 0; i < a->ndocs; i++)
        if (doc_dirty(a->docs[i]))
            item(&a->lv, a->docs[i]->path, strlen(a->docs[i]->path), 0, P_DOC);
}

static void search_start(app_t *a)
{
    lv_t *l = &a->lv;
    plist_clear(&l->all);
    l->nvis = l->sel = l->top = 0;
    l->found = 0;
    l->next = 0;
    l->job = 0;
    l->me = IDX_NONE;
    parse_query(l);
    l->running = l->nt > 0;
    /* names first: they come straight from the index */
    index_t *ix = &a->v->ix;
    const term_t *T = NULL;
    for (int k = 0; k < l->nt && !T; k++)
        if (l->t[k].kind == T_TEXT)
            T = &l->t[k];
    if (!T)
        return;
    sw_item_t it[8];
    int n = sw_search(ix, l->q, l->qn, NULL, 0, it, 8);
    for (int k = 0; k < n; k++)
        if (it[k].score >= 1000)
            item_note(l, ix, it[k].note, 0, P_NOTE);
}

/* ---- the lists -------------------------------------------------------- */

static int sym_cmp_ctx(const void *pa, const void *pb, void *ctx)
{
    const index_t *ix = ctx;
    const sym_t *x = &ix->sym[*(const uint32_t *)pa], *y = &ix->sym[*(const uint32_t *)pb];
    size_t m = x->len < y->len ? x->len : y->len;
    int c = memcmp(ix->str + x->off, ix->str + y->off, m);
    return c ? c : (x->len > y->len) - (x->len < y->len);
}

static void build_tags(app_t *a)
{
    lv_t *l = &a->lv;
    index_t *ix = &a->v->ix;
    uint32_t *cnt = calloc(ix->nsym + 1, sizeof *cnt), *order = malloc((ix->nsym + 1) * sizeof *order);
    if (cnt && order) {
        uint32_t n = 0;
        for (uint32_t i = 0; i < ix->nnotes; i++) {
            const note_t *N = &ix->notes[i];
            if (N->flags & NOTE_LIVE)
                for (uint32_t k = 0; k < N->ntags; k++)
                    if (!cnt[N->tags[k]]++)
                        order[n++] = N->tags[k];
        }
        qsort_r(order, n, sizeof *order, sym_cmp_ctx, ix);
        for (uint32_t i = 0; i < n; i++) {
            const sym_t *y = &ix->sym[order[i]];
            char b[320];
            int k = snprintf(b, sizeof b, "#%.*s  (%u)", (int)(y->len > 280 ? 280 : y->len), ix->str + y->off, cnt[order[i]]);
            pitem_t *it = item(l, b, (size_t)k, 0, P_TAG);
            if (it)
                it->note = order[i];
        }
    }
    free(cnt);
    free(order);
}

static void build_orphans(app_t *a)
{
    lv_t *l = &a->lv;
    index_t *ix = &a->v->ix;
    uint8_t *used = calloc(ix->nnotes + 1, 1);
    if (!used)
        return;
    for (uint32_t i = 0; i < ix->nnotes; i++) {
        const note_t *N = &ix->notes[i];
        if (!(N->flags & NOTE_LIVE))
            continue;
        for (uint32_t k = 0; k < N->nlinks; k++) {
            uint32_t to = idx_resolve(ix, N->links[k].target, i);
            if (to != IDX_NONE && to != i)
                used[i] = used[to] = 1;
        }
    }
    for (uint32_t i = 0; i < ix->nnotes; i++) {
        const note_t *N = &ix->notes[i];
        if ((N->flags & NOTE_LIVE) && !(N->flags & NOTE_ATTACH) && !used[i])
            item_note(l, ix, i, 0, P_NOTE);
    }
    free(used);
}

static void build_broken(app_t *a)
{
    lv_t *l = &a->lv;
    index_t *ix = &a->v->ix;
    uint32_t *cnt = calloc(ix->nsym + 1, sizeof *cnt), *order = malloc((ix->nsym + 1) * sizeof *order);
    if (cnt && order) {
        uint32_t n = 0;
        for (uint32_t i = 0; i < ix->nnotes; i++) {
            const note_t *N = &ix->notes[i];
            if (N->flags & NOTE_LIVE)
                for (uint32_t k = 0; k < N->nlinks; k++)
                    if (idx_resolve(ix, N->links[k].target, i) == IDX_NONE && !cnt[N->links[k].target]++)
                        order[n++] = N->links[k].target;
        }
        qsort_r(order, n, sizeof *order, sym_cmp_ctx, ix);
        for (uint32_t i = 0; i < n && l->all.n < MAX_ITEMS; i++) {
            const sym_t *S = &ix->sym[order[i]];
            item(l, ix->str + (S->raw_len ? S->raw : S->off), S->raw_len ? S->raw_len : S->len, 0, P_OUT_BROKEN);
            for (uint32_t k = 0; k < ix->nnotes; k++) {
                const note_t *N = &ix->notes[k];
                if (!(N->flags & NOTE_LIVE))
                    continue;
                for (uint32_t j = 0; j < N->nlinks; j++)
                    if (N->links[j].target == order[i]) {
                        size_t pn;
                        const char *p = note_name(ix, N, &pn);
                        pitem_t *it = item(l, p, pn, 1, P_BACK_LINE);
                        if (it) {
                            it->note = k;
                            it->line = N->links[j].line;
                        }
                        break;
                    }
            }
        }
    }
    free(cnt);
    free(order);
}

static void build_outline(app_t *a)
{
    lv_t *l = &a->lv;
    ed_t *e = &a->doc->ed;
    ed_sync_states(e);
    size_t here = buf_line_of(&e->b, e->cur);
    int mark = 0;
    for (size_t ln = 0; ln < e->b.nl; ln++) {
        ed_fetch(e, ln);
        md_parse(e->s, e->sn, e->b.bs[ln], ln == 0, &e->ml);
        for (size_t k = 0; k < e->ml.nev; k++) {
            const md_ev_t *v = &e->ml.ev[k];
            if (v->kind != MD_EV_HEADING)
                continue;
            pitem_t *it = item(l, e->s + v->target, v->target_len, v->level - 1, P_HEADING);
            if (!it)
                continue;
            it->line = (uint32_t)ln;
            if (ln <= here)
                mark = (int)l->nvis - 1;
        }
    }
    l->sel = (size_t)mark;
}

static void near_item(app_t *a, uint32_t id, int depth, const char *arrow)
{
    lv_t *l = &a->lv;
    const index_t *ix = &a->v->ix;
    size_t n;
    const char *p = note_name(ix, &ix->notes[id], &n);
    char b[PATH_MAX + 16];
    int k = snprintf(b, sizeof b, "%s %.*s", arrow, (int)n, p);
    pitem_t *it = item(l, b, (size_t)k, depth, P_NOTE);
    if (it)
        it->note = id;
}

/* who links here, as lists through a reversed copy of the links */
typedef struct {
    uint32_t from, next;
} rev_t;

static void build_near(app_t *a)
{
    lv_t *l = &a->lv;
    index_t *ix = &a->v->ix;
    const char *rel = nav_rel(a, a->doc);
    uint32_t me = rel ? idx_find(ix, rel) : IDX_NONE;
    if (me == IDX_NONE)
        return;
    const char *in = a->utf8 ? "\xe2\x86\x90" : "<-", *out = a->utf8 ? "\xe2\x86\x92" : "->";
    size_t edges = 0;
    for (uint32_t i = 0; i < ix->nnotes; i++)
        if (ix->notes[i].flags & NOTE_LIVE)
            edges += ix->notes[i].nlinks;
    uint32_t *head = malloc((ix->nnotes + 1) * sizeof *head);
    rev_t *rv = malloc((edges + 1) * sizeof *rv);
    uint8_t *seen = malloc(ix->nnotes + 1);
    if (head && rv && seen) {
        memset(head, 0xff, ix->nnotes * sizeof *head);
        uint32_t nr = 0;
        for (uint32_t i = 0; i < ix->nnotes; i++) {
            const note_t *N = &ix->notes[i];
            if (!(N->flags & NOTE_LIVE))
                continue;
            for (uint32_t k = 0; k < N->nlinks; k++) {
                uint32_t to = idx_resolve(ix, N->links[k].target, i);
                if (to == IDX_NONE)
                    continue;
                rv[nr].from = i;
                rv[nr].next = head[to];
                head[to] = nr++;
            }
        }
        /* depth 1, and under each neighbour its own neighbours */
        memset(seen, 0, ix->nnotes);
        seen[me] = 1;
        for (int pass = 0; pass < 2; pass++) { /* outgoing, then incoming */
            const note_t *M = &ix->notes[me];
            uint32_t r = head[me];
            for (uint32_t k = 0; pass ? r != IDX_NONE : k < M->nlinks; k++) {
                uint32_t nb = pass ? rv[r].from : idx_resolve(ix, M->links[k].target, me);
                if (pass)
                    r = rv[r].next;
                if (nb == IDX_NONE || seen[nb] || l->all.n >= MAX_NEAR)
                    continue;
                seen[nb] = 1;
                near_item(a, nb, 0, pass ? in : out);
                const note_t *B = &ix->notes[nb];
                for (uint32_t j = 0; j < B->nlinks && l->all.n < MAX_NEAR; j++) {
                    uint32_t two = idx_resolve(ix, B->links[j].target, nb);
                    int dup = two == IDX_NONE || two == me || two == nb;
                    for (uint32_t x = 0; x < j && !dup; x++)
                        dup = idx_resolve(ix, B->links[x].target, nb) == two;
                    if (!dup)
                        near_item(a, two, 1, out);
                }
                int shown = 0;
                for (uint32_t q = head[nb]; q != IDX_NONE && shown < 40 && l->all.n < MAX_NEAR; q = rv[q].next) {
                    if (rv[q].from != me && rv[q].from != nb) {
                        near_item(a, rv[q].from, 1, in);
                        shown++;
                    }
                }
            }
        }
    }
    free(head);
    free(rv);
    free(seen);
}

enum { CMD_FIND, CMD_REPLACE, CMD_SEARCH, CMD_OPEN, CMD_NEW, CMD_DAILY, CMD_OUTLINE, CMD_NEAR, CMD_TAGS, CMD_ORPHANS, CMD_BROKEN,
       CMD_TASKS, CMD_MENTIONS, CMD_TEMPLATE, CMD_FILES, CMD_LINKS, CMD_PREVIEW, CMD_SAVE, CMD_QUIT, CMD_RENAME, CMD_DELETE, CMD_UNSAVED, CMD_READ, CMD_THEME, CMD_HELP };

static const struct {
    int         id;
    const char *name;
} COMMANDS[] = {
    {CMD_HELP, "Help  (Alt-h)"},
    {CMD_OPEN, "Open note  (Ctrl-O)"},
    {CMD_NEW, "New note  (Ctrl-N)"},
    {CMD_DAILY, "Daily note  (Alt-d)"},
    {CMD_FIND, "Find in note  (Ctrl-F)"},
    {CMD_REPLACE, "Replace in note  (Ctrl-R)"},
    {CMD_SEARCH, "Search vault  (Alt-f)"},
    {CMD_OUTLINE, "Outline  (Alt-o)"},
    {CMD_NEAR, "Neighbours  (Alt-g)"},
    {CMD_FILES, "Note list  (Alt-t)"},
    {CMD_LINKS, "Links  (Alt-b)"},
    {CMD_TAGS, "Tags"},
    {CMD_TASKS, "Tasks"},
    {CMD_ORPHANS, "Orphan notes"},
    {CMD_BROKEN, "Broken links"},
    {CMD_MENTIONS, "Unlinked mentions"},
    {CMD_TEMPLATE, "Insert template"},
    {CMD_RENAME, "Rename note  (Alt-r)"},
    {CMD_DELETE, "Move to trash"},
    {CMD_UNSAVED, "Unsaved notes"},
    {CMD_READ, "Reading mode  (Alt-e)"},
    {CMD_THEME, "Change theme"},
    {CMD_PREVIEW, "Preview / source  (Alt-p)"},
    {CMD_SAVE, "Save  (Ctrl-S)"},
    {CMD_QUIT, "Quit  (Ctrl-Q)"},
};

static void build_palette(app_t *a)
{
    for (size_t i = 0; i < ARRAY_LEN(COMMANDS); i++) {
        pitem_t *it = item(&a->lv, COMMANDS[i].name, strlen(COMMANDS[i].name), 0, P_CMD);
        if (it)
            it->note = (uint32_t)COMMANDS[i].id;
    }
}

static void build_templates(app_t *a)
{
    index_t *ix = &a->v->ix;
    size_t fl = strlen(a->cfg.templates_folder);
    for (uint32_t i = 0; i < ix->nnotes; i++) {
        const note_t *N = &ix->notes[i];
        if (!(N->flags & NOTE_LIVE) || (N->flags & NOTE_ATTACH))
            continue;
        const char *p = idx_path(ix, N);
        if (N->path_len > fl + 1 && !memcmp(p, a->cfg.templates_folder, fl) && p[fl] == '/')
            item_note(&a->lv, ix, i, 0, P_TEMPLATE);
    }
}

static void start_mentions(app_t *a)
{
    lv_t *l = &a->lv;
    index_t *ix = &a->v->ix;
    const char *rel = nav_rel(a, a->doc);
    uint32_t me = rel ? idx_find(ix, rel) : IDX_NONE;
    if (me == IDX_NONE)
        return;
    const note_t *N = &ix->notes[me];
    const sym_t *ns = &ix->sym[N->name_sym];
    l->nt = 0;
    term_t *t = &l->t[l->nt++];
    t->kind = T_TEXT;
    t->n = ns->len < sizeof t->q ? ns->len : sizeof t->q - 1;
    memcpy(t->q, ix->str + ns->off, t->n);
    for (uint32_t i = 0; i < N->naliases && l->nt < SEARCH_TERMS; i++) {
        const sym_t *y = &ix->sym[N->aliases[i * 3 + 2]];
        t = &l->t[l->nt++];
        t->kind = T_TEXT;
        t->n = y->len < sizeof t->q ? y->len : sizeof t->q - 1;
        memcpy(t->q, ix->str + y->off, t->n);
    }
    l->job = 2;
    l->me = me;
    l->next = 0;
    l->running = 1;
}

void views_open(app_t *a, int mode)
{
    lv_t *l = &a->lv;
    if (!a->v && mode != LV_OUTLINE && mode != LV_PALETTE && mode != LV_DIFF && mode != LV_UNSAVED && mode != LV_THEMES) {
        set_msg(a, "This needs a vault.", 1);
        return;
    }
    l->mode = mode;
    l->qn = 0;
    l->running = 0;
    l->sel = l->top = l->nvis = l->found = 0;
    plist_clear(&l->all);
    a->comp.on = 0;
    switch (mode) {
    case LV_TAGS: build_tags(a); break;
    case LV_ORPHANS: build_orphans(a); break;
    case LV_BROKEN: build_broken(a); break;
    case LV_OUTLINE: build_outline(a); break;
    case LV_NEIGHBOURS: build_near(a); break;
    case LV_PALETTE: build_palette(a); break;
    case LV_TEMPLATES: build_templates(a); break;
    case LV_DIFF: build_diff(a); break;
    case LV_UNSAVED: build_unsaved(a); break;
    case LV_THEMES: build_themes(a); break;
    case LV_MENTIONS: start_mentions(a); break;
    case LV_TASKS:
        l->job = 1;
        l->me = IDX_NONE;
        l->next = 0;
        l->nt = 0;
        l->running = 1;
        break;
    default: break;
    }
    if (l->all.n == 0 && !l->running && mode != LV_SEARCH && mode != LV_PALETTE && mode != LV_REPORT)
        set_msg(a, "Nothing to show.", 0);
}

void views_close(app_t *a)
{
    a->lv.mode = LV_OFF;
    a->lv.running = 0;
}

static void run_command(app_t *a, int id)
{
    switch (id) {
    case CMD_FIND: find_open(a); break;
    case CMD_REPLACE: find_replace_open(a); break;
    case CMD_SEARCH: views_open(a, LV_SEARCH); break;
    case CMD_OPEN: nav_sw_open(a, SW_OPEN); break;
    case CMD_NEW: nav_sw_open(a, SW_NEW); break;
    case CMD_DAILY: views_daily(a); break;
    case CMD_OUTLINE: views_open(a, LV_OUTLINE); break;
    case CMD_NEAR: views_open(a, LV_NEIGHBOURS); break;
    case CMD_TAGS: views_open(a, LV_TAGS); break;
    case CMD_ORPHANS: views_open(a, LV_ORPHANS); break;
    case CMD_BROKEN: views_open(a, LV_BROKEN); break;
    case CMD_TASKS: views_open(a, LV_TASKS); break;
    case CMD_MENTIONS: views_open(a, LV_MENTIONS); break;
    case CMD_TEMPLATE:
        if (a->read.on) /* it goes into the text, so show the text */
            read_toggle(a);
        views_open(a, LV_TEMPLATES);
        break;
    case CMD_FILES: panels_toggle(a, 1); break;
    case CMD_LINKS: panels_toggle(a, 0); break;
    case CMD_PREVIEW:
        a->doc->ed.preview = !a->doc->ed.preview;
        set_msg(a, a->doc->ed.preview ? "preview" : "source", 0);
        break;
    case CMD_SAVE: doc_save_soon(a->doc); break;
    case CMD_QUIT: a->want_quit = 1; break;
    case CMD_HELP: guide_toggle(a); break;
    case CMD_READ: read_toggle(a); break;
    case CMD_THEME: views_open(a, LV_THEMES); break;
    case CMD_RENAME: nav_sw_open(a, SW_RENAME); break;
    case CMD_DELETE: nav_ask_delete(a); break;
    case CMD_UNSAVED: views_open(a, LV_UNSAVED); break;
    default: break;
    }
}

/* ---- templates -------------------------------------------------------- */

/* the common Moment.js tokens that Obsidian's date formats use */
static void moment(const char *f, size_t n, const struct tm *tm, sbuf_t *o)
{
    char b[16];
    for (size_t i = 0; i < n;) {
        size_t left = n - i;
        const char *p = f + i;
        int k = 0;
#define T(tok, fmt, val)                                         \
    if (!k && left >= sizeof tok - 1 && !memcmp(p, tok, sizeof tok - 1)) { \
        k = (int)sizeof tok - 1;                                 \
        snprintf(b, sizeof b, fmt, val);                         \
    }
        T("YYYY", "%04d", tm->tm_year + 1900)
        T("YY", "%02d", (tm->tm_year + 1900) % 100)
        T("MM", "%02d", tm->tm_mon + 1)
        T("DD", "%02d", tm->tm_mday)
        T("HH", "%02d", tm->tm_hour)
        T("mm", "%02d", tm->tm_min)
        T("ss", "%02d", tm->tm_sec)
        T("M", "%d", tm->tm_mon + 1)
        T("D", "%d", tm->tm_mday)
#undef T
        if (k) {
            sb_str(o, b);
            i += (size_t)k;
        } else {
            sb_put(o, p, 1);
            i++;
        }
    }
}

void tmpl_expand(const char *t, size_t n, const char *title, sbuf_t *o)
{
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    for (size_t i = 0; i < n;) {
        const char *q = i + 1 < n ? memmem(t + i, n - i, "{{", 2) : NULL;
        if (!q) {
            sb_put(o, t + i, n - i);
            return;
        }
        size_t a = (size_t)(q - t);
        sb_put(o, t + i, a - i);
        const char *e = memmem(t + a + 2, n - a - 2, "}}", 2);
        if (!e) {
            sb_put(o, t + a, n - a);
            return;
        }
        const char *v = t + a + 2;
        size_t vn = (size_t)(e - v);
        while (vn && *v == ' ') {
            v++;
            vn--;
        }
        while (vn && v[vn - 1] == ' ')
            vn--;
        if (vn == 5 && !strncasecmp(v, "title", 5))
            sb_str(o, title);
        else if (vn == 4 && !strncasecmp(v, "date", 4))
            moment("YYYY-MM-DD", 10, &tm, o);
        else if (vn == 4 && !strncasecmp(v, "time", 4))
            moment("HH:mm", 5, &tm, o);
        else if (vn > 5 && !strncasecmp(v, "date:", 5))
            moment(v + 5, vn - 5, &tm, o);
        else if (vn > 5 && !strncasecmp(v, "time:", 5))
            moment(v + 5, vn - 5, &tm, o);
        else
            sb_put(o, t + a, (size_t)(e - t) + 2 - a); /* unknown: left as it is */
        i = (size_t)(e - t) + 2;
    }
}

static void title_of(const app_t *a, char *out, size_t cap)
{
    const char *p = a->doc->path, *sl = strrchr(p, '/');
    snprintf(out, cap, "%.255s", sl ? sl + 1 : p);
    size_t n = strlen(out);
    if (n >= 3 && !strcasecmp(out + n - 3, ".md"))
        out[n - 3] = '\0';
}

static void insert_template(app_t *a, const char *rel)
{
    if (vault_read(a->v, rel) != 0) {
        set_msg(a, "Cannot read the template.", 1);
        return;
    }
    char title[NAME_MAX + 1];
    title_of(a, title, sizeof title);
    sbuf_t o = {0};
    tmpl_expand(a->v->rb.p ? a->v->rb.p : "", a->v->rb.len, title, &o);
    if (o.len)
        ed_insert(&a->doc->ed, o.p, o.len);
    sb_free(&o);
    a->follow = 1;
}

int views_daily_rel(const app_t *a, char *rel, size_t cap)
{
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char name[256], t[1024];
    if (!strftime(name, sizeof name, a->cfg.daily_format, &tm))
        return -1;
    if (a->cfg.daily_folder[0])
        snprintf(t, sizeof t, "%s/%s", a->cfg.daily_folder, name);
    else
        snprintf(t, sizeof t, "%s", name);
    return nav_safe_rel(t, strlen(t), rel, cap);
}

void views_daily(app_t *a)
{
    if (!a->v) {
        set_msg(a, "This needs a vault.", 1);
        return;
    }
    char rel[1024];
    if (views_daily_rel(a, rel, sizeof rel) != 0) {
        set_msg(a, "Invalid daily-format.", 1);
        return;
    }
    if (nav_create(a, rel, strlen(rel), NULL) != 0)
        return;
    const doc_t *d = a->doc;
    if (!d->disk.exists && !buf_len(&d->ed.b) && a->cfg.daily_template[0])
        insert_template(a, a->cfg.daily_template);
}

/* ---- keys ------------------------------------------------------------- */

static void activate(app_t *a)
{
    lv_t *l = &a->lv;
    if (l->sel >= l->nvis)
        return;
    pitem_t it = l->all.v[l->vis[l->sel]];
    index_t *ix = a->v ? &a->v->ix : NULL;
    switch (it.kind) {
    case P_CMD:
        views_close(a);
        run_command(a, (int)it.note);
        return;
    case P_HEADING:
        views_close(a);
        nav_goto_line(a, it.line);
        return;
    case P_TAG: {
        const sym_t *y = &ix->sym[it.note];
        char q[300];
        int k = snprintf(q, sizeof q, "tag:%.*s", (int)(y->len > 280 ? 280 : y->len), ix->str + y->off);
        views_open(a, LV_SEARCH);
        memcpy(l->q, q, (size_t)k);
        l->qn = (size_t)k;
        search_start(a);
        return;
    }
    case P_THEME:
        views_close(a);
        set_theme(a, (int)it.note);
        return;
    case P_DOC: {
        char b[PATH_MAX + 1];
        snprintf(b, sizeof b, "%.*s", (int)it.len, l->all.text.p + it.text);
        views_close(a);
        nav_open_path(a, b, (size_t)-1, 1);
        return;
    }
    case P_OUT_BROKEN: {
        char b[PATH_MAX];
        size_t n = it.len < sizeof b ? it.len : sizeof b - 1;
        memcpy(b, l->all.text.p + it.text, n);
        views_close(a);
        nav_create(a, b, n, NULL);
        return;
    }
    case P_TEMPLATE: {
        char rel[PATH_MAX];
        snprintf(rel, sizeof rel, "%s", idx_path(ix, &ix->notes[it.note]));
        views_close(a);
        insert_template(a, rel);
        return;
    }
    case P_NOTE:
    case P_BACK_NOTE:
    case P_BACK_LINE: {
        if (it.note == IDX_NONE || !(ix->notes[it.note].flags & NOTE_LIVE))
            return;
        char rel[PATH_MAX];
        snprintf(rel, sizeof rel, "%s", idx_path(ix, &ix->notes[it.note]));
        views_close(a);
        if (nav_open_rel(a, rel, NULL) == 0 && it.kind == P_BACK_LINE)
            nav_goto_line(a, it.line);
        return;
    }
    default:
        return;
    }
}

static void query_changed(app_t *a)
{
    lv_t *l = &a->lv;
    if (l->mode == LV_SEARCH)
        search_start(a);
    else if (filtered_mode(l->mode))
        refilter(l);
}

void views_key(app_t *a, int key, int mod)
{
    lv_t *l = &a->lv;
    size_t h = (size_t)app_text_rows(a);
    h = h > 1 ? h - 1 : 1;
    switch (key) {
    case KEY_ESC:
        views_close(a);
        return;
    case KEY_UP:
        if (l->sel)
            l->sel--;
        break;
    case KEY_DOWN:
        if (l->sel + 1 < l->nvis)
            l->sel++;
        break;
    case KEY_PGUP:
        l->sel = l->sel > h ? l->sel - h : 0;
        break;
    case KEY_PGDN:
        l->sel = l->sel + h < l->nvis ? l->sel + h : (l->nvis ? l->nvis - 1 : 0);
        break;
    case KEY_ENTER:
        activate(a);
        return;
    case KEY_BS:
        if (!l->qn) {
            views_close(a);
            return;
        }
        l->qn--;
        while (l->qn && (l->q[l->qn] & 0xc0) == 0x80)
            l->qn--;
        query_changed(a);
        return;
    case 21: /* Ctrl-U */
        l->qn = 0;
        query_changed(a);
        return;
    default:
        if (key >= 0x20 && key < 0x110000 && key != 0x7f && !mod) {
            char u[4];
            size_t n = utf8_encode((uint32_t)key, u);
            if (l->qn + n < sizeof l->q) {
                memcpy(l->q + l->qn, u, n);
                l->qn += n;
                query_changed(a);
            }
        }
        return;
    }
    if (l->sel < l->top)
        l->top = l->sel;
    else if (l->sel >= l->top + h)
        l->top = l->sel - h + 1;
}

void views_free(app_t *a)
{
    free(a->lv.all.v);
    sb_free(&a->lv.all.text);
    free(a->lv.vis);
    free(a->find.m);
}

/* ---- Ctrl-F ----------------------------------------------------------- */

static void find_compute(app_t *a)
{
    find_t *f = &a->find;
    buf_t *b = &a->doc->ed.b;
    f->nm = 0;
    f->rev = b->rev;
    f->idx = 0;
    if (!f->qn)
        return;
    size_t n = buf_len(b), p = 0, x, y;
    const char *t = buf_linear(b);
    while (f->nm < FIND_MAX && utf8_find(t, n, p, f->q, f->qn, &x, &y)) {
        if ((f->nm + 1) * 2 > f->cap) {
            size_t nc = f->cap ? f->cap * 2 : 256;
            size_t *m = realloc(f->m, nc * sizeof *m);
            if (!m)
                break;
            f->m = m;
            f->cap = nc;
        }
        f->m[f->nm * 2] = x;
        f->m[f->nm * 2 + 1] = y;
        f->nm++;
        p = y > x ? y : x + 1;
    }
}

static void find_show(app_t *a)
{
    find_t *f = &a->find;
    ed_t *e = &a->doc->ed;
    if (!f->nm) {
        ed_set_cursor(e, f->orig, 0);
    } else {
        ed_set_cursor(e, f->m[f->idx * 2], 0);
        ed_set_cursor(e, f->m[f->idx * 2 + 1], 1);
    }
    a->follow = 1;
}

/* the first match at or after the place the search began */
static void find_from_origin(find_t *f)
{
    f->idx = 0;
    for (size_t i = 0; i < f->nm; i++)
        if (f->m[i * 2] >= f->orig) {
            f->idx = i;
            return;
        }
}

void find_open(app_t *a)
{
    find_t *f = &a->find;
    size_t x, y;
    ed_t *e = &a->doc->ed;
    a->comp.on = 0;
    f->on = 1;
    f->rep = f->in_rep = 0;
    f->orig = ed_sel_range(e, &x, &y) ? x : e->cur;
    f->qn = 0;
    f->nm = 0;
    if (ed_sel_range(e, &x, &y) && y - x < sizeof f->q && buf_line_of(&e->b, x) == buf_line_of(&e->b, y)) {
        buf_copy(&e->b, x, y - x, f->q); /* the selection is what to look for */
        f->qn = y - x;
        find_compute(a);
        find_from_origin(f);
        find_show(a);
    }
}

void find_replace_open(app_t *a)
{
    find_open(a);
    a->find.rep = 1;
    a->find.in_rep = a->find.qn > 0; /* a selection is already the query */
}

static int find_writable(app_t *a)
{
    if (!a->doc->ed.readonly)
        return 1;
    a->find.on = 0;
    set_msg(a, "This note is read-only.", 1);
    return 0;
}

/* the current match becomes the replacement; on to the next one */
static void replace_one(app_t *a)
{
    find_t *f = &a->find;
    ed_t *e = &a->doc->ed;
    if (!f->nm || !find_writable(a))
        return;
    size_t x = f->m[f->idx * 2], y = f->m[f->idx * 2 + 1];
    ed_replace_range(e, x, y - x, f->r, f->rn, x + f->rn);
    f->orig = x + f->rn; /* not into what was just written */
    find_compute(a);
    find_from_origin(f);
    find_show(a);
}

/* every match, as one undo step; the search closes and tells how many */
static void replace_all(app_t *a)
{
    find_t *f = &a->find;
    ed_t *e = &a->doc->ed;
    if (!f->qn || !find_writable(a))
        return;
    size_t *m = NULL, nm = 0, cap = 0, n = buf_len(&e->b), p = 0, x, y;
    const char *t = buf_linear(&e->b);
    while (utf8_find(t, n, p, f->q, f->qn, &x, &y) && y > x) {
        if (nm * 2 + 2 > cap) {
            size_t nc = cap ? cap * 2 : 256, *nmv = realloc(m, nc * sizeof *m);
            if (!nmv) {
                free(m);
                set_msg(a, "Out of memory: nothing was replaced.", 1);
                return;
            }
            m = nmv;
            cap = nc;
        }
        m[nm * 2] = x;
        m[nm * 2 + 1] = y;
        nm++;
        p = y;
    }
    if (nm) {
        buf_group_begin(&e->b);
        for (size_t i = nm; i-- > 0;) /* from the end: the earlier offsets hold */
            ed_patch(e, m[i * 2], m[i * 2 + 1] - m[i * 2], f->r, f->rn);
        buf_group_end(&e->b);
        ed_set_cursor(e, m[0] + f->rn, 0);
    }
    free(m);
    f->on = 0;
    a->follow = 1;
    char msg[64];
    snprintf(msg, sizeof msg, nm == 1 ? "Replaced 1 match." : "Replaced %zu matches.", nm);
    set_msg(a, msg, 0);
}

/* typing into the replace field */
static void rep_key(find_t *f, int key, int mod)
{
    if (key == KEY_BS) {
        if (!f->rn)
            return;
        f->rn--;
        while (f->rn && (f->r[f->rn] & 0xc0) == 0x80)
            f->rn--;
    } else if (key == 21) { /* Ctrl-U */
        f->rn = 0;
    } else if (key >= 0x20 && key < 0x110000 && key != 0x7f && !mod) {
        char u[4];
        size_t n = utf8_encode((uint32_t)key, u);
        if (f->rn + n < sizeof f->r) {
            memcpy(f->r + f->rn, u, n);
            f->rn += n;
        }
    }
}

void find_key(app_t *a, int key, int mod)
{
    find_t *f = &a->find;
    ed_t *e = &a->doc->ed;
    if (f->rev != e->b.rev)
        find_compute(a);
    if ((key == 9 && !mod) || key == KEY_BTAB) { /* Tab: between the two fields */
        f->in_rep = f->rep ? !f->in_rep : 1;
        f->rep = 1;
        return;
    }
    if (key == 18 && !mod) { /* Ctrl-R */
        f->rep = f->in_rep = 1;
        return;
    }
    if (key == 26 && !mod) { /* Ctrl-Z: a replacement taken back */
        ed_undo(e);
        find_compute(a);
        find_from_origin(f);
        find_show(a);
        return;
    }
    if (f->rep && key == 1 && !mod) { /* Ctrl-A */
        replace_all(a);
        return;
    }
    if (f->in_rep && key == KEY_ENTER) {
        replace_one(a);
        return;
    }
    if (f->in_rep && (key == KEY_BS || key == 21 || (key >= 0x20 && key < 0x110000 && key != 0x7f && !mod))) {
        rep_key(f, key, mod);
        return;
    }
    switch (key) {
    case KEY_ESC: {
        size_t x, y;
        f->on = 0;
        if (ed_sel_range(e, &x, &y))
            ed_set_cursor(e, x, 0);
        a->follow = 1;
        return;
    }
    case KEY_ENTER:
    case KEY_DOWN:
    case 6: /* Ctrl-F */
        if (f->nm) {
            f->idx = (f->idx + 1) % f->nm;
            find_show(a);
        }
        return;
    case KEY_UP:
        if (f->nm) {
            f->idx = (f->idx + f->nm - 1) % f->nm;
            find_show(a);
        }
        return;
    case KEY_BS:
        if (!f->qn)
            return;
        f->qn--;
        while (f->qn && (f->q[f->qn] & 0xc0) == 0x80)
            f->qn--;
        break;
    case 21:
        f->qn = 0;
        break;
    default:
        if (key >= 0x20 && key < 0x110000 && key != 0x7f && !mod) {
            char u[4];
            size_t n = utf8_encode((uint32_t)key, u);
            if (f->qn + n >= sizeof f->q)
                return;
            memcpy(f->q + f->qn, u, n);
            f->qn += n;
            break;
        }
        return;
    }
    find_compute(a);
    find_from_origin(f);
    find_show(a);
}

int find_at(const app_t *a, size_t off)
{
    const find_t *f = &a->find;
    if (!f->on || !f->nm || f->rev != a->doc->ed.b.rev)
        return 0;
    size_t lo = 0, hi = f->nm;
    while (lo < hi) {
        size_t m = lo + (hi - lo) / 2;
        if (f->m[m * 2 + 1] <= off)
            lo = m + 1;
        else
            hi = m;
    }
    return lo < f->nm && off >= f->m[lo * 2];
}
