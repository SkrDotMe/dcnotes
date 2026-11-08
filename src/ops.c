/* ops.c - renaming and deleting.
 *
 * A rename rewrites the links first and renames the file last.  Several
 * files cannot change atomically, so this order is chosen for what an
 * interruption leaves behind: every file is whole, and a link that has not
 * been updated yet is an ordinary broken link that the list of them shows.
 *
 * Each source is parsed again here, because the offsets in the index may be
 * old.  That also keeps code blocks untouched.  Files go through the same
 * save as editing: conflict check, backup, atomic replace. */
#include "ops.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nav.h"

#define F_MD    1  /* [text](dest): percent-encoded, with its .md      */
#define F_ANGLE 2  /* <dest>: spaces stay as they are                  */
#define F_OUT   4  /* a relative link out of the note being moved      */

typedef struct {
    uint32_t off, len, out;
    uint8_t  flags;
} hit_t;

typedef struct {
    uint32_t src;
    char    *text;
    size_t   n;
    hit_t   *h;
    size_t   nh, cap;
} source_t;

typedef struct {
    source_t *v;
    size_t    n, cap;
} sources_t;

static int ends_md(const char *s, size_t n) { return n >= 3 && !strncasecmp(s + n - 3, ".md", 3); }

int ops_new_path(const app_t *a, const char *old_rel, const char *name, size_t n, char *out, size_t cap)
{
    (void)a;
    while (n && name[n - 1] == ' ')
        n--;
    while (n && *name == ' ') {
        name++;
        n--;
    }
    int note = ends_md(old_rel, strlen(old_rel));
    if (!n || n + 4 >= cap || name[0] == '/')
        return -1;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c == 0x7f || strchr("\\:[]|#^", c) || ((i == 0 || name[i - 1] == '/') && c == '.'))
            return -1;
        if (c == '/' && (i + 1 == n || name[i + 1] == '/'))
            return -1;
    }
    memcpy(out, name, n);
    out[n] = '\0';
    if (note && !ends_md(out, n))
        memcpy(out + n, ".md", 4);
    return 0;
}

static source_t *new_source(sources_t *ss, uint32_t src)
{
    if (ss->n == ss->cap) {
        size_t nc = ss->cap ? ss->cap * 2 : 32;
        source_t *v = realloc(ss->v, nc * sizeof *v);
        if (!v)
            return NULL;
        ss->v = v;
        ss->cap = nc;
    }
    source_t *s = &ss->v[ss->n++];
    memset(s, 0, sizeof *s);
    s->src = src;
    return s;
}

static int add_hit(source_t *s, hit_t h)
{
    if (s->nh == s->cap) {
        size_t nc = s->cap ? s->cap * 2 : 16;
        hit_t *v = realloc(s->h, nc * sizeof *v);
        if (!v)
            return -1;
        s->h = v;
        s->cap = nc;
    }
    s->h[s->nh++] = h;
    return 0;
}

static void free_sources(sources_t *ss)
{
    for (size_t i = 0; i < ss->n; i++) {
        free(ss->v[i].text);
        free(ss->v[i].h);
    }
    free(ss->v);
    memset(ss, 0, sizeof *ss);
}

static doc_t *open_doc(app_t *a, const char *rel)
{
    for (int i = 0; i < a->ndocs; i++) {
        const char *r = nav_rel(a, a->docs[i]);
        if (r && !strcmp(r, rel))
            return a->docs[i];
    }
    return NULL;
}

