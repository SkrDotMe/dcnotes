/* index.c - the in-memory index.
 *
 * Links point to symbols, not notes.  A symbol is a normalised name, and
 * what it refers to is computed on demand and cached until notes are added
 * or removed.  Creating a missing note therefore fixes every link to it
 * without touching any of them.  There is no reverse index: finding the
 * backlinks of a note is a walk over all links. */
#include "index.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "save.h"
#include "utf8.h"

#define MAX_NAME 4096u

static uint32_t hash32(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        h ^= (unsigned char)s[i];
        h *= 16777619u;
    }
    return h;
}

void idx_init(index_t *ix)
{
    memset(ix, 0, sizeof *ix);
    ix->free_head = IDX_NONE;
    ix->gen = 1;
}

static void note_clear(note_t *n)
{
    free(n->links);
    free(n->tags);
    free(n->aliases);
    n->links = NULL;
    n->tags = n->aliases = NULL;
    n->nlinks = n->ntags = n->naliases = 0;
}

void idx_free(index_t *ix)
{
    for (uint32_t i = 0; i < ix->nnotes; i++)
        note_clear(&ix->notes[i]);
    free(ix->notes);
    free(ix->str);
    free(ix->sym);
    free(ix->tab);
    md_free(&ix->ml);
    free(ix->tl);
    free(ix->tt);
    free(ix->ta);
    free(ix->nb);
    memset(ix, 0, sizeof *ix);
}

static uint32_t put_str(index_t *ix, const char *s, size_t n)
{
    if (ix->str_n + n + 1 > ix->str_cap) {
        size_t nc = ix->str_cap ? ix->str_cap : 4096;
        while (nc < ix->str_n + n + 1)
            nc *= 2;
        char *p = realloc(ix->str, nc);
        if (!p)
            return IDX_NONE;
        ix->str = p;
        ix->str_cap = nc;
    }
    uint32_t off = (uint32_t)ix->str_n;
    memcpy(ix->str + off, s, n);
    ix->str[off + n] = '\0';
    ix->str_n += n + 1;
    return off;
}

/* index in tab of this text, or of the empty slot where it would go */
static uint32_t slot_of(const index_t *ix, const char *s, size_t n)
{
    uint32_t m = ix->tab_cap - 1, i = hash32(s, n) & m;
    for (;;) {
        uint32_t v = ix->tab[i];
        if (v == IDX_NONE)
            return i;
        const sym_t *y = &ix->sym[v];
        if (y->len == n && !memcmp(ix->str + y->off, s, n))
            return i;
        i = (i + 1) & m;
    }
}

static int grow_tab(index_t *ix)
{
    uint32_t nc = ix->tab_cap ? ix->tab_cap * 2 : 256;
    uint32_t *t = malloc(nc * sizeof *t);
    if (!t)
        return -1;
    memset(t, 0xff, nc * sizeof *t);
    free(ix->tab);
    ix->tab = t;
    ix->tab_cap = nc;
    for (uint32_t k = 0; k < ix->nsym; k++)
        ix->tab[slot_of(ix, ix->str + ix->sym[k].off, ix->sym[k].len)] = k;
    return 0;
}

static uint32_t find_sym(const index_t *ix, const char *s, size_t n)
{
    if (!ix->tab_cap)
        return IDX_NONE;
    return ix->tab[slot_of(ix, s, n)];
}

/* the symbol of already normalised text */
static uint32_t intern(index_t *ix, const char *s, size_t n)
{
    if ((uint64_t)(ix->nsym + 1) * 10 > (uint64_t)ix->tab_cap * 7 && grow_tab(ix) != 0)
        return IDX_NONE;
    uint32_t i = slot_of(ix, s, n);
    if (ix->tab[i] != IDX_NONE)
        return ix->tab[i];
    if (ix->nsym == ix->sym_cap) {
        uint32_t nc = ix->sym_cap ? ix->sym_cap * 2 : 256;
        sym_t *y = realloc(ix->sym, nc * sizeof *y);
        if (!y)
            return IDX_NONE;
        ix->sym = y;
        ix->sym_cap = nc;
    }
    uint32_t off = put_str(ix, s, n);
    if (off == IDX_NONE)
        return IDX_NONE;
    sym_t *y = &ix->sym[ix->nsym];
    y->off = off;
    y->len = (uint32_t)n;
    y->head_name = y->head_path = IDX_NONE;
    y->resolved = IDX_NONE;
    y->raw = y->raw_len = 0;
    y->gen = 0;
    ix->tab[i] = ix->nsym;
    return ix->nsym++;
}

