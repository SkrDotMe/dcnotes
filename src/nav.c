/* nav.c - open buffers, following links, history and [[ completion.
 *
 * Every open note stays in memory with its undo history.  Leaving a note
 * saves it first.  A note that cannot be saved (a conflict, a full disk)
 * keeps its text in its buffer. */
#include "nav.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "input.h"
#include "ops.h"
#include "render.h"
#include "utf8.h"

#define KEEP ((size_t)-1)
#define MSG_NS  (4 * NS_PER_SEC)
#define LEFT_W  28
#define RIGHT_W 34
#define MIN_TEXT 41
#define MIN_PANEL 16

void set_msg(app_t *a, const char *s, int alert)
{
    snprintf(a->msg, sizeof a->msg, "%s", s);
    a->msg_alert = alert;
    a->msg_until = mono_ns() + MSG_NS;
}

/* Which panes are on screen.  Below 120 columns only one panel fits next
 * to the text, and below 80 columns the panel in use takes the window.  A
 * panel that does not fit stays open and comes back when there is room. */
void app_geometry(app_t *a)
{
    panels_t *p = &a->pn;
    int c = a->cols, l = p->left_open, r = p->right_open;
    int lw0 = p->left_w ? p->left_w : LEFT_W, rw0 = p->right_w ? p->right_w : RIGHT_W;
    int old_l = a->lw, old_r = a->rw;
    a->lw = a->rw = 0;
    if (c < 80) {
        if (p->focus == FOCUS_LEFT && l)
            a->lw = c;
        else if (p->focus == FOCUS_RIGHT && r)
            a->rw = c;
    } else {
        if (c < 120 && l && r) {
            if (p->focus == FOCUS_RIGHT)
                l = 0;
            else
                r = 0;
        }
        a->lw = l ? lw0 : 0;
        a->rw = r ? rw0 : 0;
        int over = MIN_TEXT - (c - a->lw - a->rw);
        if (over > 0) { /* the text keeps a usable width */
            int *w = a->rw >= a->lw ? &a->rw : &a->lw;
            *w = *w - over < MIN_PANEL ? MIN_PANEL : *w - over;
        }
    }
    int moved = old_l != a->lw || old_r != a->rw || a->geo_cols != c || a->geo_rows != a->rows;
    a->geo_cols = c;
    a->geo_rows = a->rows;
    int air = a->lw && a->lw < c ? 1 : 0; /* between the list and the text */
    a->x0 = a->lw < c ? a->lw + air : 0;
    a->tw = c - a->lw - a->rw - air;
    if (a->tw < 0)
        a->tw = 0;
    if (a->doc) {
        ed_t *e = &a->doc->ed;
        int w = a->tw < a->cfg.text_width ? a->tw : a->cfg.text_width;
        if (w < 1)
            w = 1;
        if (e->width != w)
            e->top_row = 0;
        e->width = w;
        e->tab = a->cfg.tab_width;
        a->margin = a->tw > w ? (a->tw - w) / 2 : 0;
    }
    a->follow = 1;
    if (moved)
        render_invalidate(1);
}

const char *nav_rel(const app_t *a, const doc_t *d)
{
    if (!a->v)
        return NULL;
    size_t n = strlen(a->v->root);
    if (strncmp(d->path, a->v->root, n) || d->path[n] != '/')
        return NULL;
    return d->path + n + 1;
}

/* ---- buffers and history ---------------------------------------------- */

static void hist_clear_from(app_t *a, int from)
{
    for (int i = from; i < a->nhist; i++)
        free(a->hist[i].path);
    if (from < a->nhist)
        a->nhist = from;
}

static void hist_push(app_t *a, const char *path, size_t cur)
{
    hist_clear_from(a, a->hpos + (a->nhist ? 1 : 0));
    if (a->nhist == HIST_MAX) {
        free(a->hist[0].path);
        memmove(a->hist, a->hist + 1, (HIST_MAX - 1) * sizeof *a->hist);
        a->nhist--;
    }
    char *p = strdup(path);
    if (!p)
        return;
    a->hist[a->nhist].path = p;
    a->hist[a->nhist].cur = cur;
    a->hpos = a->nhist++;
}

