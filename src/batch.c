/* batch.c - work without a terminal: for scripts.
 *
 * --dump-links prints what the index knows in the shape of Obsidian's own
 * metadata cache, so the two can be compared (tests/compat). */
#include "batch.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "app.h"
#include "nav.h"
#include "ops.h"
#include "utf8.h"
#include "vault.h"

/* JSON: control characters are escaped and invalid bytes replaced */
static void json_str(const char *s, size_t n)
{
    putchar('"');
    for (size_t i = 0; i < n;) {
        uint32_t c;
        int l = utf8_decode((const unsigned char *)s + i, n - i, &c);
        if (l <= 0) {
            fputs("\\ufffd", stdout);
            i++;
            continue;
        }
        if (c == '"' || c == '\\') {
            putchar('\\');
            putchar((int)c);
        } else if (c < 0x20 || (c >= 0x7f && c < 0xa0)) {
            printf("\\u%04x", (unsigned)c);
        } else {
            fwrite(s + i, 1, (size_t)l, stdout);
        }
        i += (size_t)l;
    }
    putchar('"');
}

/* plain output may go to a terminal: names and text are not trusted */
static void safe(const char *s, size_t n)
{
    for (size_t i = 0; i < n;) {
        int cells, pr;
        size_t l = utf8_cluster((const unsigned char *)s + i, n - i, &cells, &pr);
        if (pr)
            fwrite(s + i, 1, l, stdout);
        else
            putchar('?');
        i += l;
    }
}

static void safez(const char *s) { safe(s, strlen(s)); }

/* what a link counts as: a note, or (when it leads nowhere) its symbol */
static uint32_t key_of(index_t *ix, const link_t *L, int unresolved, uint32_t src)
{
    uint32_t to = idx_resolve(ix, L->target, src);
    if (unresolved)
        return to == IDX_NONE ? L->target : IDX_NONE;
    return to;
}

/* one source note's links, each target with its count */
static void dump_note(index_t *ix, uint32_t id, int unresolved, int *first_note)
{
    const note_t *N = &ix->notes[id];
    int any = 0;
    for (uint32_t i = 0; i < N->nlinks; i++) {
        uint32_t key = key_of(ix, &N->links[i], unresolved, id);
        if (key == IDX_NONE)
            continue;
        int dup = 0, count = 0;
        for (uint32_t k = 0; k < N->nlinks; k++) {
            if (key_of(ix, &N->links[k], unresolved, id) != key)
                continue;
            if (k < i)
                dup = 1;
            count++;
        }
        if (dup)
            continue;
        if (!any) {
            printf("%s\n    ", *first_note ? "" : ",");
            *first_note = 0;
            json_str(idx_path(ix, N), N->path_len);
            printf(": {");
        } else {
            printf(", ");
        }
        any = 1;
        if (unresolved) {
            const sym_t *S = &ix->sym[key];
            json_str(ix->str + (S->raw_len ? S->raw : S->off), S->raw_len ? S->raw_len : S->len);
        } else {
            json_str(idx_path(ix, &ix->notes[key]), ix->notes[key].path_len);
        }
        printf(": %d", count);
    }
    if (any)
        putchar('}');
}

static void scan_all(vault_t *v)
{
    while (vault_step(v, NS_PER_SEC)) {
    }
}

int batch_dump_links(const char *root)
{
    vault_t v;
    if (vault_open(&v, root, 0) != 0) {
        fprintf(stderr, "dcnotes: cannot open the vault %s\n", root);
        return 2;
    }
    scan_all(&v);
    index_t *ix = &v.ix;
    for (int part = 0; part < 2; part++) {
        int first = 1;
        printf("%s\"%s\": {", part ? ",\n  " : "{\n  ", part ? "unresolved" : "resolved");
        for (uint32_t i = 0; i < ix->nnotes; i++)
            if ((ix->notes[i].flags & NOTE_LIVE) && !(ix->notes[i].flags & NOTE_ATTACH))
                dump_note(ix, i, part, &first);
        printf("\n  }");
    }
    uint32_t *cnt = calloc(ix->nsym + 1, sizeof *cnt);
    printf(",\n  \"tags\": {");
    if (cnt) {
        for (uint32_t i = 0; i < ix->nnotes; i++)
            if (ix->notes[i].flags & NOTE_LIVE)
                for (uint32_t k = 0; k < ix->notes[i].ntags; k++)
                    cnt[ix->notes[i].tags[k]]++;
        int first = 1;
        for (uint32_t y = 0; y < ix->nsym; y++) {
            if (!cnt[y])
                continue;
            char b[600];
            int k = snprintf(b, sizeof b, "#%.*s", (int)(ix->sym[y].len > 500 ? 500 : ix->sym[y].len), ix->str + ix->sym[y].off);
            printf("%s\n    ", first ? "" : ",");
            first = 0;
            json_str(b, (size_t)k);
            printf(": %u", cnt[y]);
        }
        free(cnt);
    }
    printf("\n  }\n}\n");
    vault_close(&v);
    return 0;
}

