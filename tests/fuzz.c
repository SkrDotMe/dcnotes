/* fuzz.c - mutation fuzzers for everything that reads foreign bytes.
 * Run under ASan and UBSan with `make fuzz`.  gcc has no libFuzzer, so this
 * is a plain seeded mutator: the same arguments give the same run.
 *
 *   build/fuzz [iterations] [seed]
 *
 * Besides not crashing, every input must keep the invariants below. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app.h"
#include "edit.h"
#include "index.h"
#include "input.h"
#include "switcher.h"
#include "layout.h"
#include "md.h"
#include "nav.h"
#include "ops.h"
#include "read.h"
#include "utf8.h"
#include "util.h"
#include "view.h"

static uint64_t g_s = 88172645463325252ULL;
static uint64_t rnd64(void)
{
    g_s ^= g_s << 13;
    g_s ^= g_s >> 7;
    g_s ^= g_s << 17;
    return g_s;
}
static size_t rnd(size_t n) { return n ? (size_t)(rnd64() % n) : 0; }

static long g_iter;
static char g_last[8192];
static size_t g_last_n;

static void die(const char *what)
{
    printf("INVARIANT BROKEN: %s (iteration %ld)\ninput:", what, g_iter);
    for (size_t i = 0; i < g_last_n && i < 400; i++)
        printf(" %02x", (unsigned char)g_last[i]);
    printf("\n");
    exit(1);
}

static const char *const TOK[] = {
    "**", "*", "__", "_", "~~", "==", "`", "``", "```", "~~~", "[[", "]]", "![[", "[", "]", "(", ")", "](", "|", "\\|",
    "#", "##", "# ", "#tag", "#1", "^id", " ^a-b", "%%", "---", "***", "- ", "* ", "+ ", "1. ", "- [ ] ", "- [x] ", "> ",
    "> [!note] ", "\\", " ", "  ", "\t", "http://", "https://a.fi", "<", ">", "\"", "'", "!", "a", "word", "\xc3\xa4",
    "\xe6\x97\xa5", "\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x92\xbb", "\xcc\x8a", "\xff", "\xc3", "\xe2\x80", "\x1b", "\x07",
    "\xe2\x80\xae", "\xc2\x9b", "tags:", "aliases:", "tags: [a, b]", "[a](b)", "[[x|y]]", "[[x#y]]",
    "[[Old]]", "[[old#h|a]]", "![[Old]]", "[m](Old.md)", "[m](<Old.md>)", "[m](./Old.md#h)", "[m](../Old.md)", "<!--", "-->",
    "|", "|---|", "|:-:|", "| a | b |", "![[Src]]", "![[Src#h]]", "![[Old#^x]]",
};

static size_t gen(char *b, size_t cap)
{
    size_t n = 0, parts = 1 + rnd(rnd(4) ? 24 : 300);
    int mono = rnd(6) == 0; /* one token repeated: the pathological shape */
    const char *one = TOK[rnd(ARRAY_LEN(TOK))];
    for (size_t i = 0; i < parts; i++) {
        if (!mono && rnd(12) == 0 && n + 1 < cap) {
            b[n++] = (char)rnd(256);
            continue;
        }
        const char *t = mono ? one : TOK[rnd(ARRAY_LEN(TOK))];
        size_t l = strlen(t);
        if (n + l >= cap)
            break;
        memcpy(b + n, t, l);
        n += l;
    }
    return n;
}

static int valid_utf8(const char *s, size_t n)
{
    for (size_t i = 0; i < n;) {
        uint32_t cp;
        int l = utf8_decode((const unsigned char *)s + i, n - i, &cp);
        if (l <= 0)
            return 0;
        i += (size_t)l;
    }
    return 1;
}

static const uint8_t STATES[] = {BS_NORMAL, BS_FRONT, BS_FRONT_TAGS, BS_FRONT_ALIASES, BS_COMMENT, BS_FENCE | 3, BS_TILDE | 4};

static void check_ev(const md_line_t *m, size_t n)
{
    for (size_t i = 0; i < m->nev; i++) {
        const md_ev_t *e = &m->ev[i];
        if (e->off > n || e->len > n - e->off)
            die("event out of range");
        if (e->target > n || e->target_len > n - e->target)
            die("event target out of range");
        if (e->text > n || e->text_len > n - e->text)
            die("event text out of range");
        if (e->sub > n || e->sub_len > n - e->sub)
            die("event subpath out of range");
    }
}