static void to_front(app_t *a, int i)
{
    doc_t *d = a->docs[i];
    memmove(a->docs + 1, a->docs, (size_t)i * sizeof *a->docs);
    a->docs[0] = d;
}

static void evict_one(app_t *a)
{
    for (int i = a->ndocs - 1; i > 0; i--) {
        doc_t *d = a->docs[i];
        if (!doc_dirty(d) && !d->job_on) {
            doc_close(d);
            free(d);
            memmove(a->docs + i, a->docs + i + 1, (size_t)(a->ndocs - i - 1) * sizeof *a->docs);
            a->ndocs--;
            return;
        }
    }
}

static void setup_doc(app_t *a, doc_t *d)
{
    d->ed.preview = !a->cfg.no_preview;
    d->ed.ascii = !a->utf8;
    d->ed.tab = a->cfg.tab_width;
    d->ed.mark_links = nav_mark_links;
    d->ed.mark_ctx = a;
}

int nav_open_path(app_t *a, const char *path, size_t cursor, int push)
{
    uint64_t now = mono_ns();
    a->comp.on = 0;
    if (a->doc) {
        if (!strcmp(a->doc->path, path)) { /* the same note: only move */
            if (cursor != KEEP)
                ed_set_cursor(&a->doc->ed, cursor, 0);
            a->follow = 1;
            return 0;
        }
        if (doc_flush(a->doc, now, 0) != 0)
            set_msg(a, "The previous note could not be saved; its text is kept in its buffer.", 1);
        if (a->nhist)
            a->hist[a->hpos].cur = a->doc->ed.cur;
    }
    int at = -1;
    for (int i = 0; i < a->ndocs; i++)
        if (!strcmp(a->docs[i]->path, path))
            at = i;
    if (at < 0) {
        if (a->ndocs == MAX_DOCS)
            evict_one(a);
        if (a->ndocs == MAX_DOCS) {
            set_msg(a, "Too many edited notes are open.", 1);
            return -1;
        }
        doc_t *d = malloc(sizeof *d);
        char err[300];
        if (!d || doc_open(d, path, a->backup, err, sizeof err) != 0) {
            if (d)
                set_msg(a, err, 1);
            free(d);
            return -1;
        }
        setup_doc(a, d);
        memmove(a->docs + 1, a->docs, (size_t)a->ndocs * sizeof *a->docs);
        a->docs[0] = d;
        a->ndocs++;
    } else {
        to_front(a, at);
    }
    a->doc = a->docs[0];
    a->conflict_hidden = 0;
    a->idx_at = 0;
    app_geometry(a);
    if (at >= 0)
        doc_check(a->doc, now); /* it may have changed while in the background */
    if (cursor != KEEP)
        ed_set_cursor(&a->doc->ed, cursor, 0);
    if (push)
        hist_push(a, path, a->doc->ed.cur);
    a->follow = 1;
    nav_save_last(a);
    panels_reveal(a);
    return 0;
}

/* put the cursor on a heading or ^block of the current note */
static void go_sub(app_t *a, const char *sub)
{
    char want[1024];
    size_t wn = strlen(sub);
    if (!wn || wn >= sizeof want)
        return;
    int is_block = sub[0] == '^';
    const char *w = sub + (is_block ? 1 : 0);
    wn = utf8_norm(w, wn - (is_block ? 1 : 0), want);
    ed_t *e = &a->doc->ed;
    ed_sync_states(e);
    char got[1024];
    for (size_t l = 0; l < e->b.nl; l++) {
        ed_fetch(e, l);
        md_parse(e->s, e->sn, e->b.bs[l], l == 0, &e->ml);
        for (size_t k = 0; k < e->ml.nev; k++) {
            const md_ev_t *v = &e->ml.ev[k];
            if (v->kind != (is_block ? MD_EV_BLOCKID : MD_EV_HEADING) || v->target_len >= sizeof got)
                continue;
            size_t gn = utf8_norm(e->s + v->target, v->target_len, got);
            if (gn == wn && !memcmp(got, want, wn)) {
                ed_set_cursor(e, buf_line_start(&e->b, l), 0);
                return;
            }
        }
    }
    set_msg(a, "That place was not found in the note.", 1);
}