/* find what has to change in one source, against the index as it still is */
static int scan_source(app_t *a, source_t *s, uint32_t old, int moved)
{
    index_t *ix = &a->v->ix;
    char src[PATH_MAX];
    snprintf(src, sizeof src, "%s", idx_path(ix, &ix->notes[s->src]));
    const doc_t *d = open_doc(a, src);
    size_t n;
    if (d) {
        n = buf_len(&d->ed.b);
        s->text = malloc(n + 1);
        if (!s->text)
            return -1;
        buf_copy(&d->ed.b, 0, n, s->text);
    } else {
        if (vault_read(a->v, src) != 0)
            return -1;
        n = a->v->rb.len;
        s->text = malloc(n + 1);
        if (!s->text)
            return -1;
        if (n)
            memcpy(s->text, a->v->rb.p, n);
    }
    s->n = n;
    const char *t = s->text;
    md_line_t *m = &ix->ml;
    uint8_t st = BS_NORMAL;
    size_t p = 0;
    int first = 1;
    for (;;) {
        const char *q = n > p ? memchr(t + p, '\n', n - p) : NULL;
        size_t e = q ? (size_t)(q - t) : n, len = e - p;
        if (len && q && t[p + len - 1] == '\r')
            len--;
        const char *line = n ? t + p : "";
        st = md_parse(line, len, st, first, m);
        first = 0;
        for (size_t k = 0; k < m->nev; k++) {
            const md_ev_t *v = &m->ev[k];
            if (v->kind > MD_EV_IMAGE || !v->target_len)
                continue;
            char tb[4096];
            const char *raw;
            size_t rawn;
            if (!idx_event_target(src, v, line, tb, sizeof tb, &raw, &rawn) || !rawn)
                continue;
            uint32_t to = idx_resolve_text(ix, raw, rawn, s->src);
            if (to == IDX_NONE)
                continue;
            size_t tl = v->target_len;
            const char *tt = line + v->target;
            int md = v->kind == MD_EV_LINK || v->kind == MD_EV_IMAGE;
            if (md) { /* the #fragment is not part of the path */
                const char *h = memchr(tt, '#', tl);
                if (h)
                    tl = (size_t)(h - tt);
            }
            int rel = tt[0] == '.' && tl >= 2 && (tt[1] == '/' || (tt[1] == '.' && tl >= 3 && tt[2] == '/'));
            hit_t h = {(uint32_t)p + v->target, (uint32_t)tl, to, 0};
            if (to == old) {
                h.flags = 0;
            } else if (s->src == old && moved && rel) {
                h.flags = F_OUT;
            } else {
                continue;
            }
            if (md)
                h.flags |= F_MD;
            if (md && v->target && line[v->target - 1] == '<')
                h.flags |= F_ANGLE;
            if (add_hit(s, h) != 0)
                return -1;
        }
        if (!q)
            break;
        p = e + 1;
    }
    return 0;
}

static int collect(app_t *a, uint32_t old, int moved, sources_t *ss)
{
    index_t *ix = &a->v->ix;
    for (uint32_t i = 0; i < ix->nnotes; i++) {
        const note_t *N = &ix->notes[i];
        if (!(N->flags & NOTE_LIVE) || (N->flags & NOTE_ATTACH))
            continue;
        int want = i == old && moved && N->nlinks;
        for (uint32_t k = 0; k < N->nlinks && !want; k++)
            want = idx_resolve(ix, N->links[k].target, i) == old;
        if (!want)
            continue;
        source_t *s = new_source(ss, i);
        if (!s || scan_source(a, s, old, moved) != 0)
            return -1;
    }
    return 0;
}

int ops_plan(app_t *a, const char *old_rel, ops_plan_t *p)
{
    index_t *ix = &a->v->ix;
    uint32_t old = idx_find(ix, old_rel);
    memset(p, 0, sizeof *p);
    if (old == IDX_NONE)
        return -1;
    sources_t ss = {0};
    int rc = collect(a, old, 0, &ss);
    for (size_t i = 0; rc == 0 && i < ss.n; i++)
        if (ss.v[i].nh) {
            p->sources++;
            p->links += (int)ss.v[i].nh;
        }
    free_sources(&ss);
    return rc;
}

static size_t folder_len(const char *rel)
{
    const char *sl = strrchr(rel, '/');
    return sl ? (size_t)(sl - rel) + 1 : 0;
}

/* parentheses may stay in a destination as long as they are balanced */
static int parens_balance(const char *t, size_t n)
{
    int depth = 0;
    for (size_t i = 0; i < n && depth >= 0; i++)
        depth += (t[i] == '(') - (t[i] == ')');
    return depth == 0;
}

static void put_target(sbuf_t *o, const char *t, size_t n, int flags)
{
    if (!(flags & F_MD) || (flags & F_ANGLE)) {
        sb_put(o, t, n);
        return;
    }
    int bal = parens_balance(t, n);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)t[i];
        if (c == ' ' || c == '%' || c == '#' || (!bal && (c == '(' || c == ')'))) {
            char b[4];
            snprintf(b, sizeof b, "%%%02X", c);
            sb_str(o, b);
        } else {
            sb_put(o, t + i, 1);
        }
    }
}

/* What the link is written as after the rename: the shortest name that
 * reaches the note, as Obsidian writes it.  A relative path does not stay
 * relative. */