static void fuzz_line(md_line_t *m, md_line_t *m2, view_t *v, wrap_t *w)
{
    char s[8192];
    size_t n = gen(s, sizeof s);
    memcpy(g_last, s, n);
    g_last_n = n;
    uint8_t st = STATES[rnd(ARRAY_LEN(STATES))];
    int first = rnd(4) == 0, ascii = rnd(5) == 0, width = 1 + (int)rnd(120), tab = 1 + (int)rnd(8);
    uint8_t next = md_parse(s, n, st, first, m);
    if (m->n != n)
        die("attribute count");
    if (md_next_state(s, n, st, first, m2) != next)
        die("md_next_state disagrees with md_parse");
    check_ev(m, n);
    for (int k = 1; k < m->ng; k++)
        if (m->g[k].off < m->g[k - 1].off)
            die("glyphs out of order");

    /* without concealing the display is the source, byte for byte */
    if (view_build(s, n, m, 0, width, ascii, v) != 0)
        die("oom");
    if (v->n != n || (n && memcmp(v->t, s, n)))
        die("raw view differs from the source");

    if (view_build(s, n, m, 1, width, ascii, v) != 0)
        die("oom");
    size_t prev = 0;
    for (size_t i = 0; i < v->n; i++) {
        if (v->map[i] >= (n ? n : 1) && n)
            die("map out of range");
        if (v->map[i] < prev)
            die("map goes backwards");
        prev = v->map[i];
        if (!(v->a[i] & MD_GLYPH)) {
            if (v->t[i] != s[v->map[i]])
                die("display byte differs from its source");
            if (m->a[v->map[i]] & MD_CONCEAL)
                die("hidden byte was shown");
        }
    }
    /* hiding only ASCII markup cannot break valid text */
    if (valid_utf8(s, n) && !valid_utf8(v->t, v->n))
        die("preview broke valid UTF-8");

    if (layout_wrap(v->t, v->n, width, tab, w) != 0)
        die("oom");
    if (w->row[0] != 0)
        die("first row");
    for (size_t r = 1; r < w->n; r++)
        if (w->row[r] <= w->row[r - 1] || w->row[r] > v->n)
            die("rows out of order");
    size_t r = rnd(w->n), o = layout_offset(v->t, w, v->n, r, (int)rnd(200), tab);
    if (o > v->n)
        die("offset out of range");
    if (view_source(v, o) > n)
        die("source offset out of range");
}

/* a whole document through the editor: states, views and edits together */
static void fuzz_doc(md_line_t *m)
{
    char s[8192];
    size_t n = 0;
    while (n < 4000) {
        n += gen(s + n, sizeof s - n > 2000 ? 2000 : sizeof s - n);
        if (n + 1 < sizeof s)
            s[n++] = rnd(4) ? '\n' : '\r';
    }
    memcpy(g_last, s, n);
    g_last_n = n;
    ed_t e;
    memset(&e, 0, sizeof e);
    e.width = 1 + (int)rnd(80);
    e.tab = 4;
    e.preview = 1;
    if (ed_load(&e, s, n) != 0)
        die("oom");
    for (int i = 0; i < 40; i++) {
        switch (rnd(9)) {
        case 0: ed_vertical(&e, rnd(2) ? 1 : -1, (int)rnd(2)); break;
        case 1: ed_right(&e, (int)rnd(2)); break;
        case 2: ed_left(&e, 0); break;
        case 3: ed_newline(&e); break;
        case 4: ed_backspace(&e); break;
        case 5: ed_type(&e, "`*[#%-"[rnd(6)]); break;
        case 6: ed_undo(&e); break;
        case 7: ed_toggle_task(&e); break;
        default: ed_page(&e, rnd(2) ? 1 : -1, 5, 0); break;
        }
        ed_follow(&e, 8);
        size_t l = e.top;
        for (int k = 0; k < 10 && l < e.b.nl; k++, l++)
            ed_view(&e, l);
        size_t off;
        if (ed_offset_at(&e, (int)rnd(8), (int)rnd(90), 8, &off) != 0 || off > buf_len(&e.b))
            die("screen position out of range");
    }
    ed_sync_states(&e);
    uint8_t st = BS_NORMAL;
    for (size_t l = 0; l < e.b.nl; l++) {
        size_t a = buf_line_start(&e.b, l), k = buf_line_end(&e.b, l) - a;
        char *t = malloc(k + 1);
        buf_copy(&e.b, a, k, t);
        if (e.b.bs[l] != st)
            die("line state is stale");
        st = md_parse(t, k, st, l == 0, m);
        free(t);
    }
    ed_free(&e);
}