int nav_open_rel(app_t *a, const char *rel, const char *sub)
{
    char full[PATH_MAX + 1];
    if ((size_t)snprintf(full, sizeof full, "%s/%s", a->v->root, rel) >= sizeof full)
        return -1;
    /* the index only holds paths the walk found, but the disk may have moved on */
    int fd = vault_openat(a->v->rootfd, rel, O_RDONLY | O_NONBLOCK);
    if (fd < 0 && errno != ENOENT) {
        set_msg(a, "Cannot open the file: it is a link or outside the vault.", 1);
        return -1;
    }
    if (fd >= 0)
        close(fd);
    if (nav_open_path(a, full, KEEP, 1) != 0)
        return -1;
    if (sub && *sub)
        go_sub(a, sub);
    return 0;
}

/* a new note's name: no way out of the vault, no hidden files */
int nav_safe_rel(const char *s, size_t n, char *out, size_t cap)
{
    while (n && s[n - 1] == ' ')
        n--;
    while (n && *s == ' ') {
        s++;
        n--;
    }
    if (!n || n + 4 >= cap || s[0] == '/')
        return -1;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f || c == '\\' || c == ':')
            return -1;
        if ((i == 0 || s[i - 1] == '/') && c == '.')
            return -1; /* "..", ".x" */
    }
    memcpy(out, s, n);
    out[n] = '\0';
    if (!(n >= 3 && !strcasecmp(out + n - 3, ".md")))
        memcpy(out + n, ".md", 4);
    return 0;
}

void nav_make_parents(int rootfd, const char *rel)
{
    char p[PATH_MAX];
    snprintf(p, sizeof p, "%s", rel);
    for (char *s = p; (s = strchr(s, '/')); s++) {
        *s = '\0';
        (void)!mkdirat(rootfd, p, 0777);
        *s = '/';
    }
}

int nav_create(app_t *a, const char *name, size_t n, const char *sub)
{
    if (!a->v) {
        set_msg(a, "This needs a vault.", 1);
        return -1;
    }
    char rel[PATH_MAX];
    if (nav_safe_rel(name, n, rel, sizeof rel) != 0) {
        set_msg(a, "Invalid name for a note.", 1);
        return -1;
    }
    nav_make_parents(a->v->rootfd, rel);
    return nav_open_rel(a, rel, sub);
}

static void go_hist(app_t *a, int pos)
{
    char *path = strdup(a->hist[pos].path);
    size_t cur = a->hist[pos].cur;
    if (!path)
        return;
    if (a->doc && a->nhist)
        a->hist[a->hpos].cur = a->doc->ed.cur;
    int r = nav_open_path(a, path, cur, 0);
    free(path);
    if (r == 0)
        a->hpos = pos;
}

void nav_back(app_t *a)
{
    if (a->hpos > 0)
        go_hist(a, a->hpos - 1);
}

void nav_forward(app_t *a)
{
    if (a->hpos + 1 < a->nhist)
        go_hist(a, a->hpos + 1);
}

/* ---- following links -------------------------------------------------- */

static void ask_open(app_t *a, const char *what)
{
    a->confirm_kind = ASK_OPEN;
    snprintf(a->confirm, sizeof a->confirm, "%s", what);
}

static void do_rename(app_t *a)
{
    const char *rel = nav_rel(a, a->doc);
    char old[PATH_MAX], err[300];
    if (!rel)
        return;
    snprintf(old, sizeof old, "%s", rel);
    sbuf_t failed = {0};
    if (ops_rename(a, old, a->confirm_arg, &failed, err, sizeof err) != 0) {
        set_msg(a, err, 1);
    } else if (failed.len) {
        views_report(a, failed.p, failed.len);
    } else {
        set_msg(a, "renamed", 0);
    }
    sb_free(&failed);
    nav_save_last(a);
    panels_reveal(a);
    a->pn.links_doc = NULL;
}