static void new_text(app_t *a, const hit_t *h, uint32_t src, uint32_t nw, char *out, size_t cap)
{
    index_t *ix = &a->v->ix;
    uint32_t to = h->flags & F_OUT ? h->out : nw;
    size_t n;
    const char *name = idx_link_name(ix, to, src, &n);
    int note = !(ix->notes[to].flags & NOTE_ATTACH);
    snprintf(out, cap, "%.*s%s", (int)n, name, note && (h->flags & F_MD) ? ".md" : "");
}

static int cmp_hit(const void *a, const void *b)
{
    const hit_t *x = a, *y = b;
    return (x->off > y->off) - (x->off < y->off);
}

static int write_closed(app_t *a, const char *rel, const char *text, size_t n, const char *orig, size_t orig_n)
{
    char full[PATH_MAX + 1];
    if ((size_t)snprintf(full, sizeof full, "%s/%s", a->v->root, rel) >= sizeof full)
        return -1;
    fid_t f;
    if (save_stat(full, &f) != 0 || !f.exists)
        return -1;
    f.hash = save_hash(SAVE_HASH_INIT, orig, orig_n);
    buf_t b;
    memset(&b, 0, sizeof b);
    if (buf_load(&b, text, n) != 0)
        return -1;
    save_job_t j;
    save_res_t r;
    memset(&r, 0, sizeof r);
    int rc = -1;
    if (save_start(&j, &b, full, &f, a->backup[0] ? SAVE_BACKUP : 0, a->backup, 0) == 0) {
        save_wait(&j, &r);
        rc = r.status == SAVE_OK ? 0 : -1;
    }
    buf_free(&b);
    return rc;
}

/* apply one source: an open note through its buffer, as one undo step */
static int apply_source(app_t *a, source_t *s, const char *src_rel, uint32_t src_now, uint32_t nw)
{
    qsort(s->h, s->nh, sizeof *s->h, cmp_hit);
    doc_t *d = open_doc(a, src_rel);
    char t[PATH_MAX + 8];
    sbuf_t enc = {0};
    int rc = 0;
    if (d) {
        ed_t *e = &d->ed;
        if (e->readonly)
            return -1;
        buf_group_begin(&e->b);
        for (size_t i = s->nh; i-- > 0;) {
            new_text(a, &s->h[i], src_now, nw, t, sizeof t);
            enc.len = 0;
            put_target(&enc, t, strlen(t), s->h[i].flags);
            ed_patch(e, s->h[i].off, s->h[i].len, enc.p ? enc.p : "", enc.len);
        }
        buf_group_end(&e->b);
        sb_free(&enc);
        doc_changed(d, mono_ns());
        return doc_flush(d, mono_ns(), 0);
    }
    sbuf_t o = {0};
    size_t p = 0;
    for (size_t i = 0; i < s->nh; i++) {
        const hit_t *h = &s->h[i];
        if (sb_put(&o, s->text + p, h->off - p) != 0)
            rc = -1;
        new_text(a, h, src_now, nw, t, sizeof t);
        put_target(&o, t, strlen(t), h->flags);
        p = h->off + h->len;
    }
    if (sb_put(&o, s->text + p, s->n - p) != 0)
        rc = -1;
    if (rc == 0)
        rc = write_closed(a, src_rel, o.p ? o.p : "", o.len, s->text, s->n);
    sb_free(&o);
    return rc;
}

static void make_parents(int rootfd, const char *rel)
{
    char p[PATH_MAX];
    snprintf(p, sizeof p, "%s", rel);
    for (char *s = p; (s = strchr(s, '/')); s++) {
        *s = '\0';
        (void)!mkdirat(rootfd, p, 0777);
        *s = '/';
    }
}

static int move_file(int rootfd, const char *from, const char *to)
{
    int r = renameat2(rootfd, from, rootfd, to, RENAME_NOREPLACE);
    if (r != 0 && (errno == EINVAL || errno == ENOSYS)) {
        if (faccessat(rootfd, to, F_OK, AT_SYMLINK_NOFOLLOW) == 0) {
            errno = EEXIST;
            return -1;
        }
        r = renameat(rootfd, from, rootfd, to);
    }
    return r;
}