/* ---- commands --------------------------------------------------------- */

typedef struct {
    int json, first;
} out_t;

static void list_begin(out_t *o)
{
    o->first = 1;
    if (o->json)
        putchar('[');
}

static void list_end(const out_t *o)
{
    if (o->json)
        puts("]");
}

static void item_sep(out_t *o)
{
    if (o->json && !o->first)
        putchar(',');
    o->first = 0;
}

static void kv_str(const char *k, const char *s, size_t n, int comma)
{
    printf("%s\"%s\":", comma ? "," : "", k);
    json_str(s, n);
}

/* path, optionally :line, optionally text */
static void result(out_t *o, const char *path, size_t pn, long line, const char *text, size_t tn)
{
    item_sep(o);
    if (o->json) {
        putchar('{');
        kv_str("path", path, pn, 0);
        if (line >= 0)
            printf(",\"line\":%ld", line + 1);
        if (text)
            kv_str("text", text, tn, 1);
        putchar('}');
        return;
    }
    safe(path, pn);
    if (line >= 0)
        printf(":%ld", line + 1);
    if (text) {
        fputs(": ", stdout);
        safe(text, tn);
    }
    putchar('\n');
}

static int cmd_search(app_t *a, const char *q, out_t *o)
{
    index_t *ix = &a->v->ix;
    views_open(a, LV_SEARCH);
    views_search(a, q, strlen(q));
    while (a->lv.running)
        views_step(a, NS_PER_SEC);
    list_begin(o);
    for (size_t i = 0; i < a->lv.nvis; i++) {
        const pitem_t *it = &a->lv.all.v[a->lv.vis[i]];
        if (it->kind != P_NOTE && it->kind != P_BACK_LINE)
            continue;
        const note_t *N = &ix->notes[it->note];
        if (it->kind == P_NOTE)
            result(o, idx_path(ix, N), N->path_len, -1, NULL, 0);
        else
            result(o, idx_path(ix, N), N->path_len, it->line, a->lv.all.text.p + it->text, it->len);
    }
    list_end(o);
    return 0;
}

static uint32_t note_named(index_t *ix, const char *name)
{
    uint32_t id = idx_find(ix, name);
    return id != IDX_NONE ? id : idx_resolve_text(ix, name, strlen(name), IDX_NONE);
}

static int cmd_backlinks(index_t *ix, const char *name, out_t *o)
{
    uint32_t me = note_named(ix, name);
    if (me == IDX_NONE) {
        fprintf(stderr, "dcnotes: no such note\n");
        return 2;
    }
    list_begin(o);
    for (uint32_t i = 0; i < ix->nnotes; i++) {
        const note_t *N = &ix->notes[i];
        if (N->flags & NOTE_LIVE)
            for (uint32_t k = 0; k < N->nlinks; k++)
                if (i != me && idx_resolve(ix, N->links[k].target, i) == me)
                    result(o, idx_path(ix, N), N->path_len, N->links[k].line, NULL, 0);
    }
    list_end(o);
    return 0;
}

static int cmd_tags(index_t *ix, out_t *o)
{
    uint32_t *cnt = calloc(ix->nsym + 1, sizeof *cnt);
    if (!cnt)
        return 2;
    for (uint32_t i = 0; i < ix->nnotes; i++)
        if (ix->notes[i].flags & NOTE_LIVE)
            for (uint32_t k = 0; k < ix->notes[i].ntags; k++)
                cnt[ix->notes[i].tags[k]]++;
    list_begin(o);
    for (uint32_t y = 0; y < ix->nsym; y++) {
        if (!cnt[y])
            continue;
        item_sep(o);
        if (o->json) {
            putchar('{');
            kv_str("tag", ix->str + ix->sym[y].off, ix->sym[y].len, 0);
            printf(",\"count\":%u}", cnt[y]);
        } else {
            putchar('#');
            safe(ix->str + ix->sym[y].off, ix->sym[y].len);
            printf("\t%u\n", cnt[y]);
        }
    }
    list_end(o);
    free(cnt);
    return 0;
}