static void do_delete(app_t *a)
{
    const char *rel = nav_rel(a, a->doc);
    char name[PATH_MAX], err[300];
    if (!rel)
        return;
    snprintf(name, sizeof name, "%s", rel);
    doc_t *d = a->doc;
    if (d->job_on || (doc_dirty(d) && doc_flush(d, mono_ns(), 0) != 0)) {
        set_msg(a, "The note could not be saved, so it was not moved to the trash.", 1);
        return;
    }
    if (ops_delete(a, name, err, sizeof err) != 0) {
        set_msg(a, err, 1);
        return;
    }
    /* the buffer goes with the file: nothing may save it back */
    doc_close(d);
    free(d);
    memmove(a->docs, a->docs + 1, (size_t)(a->ndocs - 1) * sizeof *a->docs);
    a->ndocs--;
    a->doc = NULL;
    char next[PATH_MAX + 1];
    if (a->ndocs)
        snprintf(next, sizeof next, "%s", a->docs[0]->path);
    else
        snprintf(next, sizeof next, "%.4000s/Untitled.md", a->v->root);
    nav_open_path(a, next, KEEP, 1);
    set_msg(a, "moved to the trash", 0);
}

void nav_ask_rename(app_t *a, const char *name, size_t n)
{
    const char *rel = nav_rel(a, a->doc);
    char nw[PATH_MAX];
    ops_plan_t pl;
    if (!rel || ops_new_path(a, rel, name, n, nw, sizeof nw) != 0) {
        set_msg(a, "Invalid name for a note.", 1);
        return;
    }
    if (!strcmp(nw, rel))
        return;
    if (ops_plan(a, rel, &pl) != 0) {
        set_msg(a, "Save the note before renaming it.", 1);
        return;
    }
    snprintf(a->confirm_arg, sizeof a->confirm_arg, "%s", nw);
    a->confirm_kind = ASK_RENAME;
    snprintf(a->confirm, sizeof a->confirm, "Rename and update %d link(s) in %d file(s)? y/n", pl.links, pl.sources);
}

void nav_ask_delete(app_t *a)
{
    const char *rel = nav_rel(a, a->doc);
    if (!rel) {
        set_msg(a, "This needs a vault.", 1);
        return;
    }
    if (!a->doc->disk.exists) {
        set_msg(a, "The note is not on disk yet.", 1);
        return;
    }
    a->confirm_kind = ASK_DELETE;
    snprintf(a->confirm, sizeof a->confirm, "Move to trash: %.3000s ? y/n", rel);
}

void nav_confirm_yes(app_t *a)
{
    char what[sizeof a->confirm];
    snprintf(what, sizeof what, "%s", a->confirm);
    a->confirm[0] = '\0';
    if (a->confirm_kind == ASK_RENAME) {
        do_rename(a);
        return;
    }
    if (a->confirm_kind == ASK_DELETE) {
        do_delete(a);
        return;
    }
    pid_t p = fork();
    if (p == 0) {
        /* a grandchild, so no zombie and no waiting */
        if (fork() != 0)
            _exit(0);
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) {
            dup2(nul, 0);
            dup2(nul, 1);
            dup2(nul, 2);
        }
        sigset_t all;
        sigemptyset(&all);
        sigprocmask(SIG_SETMASK, &all, NULL);
        execlp("xdg-open", "xdg-open", what, (char *)NULL);
        _exit(127);
    }
    if (p > 0)
        while (waitpid(p, NULL, 0) < 0 && errno == EINTR) {
        }
}

static int web_scheme(const char *s, size_t n)
{
    return (n > 7 && !strncasecmp(s, "http://", 7)) || (n > 8 && !strncasecmp(s, "https://", 8)) ||
           (n > 7 && !strncasecmp(s, "mailto:", 7));
}

static uint32_t current_note(app_t *a)
{
    const char *r = nav_rel(a, a->doc);
    return r && a->v ? idx_find(&a->v->ix, r) : IDX_NONE;
}

static void open_target(app_t *a, const char *t, size_t n, const char *sub, int embed)
{
    if (!a->v) {
        set_msg(a, "Links need a vault.", 1);
        return;
    }
    index_t *ix = &a->v->ix;
    uint32_t id = idx_resolve_text(ix, t, n, current_note(a));
    if (id == IDX_NONE) {
        if (embed) {
            set_msg(a, "The file is not in the vault.", 1);
            return;
        }
        nav_create(a, t, n, sub);
        return;
    }
    const note_t *N = &ix->notes[id];
    char rel[PATH_MAX];
    snprintf(rel, sizeof rel, "%s", idx_path(ix, N));
    if (N->flags & NOTE_ATTACH) {
        char full[PATH_MAX + 1];
        if ((size_t)snprintf(full, sizeof full, "%s/%s", a->v->root, rel) < sizeof full)
            ask_open(a, full);
        return;
    }
    nav_open_rel(a, rel, sub);
}