static int has_md_ext(const char *s, size_t n)
{
    return n >= 3 && s[n - 3] == '.' && (s[n - 2] == 'm' || s[n - 2] == 'M') && (s[n - 1] == 'd' || s[n - 1] == 'D');
}

/* normalised form of a name in ix->nb: no .md, no leading / or ./ */
static size_t norm_name(index_t *ix, const char *s, size_t n, int strip_md)
{
    while (n && *s == '/') {
        s++;
        n--;
    }
    if (n >= 2 && s[0] == '.' && s[1] == '/') {
        s += 2;
        n -= 2;
    }
    if (strip_md && has_md_ext(s, n))
        n -= 3;
    if (n + 1 > ix->nb_cap) {
        size_t nc = ix->nb_cap ? ix->nb_cap : 512;
        while (nc < n + 1)
            nc *= 2;
        char *p = realloc(ix->nb, nc);
        if (!p)
            return 0;
        ix->nb = p;
        ix->nb_cap = nc;
    }
    return utf8_norm(s, n, ix->nb);
}

static const char *base_of(const char *s, size_t n)
{
    const char *sl = n ? memrchr(s, '/', n) : NULL;
    return sl ? sl + 1 : s;
}

uint32_t idx_find(index_t *ix, const char *rel)
{
    size_t rn = strlen(rel);
    int att = !has_md_ext(rel, rn);
    const char *b = base_of(rel, rn);
    size_t bn = (size_t)(rel + rn - b), k = norm_name(ix, b, bn, !att);
    uint32_t y = find_sym(ix, ix->nb, k);
    if (y == IDX_NONE)
        return IDX_NONE;
    for (uint32_t id = ix->sym[y].head_name; id != IDX_NONE; id = ix->notes[id].next_same) {
        const note_t *N = &ix->notes[id];
        if (N->path_len == rn && !memcmp(ix->str + N->path, rel, rn))
            return id;
    }
    return IDX_NONE;
}

uint32_t idx_add(index_t *ix, const char *rel, int attachment)
{
    size_t rn = strlen(rel);
    if (rn > MAX_NAME)
        return IDX_NONE;
    uint32_t off = put_str(ix, rel, rn);
    if (off == IDX_NONE)
        return IDX_NONE;
    /* rel is copied, and may have pointed into the arena that just moved */
    const char *r = ix->str + off;
    size_t k = norm_name(ix, r, rn, !attachment);
    uint32_t ps = intern(ix, ix->nb, k);
    r = ix->str + off;
    const char *b = base_of(r, rn);
    k = norm_name(ix, b, (size_t)(r + rn - b), !attachment);
    uint32_t ns = intern(ix, ix->nb, k);
    if (ps == IDX_NONE || ns == IDX_NONE)
        return IDX_NONE;

    uint32_t id = ix->free_head;
    if (id != IDX_NONE) {
        ix->free_head = ix->notes[id].next_same;
    } else {
        if (ix->nnotes == ix->notes_cap) {
            uint32_t nc = ix->notes_cap ? ix->notes_cap * 2 : 256;
            note_t *p = realloc(ix->notes, nc * sizeof *p);
            if (!p)
                return IDX_NONE;
            ix->notes = p;
            ix->notes_cap = nc;
        }
        id = ix->nnotes++;
    }
    note_t *N = &ix->notes[id];
    memset(N, 0, sizeof *N);
    N->path = off;
    N->path_len = (uint32_t)rn;
    N->name_sym = ns;
    N->path_sym = ps;
    N->flags = NOTE_LIVE | (attachment ? NOTE_ATTACH : 0);
    N->next_same = ix->sym[ns].head_name;
    ix->sym[ns].head_name = id;
    ix->sym[ps].head_path = id;
    ix->live++;
    ix->gen++;
    ix->links_gen++;
    return id;
}

void idx_remove(index_t *ix, uint32_t id)
{
    note_t *N = &ix->notes[id];
    if (!(N->flags & NOTE_LIVE))
        return;
    uint32_t *pp = &ix->sym[N->name_sym].head_name;
    while (*pp != id && *pp != IDX_NONE)
        pp = &ix->notes[*pp].next_same;
    if (*pp == id)
        *pp = N->next_same;
    if (ix->sym[N->path_sym].head_path == id)
        ix->sym[N->path_sym].head_path = IDX_NONE;
    note_clear(N);
    N->flags = 0;
    N->next_same = ix->free_head;
    ix->free_head = id;
    ix->live--;
    ix->gen++;
    ix->links_gen++;
}