static int cmd_orphans(index_t *ix, out_t *o)
{
    uint8_t *used = calloc(ix->nnotes + 1, 1);
    if (!used)
        return 2;
    for (uint32_t i = 0; i < ix->nnotes; i++) {
        const note_t *N = &ix->notes[i];
        if (N->flags & NOTE_LIVE)
            for (uint32_t k = 0; k < N->nlinks; k++) {
                uint32_t to = idx_resolve(ix, N->links[k].target, i);
                if (to != IDX_NONE && to != i)
                    used[i] = used[to] = 1;
            }
    }
    list_begin(o);
    for (uint32_t i = 0; i < ix->nnotes; i++) {
        const note_t *N = &ix->notes[i];
        if ((N->flags & NOTE_LIVE) && !(N->flags & NOTE_ATTACH) && !used[i])
            result(o, idx_path(ix, N), N->path_len, -1, NULL, 0);
    }
    list_end(o);
    free(used);
    return 0;
}

static int cmd_broken(index_t *ix, out_t *o, long *count)
{
    list_begin(o);
    for (uint32_t i = 0; i < ix->nnotes; i++) {
        const note_t *N = &ix->notes[i];
        if (!(N->flags & NOTE_LIVE))
            continue;
        for (uint32_t k = 0; k < N->nlinks; k++) {
            if (idx_resolve(ix, N->links[k].target, i) != IDX_NONE)
                continue;
            const sym_t *S = &ix->sym[N->links[k].target];
            const char *t = ix->str + (S->raw_len ? S->raw : S->off);
            size_t tn = S->raw_len ? S->raw_len : S->len;
            ++*count;
            result(o, idx_path(ix, N), N->path_len, N->links[k].line, t, tn);
        }
    }
    list_end(o);
    return 0;
}

static void dot_str(const char *s, size_t n)
{
    putchar('"');
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\')
            putchar('\\');
        putchar(c < 0x20 ? '?' : c);
    }
    putchar('"');
}

static int cmd_graph(index_t *ix)
{
    puts("digraph vault {");
    for (uint32_t i = 0; i < ix->nnotes; i++) {
        const note_t *N = &ix->notes[i];
        if (!(N->flags & NOTE_LIVE) || (N->flags & NOTE_ATTACH))
            continue;
        fputs("  ", stdout);
        dot_str(idx_path(ix, N), N->path_len);
        puts(";");
        for (uint32_t k = 0; k < N->nlinks; k++) {
            uint32_t to = idx_resolve(ix, N->links[k].target, i);
            int dup = to == IDX_NONE || to == i;
            for (uint32_t j = 0; j < k && !dup; j++)
                dup = idx_resolve(ix, N->links[j].target, i) == to;
            if (dup || (ix->notes[to].flags & NOTE_ATTACH))
                continue;
            fputs("  ", stdout);
            dot_str(idx_path(ix, N), N->path_len);
            fputs(" -> ", stdout);
            dot_str(idx_path(ix, &ix->notes[to]), ix->notes[to].path_len);
            puts(";");
        }
    }
    puts("}");
    return 0;
}

/* exit status 1 when something needs looking at */
static int cmd_check(index_t *ix)
{
    long problems = 0;
    out_t o = {0, 1};
    cmd_broken(ix, &o, &problems);
    for (uint32_t i = 0; i < ix->nnotes; i++) {
        const note_t *N = &ix->notes[i];
        if (!(N->flags & NOTE_LIVE) || (N->flags & NOTE_ATTACH) || ix->sym[N->name_sym].head_name != i || N->next_same == IDX_NONE)
            continue;
        fputs("same name:", stdout);
        for (uint32_t k = i; k != IDX_NONE; k = ix->notes[k].next_same) {
            putchar(' ');
            safe(idx_path(ix, &ix->notes[k]), ix->notes[k].path_len);
            problems++;
        }
        putchar('\n');
    }
    return problems ? 1 : 0;
}

static int create_note(vault_t *v, const char *rel, const char *text, size_t n)
{
    nav_make_parents(v->rootfd, rel);
    int fd = vault_openat(v->rootfd, rel, O_WRONLY | O_CREAT | O_EXCL);
    if (fd < 0)
        return -1;
    int rc = write_all(fd, text, n) == 0 && fsync(fd) == 0 ? 0 : -1;
    close(fd);
    return rc;
}

static int cmd_new(app_t *a, const char *name)
{
    char rel[PATH_MAX];
    if (nav_safe_rel(name, strlen(name), rel, sizeof rel) != 0) {
        fprintf(stderr, "dcnotes: not a usable name for a note\n");
        return 2;
    }
    if (create_note(a->v, rel, "", 0) != 0) {
        fprintf(stderr, "dcnotes: cannot create the note: %s\n", strerror(errno));
        return 1;
    }
    safez(rel);
    putchar('\n');
    return 0;
}