void nav_follow_target(app_t *a, int kind, const char *t, size_t n, const char *sub)
{
    if (kind == 1) {
        if (web_scheme(t, n))
            ask_open(a, t);
        else
            set_msg(a, "The link does not lead into the vault.", 1);
    } else if (!n) {
        go_sub(a, sub);
    } else {
        open_target(a, t, n, sub, kind == 2);
    }
}

/* the link the cursor is on, in e->ml, or NULL */
static const md_ev_t *link_here(ed_t *e)
{
    ed_sync_states(e);
    size_t l = buf_line_of(&e->b, e->cur);
    ed_fetch(e, l);
    size_t rel = e->cur - buf_line_start(&e->b, l);
    md_parse(e->s, e->sn, e->b.bs[l], l == 0, &e->ml);
    for (size_t k = 0; k < e->ml.nev; k++) {
        const md_ev_t *v = &e->ml.ev[k];
        if (v->kind <= MD_EV_URL && rel >= v->off && rel <= v->off + v->len)
            return v;
    }
    return NULL;
}

int nav_on_link(app_t *a) { return link_here(&a->doc->ed) != NULL; }

void nav_follow(app_t *a)
{
    ed_t *e = &a->doc->ed;
    const md_ev_t *hit = link_here(e);
    if (!hit) {
        set_msg(a, "The cursor is not on a link.", 0);
        return;
    }
    char t[4096], sub[512] = "";
    if (hit->target_len >= sizeof t)
        return;
    memcpy(t, e->s + hit->target, hit->target_len);
    t[hit->target_len] = '\0';
    if (hit->sub_len && hit->sub_len < sizeof sub) {
        memcpy(sub, e->s + hit->sub, hit->sub_len);
        sub[hit->sub_len] = '\0';
    }
    switch (hit->kind) {
    case MD_EV_URL:
        ask_open(a, t);
        break;
    case MD_EV_WIKI:
    case MD_EV_EMBED:
        if (!hit->target_len)
            go_sub(a, sub); /* [[#heading]] of this note */
        else {
            char tb[4096];
            const char *src = nav_rel(a, a->doc);
            int tl = t[0] == '.' ? idx_link_target(src ? src : "", t, hit->target_len, tb, sizeof tb) : -1;
            open_target(a, tl > 0 ? tb : t, tl > 0 ? (size_t)tl : hit->target_len, sub, hit->kind == MD_EV_EMBED);
        }
        break;
    default: {
        if (web_scheme(t, hit->target_len)) {
            ask_open(a, t);
            break;
        }
        char tb[4096];
        const char *src = nav_rel(a, a->doc);
        int tl = idx_link_target(src ? src : "", t, hit->target_len, tb, sizeof tb);
        if (tl <= 0) {
            set_msg(a, "The link does not lead into the vault.", 1);
            break;
        }
        const char *hash = strchr(t, '#');
        open_target(a, tb, (size_t)tl, hash ? hash + 1 : "", hit->kind == MD_EV_IMAGE);
        break;
    }
    }
}

void nav_mark_links(void *ctx, const char *s, size_t n, md_line_t *m)
{
    app_t *a = ctx;
    (void)n;
    if (!a->v || !a->v->ix.ready || m->oom)
        return;
    index_t *ix = &a->v->ix;
    uint32_t here = IDX_NONE;
    int looked = 0;
    for (size_t k = 0; k < m->nev; k++) {
        const md_ev_t *v = &m->ev[k];
        uint32_t id;
        if (v->kind > MD_EV_IMAGE || !v->target_len)
            continue;
        if (!looked) {
            here = current_note(a);
            looked = 1;
        }
        char tb[4096];
        const char *raw, *src = nav_rel(a, a->doc);
        size_t rawn;
        if (v->kind == MD_EV_URL)
            continue;
        if (!idx_event_target(src ? src : "", v, s, tb, sizeof tb, &raw, &rawn) || !rawn)
            continue;
        id = idx_resolve_text(ix, raw, rawn, here);
        if (id != IDX_NONE)
            continue;
        for (size_t i = v->off; i < v->off + v->len && i < m->n; i++)
            if (m->a[i] & MD_LINK)
                m->a[i] |= MD_COMMENT; /* LINK + COMMENT: nothing there */
    }
}