/* ---- parsing ---------------------------------------------------------- */

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

int idx_link_target(const char *src_rel, const char *s, size_t n, char *out, size_t cap)
{
    /* a scheme means it is not a path */
    size_t k = 0;
    while (k < n && ((s[k] >= 'a' && s[k] <= 'z') || (s[k] >= 'A' && s[k] <= 'Z') || (k && ((s[k] >= '0' && s[k] <= '9') || s[k] == '+' || s[k] == '-' || s[k] == '.'))))
        k++;
    if (k && k < n && s[k] == ':')
        return -1;
    if (cap < 2 || n >= cap)
        return -1;
    char t[MAX_NAME];
    size_t tn = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '#')
            break;
        char c = s[i];
        if (c == '%' && i + 2 < n && hexval(s[i + 1]) >= 0 && hexval(s[i + 2]) >= 0) {
            c = (char)(hexval(s[i + 1]) * 16 + hexval(s[i + 2]));
            i += 2;
        }
        if (tn + 1 >= sizeof t || !c)
            return -1;
        t[tn++] = c;
    }
    if (!tn)
        return -1;
    /* Like a [[link]], a plain path is a name to look for.  Only ./ and ../
     * are relative to the folder of the note. */
    int rel = t[0] == '.' && (tn == 1 || t[1] == '/' || (t[1] == '.' && (tn == 2 || t[2] == '/')));
    if (!rel) {
        memcpy(out, t, tn);
        return (int)tn;
    }
    size_t o = 0, i = 0;
    if (src_rel) {
        const char *sl = strrchr(src_rel, '/');
        if (sl) {
            o = (size_t)(sl - src_rel) + 1;
            if (o >= cap)
                return -1;
            memcpy(out, src_rel, o);
        }
    }
    while (i < tn) {
        size_t e = i;
        while (e < tn && t[e] != '/')
            e++;
        size_t cl = e - i;
        if (cl == 2 && t[i] == '.' && t[i + 1] == '.') {
            if (!o) { /* climbs out of the vault: stays a name that leads nowhere */
                memcpy(out, t, tn);
                return (int)tn;
            }
            o--;
            while (o && out[o - 1] != '/')
                o--;
        } else if (cl && !(cl == 1 && t[i] == '.')) {
            if (o + cl + 2 >= cap)
                return -1;
            memcpy(out + o, t + i, cl);
            o += cl;
            if (e < tn)
                out[o++] = '/';
        }
        i = e + 1;
    }
    while (o && out[o - 1] == '/')
        o--;
    return o ? (int)o : -1;
}

int idx_event_target(const char *src, const md_ev_t *ev, const char *line, char *tb, size_t cap, const char **raw, size_t *rawn)
{
    const char *t = line + ev->target;
    size_t n = ev->target_len;
    int wiki = ev->kind == MD_EV_WIKI || ev->kind == MD_EV_EMBED;
    *raw = t;
    *rawn = n;
    if (!wiki || (n >= 2 && t[0] == '.')) {
        int k = idx_link_target(src, t, n, tb, cap);
        if (k > 0) {
            *raw = tb;
            *rawn = (size_t)k;
        } else if (!wiki) {
            return 0;
        }
    }
    return 1;
}

static int reserve_tmp(void **p, size_t *cap, size_t need, size_t size)
{
    if (need <= *cap)
        return 0;
    size_t nc = *cap ? *cap : 32;
    while (nc < need)
        nc *= 2;
    void *q = realloc(*p, nc * size);
    if (!q)
        return -1;
    *p = q;
    *cap = nc;
    return 0;
}

static uint32_t sym_of_text(index_t *ix, const char *s, size_t n, int strip_md)
{
    if (n > MAX_NAME)
        return IDX_NONE;
    size_t k = norm_name(ix, s, n, strip_md);
    return k ? intern(ix, ix->nb, k) : IDX_NONE;
}