static int cmd_daily(app_t *a)
{
    char rel[PATH_MAX];
    if (views_daily_rel(a, rel, sizeof rel) != 0) {
        fprintf(stderr, "dcnotes: bad daily note settings\n");
        return 2;
    }
    if (faccessat(a->v->rootfd, rel, F_OK, AT_SYMLINK_NOFOLLOW) != 0) {
        sbuf_t o = {0};
        if (a->cfg.daily_template[0] && vault_read(a->v, a->cfg.daily_template) == 0) {
            char title[NAME_MAX + 1];
            const char *sl = strrchr(rel, '/');
            snprintf(title, sizeof title, "%.255s", sl ? sl + 1 : rel);
            size_t tl = strlen(title);
            if (tl >= 3)
                title[tl - 3] = '\0';
            tmpl_expand(a->v->rb.p ? a->v->rb.p : "", a->v->rb.len, title, &o);
        }
        int rc = create_note(a->v, rel, o.p ? o.p : "", o.len);
        sb_free(&o);
        if (rc != 0) {
            fprintf(stderr, "dcnotes: cannot create the note: %s\n", strerror(errno));
            return 1;
        }
    }
    safez(rel);
    putchar('\n');
    return 0;
}

static int cmd_rename(app_t *a, const char *from, const char *name)
{
    index_t *ix = &a->v->ix;
    uint32_t id = note_named(ix, from);
    if (id == IDX_NONE) {
        fprintf(stderr, "dcnotes: no such note\n");
        return 2;
    }
    char old[PATH_MAX], nw[PATH_MAX], err[300];
    snprintf(old, sizeof old, "%s", idx_path(ix, &ix->notes[id]));
    if (ops_new_path(a, old, name, strlen(name), nw, sizeof nw) != 0) {
        fprintf(stderr, "dcnotes: not a usable name for a note\n");
        return 2;
    }
    sbuf_t failed = {0};
    if (ops_rename(a, old, nw, &failed, err, sizeof err) != 0) {
        fprintf(stderr, "dcnotes: %s\n", err);
        sb_free(&failed);
        return 1;
    }
    int rc = 0;
    if (failed.len) {
        fputs("not updated:\n", stderr);
        fwrite(failed.p, 1, failed.len, stderr);
        rc = 1;
    }
    sb_free(&failed);
    safez(nw);
    putchar('\n');
    return rc;
}

int batch_run(const config_t *cfg, const char *root)
{
    app_t *a = calloc(1, sizeof *a);
    vault_t *v = malloc(sizeof *v);
    if (!a || !v || vault_open(v, root, 0) != 0) {
        fprintf(stderr, "dcnotes: cannot open the vault %s\n", root);
        free(a);
        free(v);
        return 2;
    }
    a->cfg = *cfg;
    a->v = v;
    a->utf8 = 1;
    a->comp.dismissed = (size_t)-1;
    a->solo.fd = -1;
    char vc[PATH_MAX + 32];
    snprintf(vc, sizeof vc, "%s/.dcnotes/config", root);
    cli_vault_config(&a->cfg, vc);
    nav_backup_root(a->backup, sizeof a->backup);
    scan_all(v);

    out_t o = {cfg->json, 1};
    const char *c = cfg->cmd, *x = cfg->arg1, *y = cfg->arg2;
    index_t *ix = &v->ix;
    long broken = 0;
    int rc = 2;
    if (!strcmp(c, "search") && x)
        rc = cmd_search(a, x, &o);
    else if (!strcmp(c, "backlinks") && x)
        rc = cmd_backlinks(ix, x, &o);
    else if (!strcmp(c, "tags"))
        rc = cmd_tags(ix, &o);
    else if (!strcmp(c, "orphans"))
        rc = cmd_orphans(ix, &o);
    else if (!strcmp(c, "broken"))
        rc = cmd_broken(ix, &o, &broken);
    else if (!strcmp(c, "graph"))
        rc = cmd_graph(ix);
    else if (!strcmp(c, "check"))
        rc = cmd_check(ix);
    else if (!strcmp(c, "new") && x)
        rc = cmd_new(a, x);
    else if (!strcmp(c, "daily"))
        rc = cmd_daily(a);
    else if (!strcmp(c, "rename") && x && y)
        rc = cmd_rename(a, x, y);
    else
        fprintf(stderr, "dcnotes: %s: missing argument\n", c);

    views_free(a);
    vault_close(v);
    free(v);
    free(a);
    return rc;
}