void nav_goto_line(app_t *a, size_t line)
{
    ed_t *e = &a->doc->ed;
    if (line >= e->b.nl)
        line = e->b.nl - 1;
    ed_set_cursor(e, buf_line_start(&e->b, line), 0);
    a->follow = 1;
}

/* ---- the quick switcher ----------------------------------------------- */

void nav_sw_refresh(app_t *a)
{
    sw_t *s = &a->sw;
    s->sel = 0;
    s->n = 0;
    if (!a->v || s->mode != SW_OPEN)
        return;
    uint32_t boost[MAX_DOCS];
    int nb = 0;
    for (int i = 1; i < a->ndocs; i++) {
        const char *r = nav_rel(a, a->docs[i]);
        uint32_t id = r ? idx_find(&a->v->ix, r) : IDX_NONE;
        if (id != IDX_NONE)
            boost[nb++] = id;
    }
    s->n = sw_search(&a->v->ix, s->q, s->qn, boost, nb, s->it, SW_MAX);
}

void nav_sw_open(app_t *a, int mode)
{
    if (!a->v) {
        set_msg(a, "This needs a vault.", 1);
        return;
    }
    a->sw.mode = mode;
    a->sw.qn = 0;
    a->comp.on = 0;
    nav_sw_refresh(a);
}

/* ---- [[ completion ---------------------------------------------------- */

void nav_comp_update(app_t *a)
{
    comp_t *c = &a->comp;
    ed_t *e = &a->doc->ed;
    size_t x, y;
    c->on = 0;
    if (!a->v || e->readonly || ed_sel_range(e, &x, &y))
        return;
    ed_sync_states(e);
    size_t l = buf_line_of(&e->b, e->cur);
    if (!md_state_text(e->b.bs[l]))
        return;
    ed_fetch(e, l);
    size_t ls = buf_line_start(&e->b, l), rel = e->cur - ls, st = (size_t)-1;
    for (size_t i = rel; i >= 2 && rel - i <= 200; i--) {
        if (e->s[i - 1] == '[' && e->s[i - 2] == '[') {
            st = i;
            break;
        }
        if (e->s[i - 1] == ']' || e->s[i - 1] == '|')
            break;
    }
    if (st == (size_t)-1) {
        c->dismissed = (size_t)-1;
        return;
    }
    if (c->dismissed == ls + st)
        return;
    md_parse(e->s, e->sn, e->b.bs[l], l == 0, &e->ml);
    if (e->ml.oom || (e->ml.a[st - 1] & MD_CODE))
        return;
    /* notes that are open come first */
    uint32_t boost[16];
    int nb = 0;
    for (int i = 1; i < a->ndocs && nb < 16; i++) {
        const char *r = nav_rel(a, a->docs[i]);
        uint32_t id = r ? idx_find(&a->v->ix, r) : IDX_NONE;
        if (id != IDX_NONE)
            boost[nb++] = id;
    }
    c->n = sw_search(&a->v->ix, e->s + st, rel - st, boost, nb, c->it, COMP_MAX);
    c->sel = 0;
    c->start = ls + st;
    c->on = c->n > 0;
}