int idx_index_text(index_t *ix, uint32_t id, const char *t, size_t n, int from_disk)
{
    uint64_t h = save_hash(SAVE_HASH_INIT, t, n);
    if ((ix->notes[id].flags & NOTE_INDEXED) && ix->notes[id].hash == h)
        return 0;
    char src[MAX_NAME + 1];
    snprintf(src, sizeof src, "%s", ix->str + ix->notes[id].path);

    size_t nl = 0, nt = 0, na = 0, p = 0;
    uint32_t line = 0;
    uint8_t st = BS_NORMAL;
    for (;;) {
        const char *q = n > p ? memchr(t + p, '\n', n - p) : NULL;
        size_t e = q ? (size_t)(q - t) : n, len = e - p;
        if (len && t[p + len - 1] == '\r' && q)
            len--;
        st = md_parse(n ? t + p : "", len, st, line == 0, &ix->ml);
        const char *s = n ? t + p : "";
        for (size_t k = 0; k < ix->ml.nev; k++) {
            const md_ev_t *ev = &ix->ml.ev[k];
            switch (ev->kind) {
            case MD_EV_WIKI:
            case MD_EV_EMBED:
            case MD_EV_LINK:
            case MD_EV_IMAGE: {
                uint32_t y = IDX_NONE;
                char tb[MAX_NAME];
                const char *raw;
                size_t rawn;
                if (idx_event_target(src, ev, s, tb, sizeof tb, &raw, &rawn))
                    y = rawn ? sym_of_text(ix, raw, rawn, 1) : ix->notes[id].path_sym;
                if (y == IDX_NONE || ev->len > 0xffff)
                    break;
                if (rawn >= 3 && has_md_ext(raw, rawn))
                    rawn -= 3;
                if (!ix->sym[y].raw_len && rawn) { /* a missing note gets this name */
                    uint32_t ro = put_str(ix, raw, rawn);
                    if (ro != IDX_NONE) {
                        ix->sym[y].raw = ro;
                        ix->sym[y].raw_len = (uint32_t)rawn;
                    }
                }
                if (reserve_tmp((void **)&ix->tl, &ix->tl_cap, nl + 1, sizeof *ix->tl) != 0)
                    return -1;
                link_t *L = &ix->tl[nl++];
                L->target = y;
                L->off = (uint32_t)p + ev->off;
                L->line = line;
                L->len = (uint16_t)ev->len;
                L->kind = ev->kind;
                L->flags = 0;
                break;
            }
            case MD_EV_TAG:
            case MD_EV_FM_TAG: {
                if (ev->target_len + 1 > MAX_NAME || reserve_tmp((void **)&ix->nb, &ix->nb_cap, ev->target_len + 1, 1) != 0)
                    break;
                size_t tk = utf8_norm(s + ev->target, ev->target_len, ix->nb);
                uint32_t y = tk ? intern(ix, ix->nb, tk) : IDX_NONE;
                if (y == IDX_NONE)
                    break;
                if (reserve_tmp((void **)&ix->tt, &ix->tt_cap, nt + 1, sizeof *ix->tt) != 0)
                    return -1;
                ix->tt[nt++] = y;
                break;
            }
            case MD_EV_FM_ALIAS: {
                uint32_t raw = put_str(ix, s + ev->target, ev->target_len);
                if (raw == IDX_NONE)
                    break;
                uint32_t y = sym_of_text(ix, ix->str + raw, ev->target_len, 0);
                if (y == IDX_NONE)
                    break;
                if (reserve_tmp((void **)&ix->ta, &ix->ta_cap, na + 3, sizeof *ix->ta) != 0)
                    return -1;
                ix->ta[na++] = raw;
                ix->ta[na++] = ev->target_len;
                ix->ta[na++] = y;
                break;
            }
            default:
                break;
            }
        }
        if (!q)
            break;
        p = e + 1;
        line++;
    }

    note_t *N = &ix->notes[id];
    int changed = N->nlinks != nl;
    for (size_t i = 0; !changed && i < nl; i++)
        changed = N->links[i].target != ix->tl[i].target;

    link_t *L = NULL;
    uint32_t *T = NULL, *A = NULL;
    if ((nl && !(L = malloc(nl * sizeof *L))) || (nt && !(T = malloc(nt * sizeof *T))) ||
        (na && !(A = malloc(na * sizeof *A)))) {
        free(L);
        free(T);
        free(A);
        return -1;
    }
    if (nl)
        memcpy(L, ix->tl, nl * sizeof *L);
    if (nt)
        memcpy(T, ix->tt, nt * sizeof *T);
    if (na)
        memcpy(A, ix->ta, na * sizeof *A);
    note_clear(N);
    N->links = L;
    N->tags = T;
    N->aliases = A;
    N->nlinks = (uint32_t)nl;
    N->ntags = (uint32_t)nt;
    N->naliases = (uint32_t)(na / 3);
    N->hash = h;
    N->flags |= NOTE_INDEXED;
    if (changed || from_disk)
        ix->links_gen++;
    return 0;
}

/* ---- resolving -------------------------------------------------------- */