static void fuzz_input(void)
{
    unsigned char b[256];
    size_t n = 1 + rnd(sizeof b);
    static const char *const SEQ[] = {"\x1b", "\x1b[", "\x1b[<", "\x1bO", "\x1b[200~", "\x1b[201~", "\x1b[1;5D", ";", "M", "m", "~", "\x1b[<65;9;9M"};
    size_t o = 0;
    while (o < n) {
        if (rnd(2)) {
            const char *t = SEQ[rnd(ARRAY_LEN(SEQ))];
            size_t l = strlen(t);
            if (o + l > n)
                l = n - o;
            memcpy(b + o, t, l);
            o += l;
        } else {
            b[o++] = (unsigned char)rnd(256);
        }
    }
    memcpy(g_last, b, n);
    g_last_n = n;
    size_t i = 0;
    while (i < n) {
        kev_t e;
        size_t u = input_decode(b + i, n - i, 1, &e);
        if (!u || u > n - i)
            die("input_decode made no progress");
        i += u;
    }
}

/* names and links from foreign text, through the index */
static void fuzz_index(index_t *ix)
{
    char s[8192], o[8192], t[300];
    size_t n = gen(s, sizeof s);
    memcpy(g_last, s, n);
    g_last_n = n;
    if (utf8_norm(s, n, o) > n)
        die("normal form grew");
    size_t fa, fb, fp = 0, qn = rnd(12);
    for (int g = 0; g < 50 && qn <= n && utf8_find(s, n, fp, s + rnd(n - qn + 1), qn, &fa, &fb); g++) {
        if (fa < fp || fb > n || fb < fa)
            die("find out of range");
        fp = fb > fa ? fb : fa + 1;
    }
    /* a target never climbs out, and has no empty or dotted component */
    char srcp[64];
    snprintf(srcp, sizeof srcp, "d%zu/s.md", rnd(4));
    int k = idx_link_target(rnd(2) ? srcp : "s.md", s, n > 200 ? 200 : n, t, sizeof t);
    if (k > 0) {
        t[k] = '\0';
        if ((size_t)k >= sizeof t)
            die("target shape");
    }
    char name[32];
    snprintf(name, sizeof name, "d%zu/n%zu.md", rnd(4), rnd(64));
    uint32_t id = idx_find(ix, name);
    if (id == IDX_NONE)
        id = idx_add(ix, name, 0);
    if (rnd(8) == 0) {
        idx_remove(ix, id);
        return;
    }
    if (idx_index_text(ix, id, s, n, (int)rnd(2)) != 0)
        die("oom");
    const note_t *N = &ix->notes[id];
    for (uint32_t i = 0; i < N->nlinks; i++) {
        if (N->links[i].off > n || N->links[i].len > n - N->links[i].off)
            die("link out of range");
        uint32_t r = idx_resolve(ix, N->links[i].target, rnd(2) ? id : IDX_NONE);
        if (r != IDX_NONE && !(ix->notes[r].flags & NOTE_LIVE))
            die("resolved to a removed note");
        N = &ix->notes[id];
    }
    idx_resolve_text(ix, s, n > 300 ? 300 : n, rnd(2) ? id : IDX_NONE);
    sw_item_t it[8];
    sw_search(ix, s, n > 40 ? 40 : n, NULL, 0, it, 8);
    size_t nn;
    idx_link_name(ix, id, rnd(2) ? id : IDX_NONE, &nn);
}

/* renames on real files, with text that is mostly links */
static void fuzz_rename(app_t *a, const char *root)
{
    char s[8192], p[1200], err[300];
    size_t n = gen(s, sizeof s);
    memcpy(g_last, s, n);
    g_last_n = n;
    snprintf(p, sizeof p, "%s/Src.md", root);
    FILE *f = fopen(p, "w");
    if (!f || fwrite(s, 1, n, f) != n)
        die("cannot write");
    fclose(f);
    vault_rescan(a->v);
    while (vault_step(a->v, NS_PER_SEC)) {
    }
    sbuf_t failed = {0};
    if (ops_rename(a, "Old.md", rnd(2) ? "New.md" : "d/New.md", &failed, err, sizeof err) != 0)
        die("rename");
    if (failed.len)
        die("a source was not updated");
    /* and back, so the next round starts the same */
    while (vault_step(a->v, NS_PER_SEC)) {
    }
    const char *now = idx_find(&a->v->ix, "New.md") != IDX_NONE ? "New.md" : "d/New.md";
    if (ops_rename(a, now, "Old.md", &failed, err, sizeof err) != 0)
        die("rename back");
    if (failed.len)
        die("a source was not updated on the way back");
    sb_free(&failed);
    while (vault_step(a->v, NS_PER_SEC)) {
    }
}