void nav_comp_accept(app_t *a)
{
    comp_t *c = &a->comp;
    ed_t *e = &a->doc->ed;
    index_t *ix = &a->v->ix;
    const sw_item_t *it = &c->it[c->sel];
    size_t nn;
    const char *name = idx_link_name(ix, it->note, current_note(a), &nn);
    char ins[1400];
    int k;
    if (it->alias >= 0) {
        const uint32_t *al = &ix->notes[it->note].aliases[(size_t)it->alias * 3];
        k = snprintf(ins, sizeof ins, "%.*s|%.*s", (int)nn, name, (int)al[1], ix->str + al[0]);
    } else {
        k = snprintf(ins, sizeof ins, "%.*s", (int)nn, name);
    }
    if (k <= 0 || (size_t)k + 3 >= sizeof ins)
        return;
    size_t nins = (size_t)k, cur = e->cur, end = buf_line_end(&e->b, buf_line_of(&e->b, cur)), j = cur;
    int closed = 0;
    while (j + 1 < end + 0 && !closed) {
        unsigned char ch = buf_at(&e->b, j);
        if (ch == ']' && buf_at(&e->b, j + 1) == ']')
            closed = 1;
        else if (ch == '[' || ch == '|')
            break;
        else
            j++;
    }
    size_t ndel = closed ? j - c->start : cur - c->start;
    if (!closed) {
        memcpy(ins + nins, "]]", 2);
        nins += 2;
    }
    ed_replace_range(e, c->start, ndel, ins, nins, c->start + (closed ? nins + 2 : nins));
    c->on = 0;
    c->dismissed = (size_t)-1;
}

/* ---- finishing -------------------------------------------------------- */

int nav_flush_all(app_t *a, uint64_t now, int copy_on_conflict)
{
    int rc = 0;
    for (int i = 0; i < a->ndocs; i++)
        if (doc_flush(a->docs[i], now, copy_on_conflict) != 0)
            rc = -1;
    return rc;
}

void nav_free(app_t *a)
{
    for (int i = 0; i < a->ndocs; i++) {
        doc_close(a->docs[i]);
        free(a->docs[i]);
    }
    a->ndocs = 0;
    a->doc = NULL;
    hist_clear_from(a, 0);
}

void nav_backup_root(char *out, size_t cap)
{
    const char *x = getenv("XDG_STATE_HOME"), *h = getenv("HOME");
    out[0] = '\0';
    if (x && x[0] == '/')
        snprintf(out, cap, "%.4000s/dcnotes/backup", x);
    else if (h && h[0] == '/')
        snprintf(out, cap, "%.4000s/.local/state/dcnotes/backup", h);
}

static int last_path(const app_t *a, char *out, size_t cap)
{
    const char *x = getenv("XDG_STATE_HOME"), *h = getenv("HOME");
    uint64_t v = save_hash(SAVE_HASH_INIT, a->v->root, strlen(a->v->root));
    int k;
    if (x && x[0] == '/')
        k = snprintf(out, cap, "%.4000s/dcnotes/last-%016llx", x, (unsigned long long)v);
    else if (h && h[0] == '/')
        k = snprintf(out, cap, "%.4000s/.local/state/dcnotes/last-%016llx", h, (unsigned long long)v);
    else
        return -1;
    return k > 0 && (size_t)k < cap ? 0 : -1;
}

void nav_save_last(const app_t *a)
{
    char p[PATH_MAX];
    const char *rel = a->doc ? nav_rel(a, a->doc) : NULL;
    if (!rel || last_path(a, p, sizeof p) != 0)
        return;
    char *sl = strrchr(p, '/');
    *sl = '\0';
    char *up = strrchr(p, '/');
    if (up) {
        *up = '\0';
        (void)!mkdir(p, 0700);
        *up = '/';
    }
    (void)!mkdir(p, 0700);
    *sl = '/';
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd >= 0) {
        (void)!write(fd, rel, strlen(rel));
        close(fd);
    }
}

int nav_load_last(const app_t *a, char *rel, size_t cap)
{
    char p[PATH_MAX];
    if (last_path(a, p, sizeof p) != 0)
        return -1;
    int fd = open(p, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return -1;
    ssize_t r = read(fd, rel, cap - 1);
    close(fd);
    if (r <= 0)
        return -1;
    rel[r] = '\0';
    char tmp[PATH_MAX];
    return nav_safe_rel(rel, (size_t)r, tmp, sizeof tmp);
}

void nav_rename_open(app_t *a)
{
    const char *rel = nav_rel(a, a->doc);
    if (!rel) {
        set_msg(a, "This needs a vault.", 1);
        return;
    }
    nav_sw_open(a, SW_RENAME);
    size_t n = strlen(rel);
    if (n >= 3 && !strcasecmp(rel + n - 3, ".md"))
        n -= 3;
    if (n >= sizeof a->sw.q)
        n = sizeof a->sw.q - 1;
    memcpy(a->sw.q, rel, n);
    a->sw.qn = n;
}