static int better(const index_t *ix, uint32_t a, uint32_t b)
{
    const note_t *x = &ix->notes[a], *y = &ix->notes[b];
    if (x->path_len != y->path_len)
        return x->path_len < y->path_len;
    return strcmp(ix->str + x->path, ix->str + y->path) < 0;
}

/* is the note under the folder (normalised, with its slash) of src? */
static int under(const index_t *ix, uint32_t id, const char *folder, size_t fl)
{
    const sym_t *ps = &ix->sym[ix->notes[id].path_sym];
    return ps->len > fl && !memcmp(ix->str + ps->off, folder, fl);
}

/* s[0..n) is normalised, y its symbol or IDX_NONE.  folder may be NULL. */
static uint32_t resolve_norm(index_t *ix, const char *s, size_t n, uint32_t y, const char *folder, size_t fl, int *ambig)
{
    uint32_t best = IDX_NONE, near = IDX_NONE;
    int count = 0;
    if (ambig)
        *ambig = 0;
    if (y != IDX_NONE && ix->sym[y].head_path != IDX_NONE)
        return ix->sym[y].head_path; /* an exact path from the root */
    const char *sl = n ? memrchr(s, '/', n) : NULL;
    uint32_t ly = sl ? find_sym(ix, sl + 1, (size_t)(s + n - sl - 1)) : y;
    if (ly == IDX_NONE)
        return IDX_NONE;
    /* every candidate has the same last component */
    for (uint32_t id = ix->sym[ly].head_name; id != IDX_NONE; id = ix->notes[id].next_same) {
        if (sl) {
            const sym_t *ps = &ix->sym[ix->notes[id].path_sym];
            if (!(ps->len > n && ix->str[ps->off + ps->len - n - 1] == '/' && !memcmp(ix->str + ps->off + ps->len - n, s, n)))
                continue;
        }
        count++;
        if (best == IDX_NONE || better(ix, id, best))
            best = id;
        if (folder && under(ix, id, folder, fl) && (near == IDX_NONE || better(ix, id, near)))
            near = id;
    }
    if (ambig)
        *ambig = count > 1;
    return near != IDX_NONE ? near : best;
}

/* the folder of a note, normalised and ending in a slash; 0 for the root */
static size_t folder_of(const index_t *ix, uint32_t src, const char **folder)
{
    const sym_t *ps = &ix->sym[ix->notes[src].path_sym];
    const char *p = ix->str + ps->off, *sl = memrchr(p, '/', ps->len);
    *folder = p;
    return sl ? (size_t)(sl - p) + 1 : 0;
}

uint32_t idx_resolve(index_t *ix, uint32_t y, uint32_t src)
{
    sym_t *S = &ix->sym[y];
    if (S->gen != ix->gen) {
        int am;
        uint32_t r = resolve_norm(ix, ix->str + S->off, S->len, y, NULL, 0, &am);
        S = &ix->sym[y];
        S->resolved = r;
        S->ambiguous = (uint32_t)am;
        S->gen = ix->gen;
    }
    if (!S->ambiguous || src == IDX_NONE)
        return S->resolved;
    const char *f;
    size_t fl = folder_of(ix, src, &f);
    if (!fl) /* everything is under the root */
        return S->resolved;
    return resolve_norm(ix, ix->str + S->off, S->len, y, f, fl, NULL);
}

uint32_t idx_resolve_text(index_t *ix, const char *s, size_t n, uint32_t src)
{
    if (n > MAX_NAME)
        return IDX_NONE;
    size_t k = norm_name(ix, s, n, 1);
    if (!k)
        return IDX_NONE;
    uint32_t y = find_sym(ix, ix->nb, k);
    if (y != IDX_NONE)
        return idx_resolve(ix, y, src);
    const char *f = NULL;
    size_t fl = src != IDX_NONE ? folder_of(ix, src, &f) : 0;
    return resolve_norm(ix, ix->nb, k, IDX_NONE, fl ? f : NULL, fl, NULL);
}

const char *idx_link_name(index_t *ix, uint32_t id, uint32_t src, size_t *n)
{
    const note_t *N = &ix->notes[id];
    const char *p = ix->str + N->path;
    size_t pl = N->path_len;
    int att = N->flags & NOTE_ATTACH;
    const char *b = base_of(p, pl);
    size_t bl = (size_t)(p + pl - b);
    if (!att && has_md_ext(b, bl))
        bl -= 3;
    if (!att && has_md_ext(p, pl))
        pl -= 3;
    if (idx_resolve(ix, N->name_sym, src) == id) {
        *n = bl;
        return b;
    }
    *n = pl;
    return p;
}