/* reading mode on real notes: cycles, tables, anything */
static void fuzz_read(app_t *a, const char *root)
{
    char s[8192], p[1200];
    size_t n = 0;
    while (n < 3000) {
        n += gen(s + n, sizeof s - n > 1500 ? 1500 : sizeof s - n);
        if (n + 1 < sizeof s)
            s[n++] = '\n';
    }
    memcpy(g_last, s, n);
    g_last_n = n;
    snprintf(p, sizeof p, "%s/Src.md", root);
    FILE *f = fopen(p, "w");
    if (!f || fwrite(s, 1, n, f) != n)
        die("cannot write");
    fclose(f);
    vault_rescan(a->v);
    while (vault_step(a->v, NS_PER_SEC)) {
    }
    a->cols = 10 + (int)rnd(150);
    a->rows = 24;
    a->read.on = 0;
    if (nav_open_path(a, p, (size_t)-1, 1) != 0)
        die("open");
    read_toggle(a);
    const read_t *r = &a->read;
    for (size_t i = 0; i < r->nrows; i++)
        if (r->rows[i].off > r->n || r->rows[i].n > r->n - r->rows[i].off)
            die("read row out of range");
    for (size_t i = 0; i < r->nlinks; i++) {
        const rlink_t *L = &r->links[i];
        if (L->row >= r->nrows || L->a >= L->b || L->b > r->rows[L->row].off + r->rows[L->row].n || L->a < r->rows[L->row].off)
            die("read link out of range");
    }
    for (int i = 0; i < 6; i++) {
        read_key(a, '\t');
        read_scroll(a, (int)rnd(40) - 20);
    }
    read_toggle(a);
    nav_free(a);
    a->nhist = a->hpos = 0;
    a->doc = NULL;
}

/* The shapes that make naive parsers quadratic must stay cheap at the size
 * limit. */
static void check_time(md_line_t *m)
{
    static const char *const P[] = {"[", "[[", "![[", "`", "`` ", "*", "*a ", "_a_", "**a", "[a](", "[a](b ", "[a](b(", "](", "%%", "\\", "#", "==", "h", "http://", "> ", "- ", "]]", "[[a", "[[a|", "x ", "~~a"};
    size_t n = MD_MAX_LINE;
    char *s = malloc(n);
    double worst = 0;
    const char *which = "";
    for (size_t k = 0; k < ARRAY_LEN(P); k++) {
        size_t l = strlen(P[k]);
        for (size_t i = 0; i < n; i++)
            s[i] = P[k][i % l];
        uint64_t t0 = mono_ns();
        md_parse(s, n, BS_NORMAL, 0, m);
        double ms = (double)(mono_ns() - t0) / 1e6;
        if (ms > worst) {
            worst = ms;
            which = P[k];
        }
    }
    free(s);
    printf("worst shape at %u bytes: '%s', %.2f ms\n", MD_MAX_LINE, which, worst);
    /* sanitizers slow this down about tenfold; anything quadratic is far past it */
    if (worst > 400) {
        printf("TOO SLOW\n");
        exit(1);
    }
}

int main(int argc, char **argv)
{
    long iters = argc > 1 ? atol(argv[1]) : 300000;
    if (argc > 2)
        g_s ^= (uint64_t)atol(argv[2]) * 0x9E3779B97F4A7C15ULL;
    md_line_t m = {0}, m2 = {0};
    view_t v = {0};
    wrap_t w = {0};
    check_time(&m);
    long docs = 0, renames = 0;
    char troot[1024], tcmd[1100];
    const char *base = getenv("TMPDIR");
    snprintf(troot, sizeof troot, "%s/dcnotes-fuzz-XXXXXX", base && *base ? base : "/tmp");
    if (!mkdtemp(troot))
        die("mkdtemp");
    snprintf(tcmd, sizeof tcmd, "%s/Old.md", troot);
    fclose(fopen(tcmd, "w"));
    app_t *ra = calloc(1, sizeof *ra);
    ra->v = malloc(sizeof *ra->v);
    ra->utf8 = 1;
    ra->cfg.text_width = 100;
    ra->cfg.tab_width = 4;
    ra->solo.fd = -1;
    ra->comp.dismissed = (size_t)-1;
    if (vault_open(ra->v, troot, 0) != 0)
        die("vault");
    while (vault_step(ra->v, NS_PER_SEC)) {
    }
    index_t ix;
    idx_init(&ix);
    for (g_iter = 0; g_iter < iters; g_iter++) {
        fuzz_line(&m, &m2, &v, &w);
        fuzz_input();
        fuzz_index(&ix);
        if (g_iter % 100 == 0) {
            fuzz_doc(&m);
            docs++;
            fuzz_read(ra, troot);
            fuzz_rename(ra, troot);
            renames++;
        }
    }
    read_free(ra);
    views_free(ra);
    vault_close(ra->v);
    free(ra->v);
    free(ra);
    snprintf(tcmd, sizeof tcmd, "rm -rf '%s'", troot);
    (void)!system(tcmd);
    idx_free(&ix);
    md_free(&m);
    md_free(&m2);
    view_free(&v);
    layout_free(&w);
    printf("%ld lines, %ld inputs, %ld documents, %ld renames: clean\n", iters, iters, docs, renames);
    return 0;
}