int ops_rename(app_t *a, const char *old_rel, const char *new_rel, sbuf_t *failed, char *err, size_t cap)
{
    index_t *ix = &a->v->ix;
    uint64_t now = mono_ns();
    char from[PATH_MAX], to[PATH_MAX];
    snprintf(from, sizeof from, "%s", old_rel);
    snprintf(to, sizeof to, "%s", new_rel);
    uint32_t old = idx_find(ix, from);
    if (old == IDX_NONE) {
        snprintf(err, cap, "muistiinpanoa ei ole indeksissä");
        return -1;
    }
    if (faccessat(a->v->rootfd, to, F_OK, AT_SYMLINK_NOFOLLOW) == 0) {
        snprintf(err, cap, "sen niminen tiedosto on jo olemassa");
        return -1;
    }
    if (nav_flush_all(a, now, 0) != 0) {
        snprintf(err, cap, "avoimia muistiinpanoja ei voitu tallentaa");
        return -1;
    }
    size_t ofl = folder_len(from), nfl = folder_len(to);
    int moved = ofl != nfl || strncmp(from, to, ofl);

    sources_t ss = {0};
    if (collect(a, old, moved, &ss) != 0) {
        free_sources(&ss);
        snprintf(err, cap, "linkkien lukeminen epäonnistui");
        return -1;
    }
    /* From here on the index says the note already has its new name, which
     * is what the shortest link has to be worked out against. */
    char **names = calloc(ss.n + 1, sizeof *names);
    int attach = (ix->notes[old].flags & NOTE_ATTACH) != 0;
    for (size_t i = 0; names && i < ss.n; i++)
        names[i] = strdup(idx_path(ix, &ix->notes[ss.v[i].src]));
    idx_remove(ix, old);
    uint32_t nw = idx_add(ix, to, attach);
    if (!names || nw == IDX_NONE) {
        for (size_t i = 0; names && i < ss.n; i++)
            free(names[i]);
        free(names);
        free_sources(&ss);
        vault_rescan(a->v);
        snprintf(err, cap, "muisti loppui");
        return -1;
    }
    for (size_t i = 0; i < ss.n; i++) {
        source_t *s = &ss.v[i];
        if (!s->nh) /* a moved note with no relative links */
            continue;
        int self = s->src == old;
        uint32_t now_id = self ? nw : s->src;
        if (apply_source(a, s, names[i], now_id, nw) != 0) {
            sb_str(failed, names[i]);
            sb_str(failed, "\n");
        }
    }
    for (size_t i = 0; i < ss.n; i++)
        free(names[i]);
    free(names);
    free_sources(&ss);

    make_parents(a->v->rootfd, to);
    if (move_file(a->v->rootfd, from, to) != 0) {
        snprintf(err, cap, "nimeäminen epäonnistui: %s", strerror(errno));
        vault_rescan(a->v);
        return -1;
    }
    /* an open note follows its file */
    char ofull[PATH_MAX * 2 + 2], nfull[PATH_MAX * 2 + 2];
    snprintf(ofull, sizeof ofull, "%s/%s", a->v->root, from);
    snprintf(nfull, sizeof nfull, "%s/%s", a->v->root, to);
    for (int i = 0; i < a->ndocs; i++) {
        doc_t *d = a->docs[i];
        if (strcmp(d->path, ofull))
            continue;
        uint64_t h = d->disk.hash;
        snprintf(d->path, sizeof d->path, "%.4095s", nfull);
        save_stat(d->path, &d->disk);
        d->disk.hash = h;
    }
    for (int i = 0; i < a->nhist; i++)
        if (!strcmp(a->hist[i].path, ofull)) {
            char *np = strdup(nfull);
            if (np) {
                free(a->hist[i].path);
                a->hist[i].path = np;
            }
        }
    vault_rescan(a->v);
    return 0;
}

int ops_delete(app_t *a, const char *rel, char *err, size_t cap)
{
    int fd = a->v->rootfd;
    char name[PATH_MAX];
    snprintf(name, sizeof name, "%s", rel);
    const char *base = strrchr(name, '/');
    base = base ? base + 1 : name;
    (void)!mkdirat(fd, ".trash", 0777);
    const char *dot = strrchr(base, '.');
    int stem = dot && dot != base ? (int)(dot - base) : (int)strlen(base);
    for (int i = 0; i < 1000; i++) {
        char t[PATH_MAX + 32];
        if (i)
            snprintf(t, sizeof t, ".trash/%.*s %d%s", stem, base, i, base + stem);
        else
            snprintf(t, sizeof t, ".trash/%s", base);
        if (move_file(fd, name, t) == 0) {
            vault_update(a->v, name);
            return 0;
        }
        if (errno != EEXIST)
            break;
    }
    snprintf(err, cap, "siirto roskakoriin epäonnistui: %s", strerror(errno));
    return -1;
}
