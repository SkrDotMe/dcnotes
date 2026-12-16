/* main.c - dcnotes: keys and the event loop.
 *
 * One poll() waits on a signalfd, the keyboard, inotify and the save child.
 * While the vault is being walked the loop runs in slices of a few
 * milliseconds and checks the keyboard between them.  When nothing is
 * happening, nothing runs. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app.h"
#include "batch.h"
#include "input.h"
#include "menu.h"
#include "nav.h"
#include "read.h"
#include "render.h"
#include "terminal.h"
#include "theme.h"
#include "utf8.h"
#include "util.h"

#define ESC_NS    (25 * NS_PER_MS)
#define SLICE_NS  (8 * NS_PER_MS)
#define IDX_NS    (300 * NS_PER_MS)
#define RESCAN_NS (30 * NS_PER_SEC)
#define PASTE_MAX (64u << 20)
#define DEFAULT_NOTE "Untitled.md"

static app_t A;
static int g_quit, g_killed, g_paste, g_paste_cr, g_quit_armed;
static uint64_t g_idx_rev;
static sbuf_t g_pasted;
static char *g_clip;
static size_t g_clip_n;

/* ---- clipboard -------------------------------------------------------- */

typedef struct {
    const char *p;
    size_t      n;
} text_t;

static int gen_text(void *ctx, sink_t *s)
{
    text_t *t = ctx;
    sink_put(s, t->p, t->n);
    return 0;
}

static void copy_selection(void)
{
    size_t n;
    char *p = ed_selection(&A.doc->ed, &n);
    if (!p)
        return;
    free(g_clip);
    g_clip = p;
    g_clip_n = n;
    A.can_paste = 1;
    char msg[256];
    text_t t = {p, n};
    int r = clip_copy(&A.clip, gen_text, &t, "selection", msg, sizeof msg);
    set_msg(&A, msg, r != 0);
}

static void sw_type(const char *p, size_t n);

static void finish_paste(void)
{
    ed_t *e = &A.doc->ed;
    if (!g_pasted.len)
        return;
    if (A.sw.mode != SW_OFF) {
        sw_type(g_pasted.p, g_pasted.len);
        g_pasted.len = 0;
        return;
    }
    if (A.lv.mode != LV_OFF || A.find.on) { /* typed in one key at a time */
        for (size_t i = 0; i < g_pasted.len;) {
            uint32_t cp;
            int l = utf8_decode((const unsigned char *)g_pasted.p + i, g_pasted.len - i, &cp);
            i += l > 0 ? (size_t)l : 1;
            if (l <= 0 || cp < 0x20)
                continue;
            if (A.find.on)
                find_key(&A, (int)cp, 0);
            else
                views_key(&A, (int)cp, 0);
        }
        g_pasted.len = 0;
        return;
    }
    if (!strcmp(e->eol, "\r\n")) { /* pasted lines take the note's line ending */
        sbuf_t c = {0};
        int bad = 0;
        for (size_t i = 0; i < g_pasted.len && !bad; i++)
            bad = g_pasted.p[i] == '\n' ? sb_put(&c, "\r\n", 2) : sb_put(&c, g_pasted.p + i, 1);
        if (!bad)
            ed_insert(e, c.p, c.len);
        else
            e->oom = 1;
        sb_free(&c);
    } else {
        ed_insert(e, g_pasted.p, g_pasted.len);
    }
    g_pasted.len = 0;
}

static void paste_key(const kev_t *k)
{
    if (k->mod & MOD_ALT || k->key == KEY_ESC || g_pasted.len > PASTE_MAX)
        return;
    int r = 0;
    if (k->key == KEY_ENTER) {
        if (!(g_paste_cr && !k->cr)) /* CR LF is one line break */
            r = sb_put(&g_pasted, "\n", 1);
        g_paste_cr = k->cr;
        if (r)
            A.doc->ed.oom = 1;
        return;
    }
    g_paste_cr = 0;
    if (k->key == '\t' || (k->key >= 0x20 && k->key < 0x110000 && k->key != 0x7f)) {
        char u[4];
        size_t l = utf8_encode((uint32_t)k->key, u);
        if (sb_put(&g_pasted, u, l))
            A.doc->ed.oom = 1;
    }
}

/* ---- the quick switcher ----------------------------------------------- */

static void sw_refresh(void) { nav_sw_refresh(&A); }

static void sw_type(const char *p, size_t n)
{
    sw_t *s = &A.sw;
    for (size_t i = 0; i < n && s->qn + 1 < sizeof s->q; i++)
        if (p[i] != '\n' && p[i] != '\r' && p[i] != '\t')
            s->q[s->qn++] = p[i];
    sw_refresh();
}

static void sw_key(const kev_t *k)
{
    sw_t *s = &A.sw;
    int key = k->key;
    switch (key) {
    case KEY_ESC:
        s->mode = SW_OFF;
        return;
    case KEY_UP:
        if (s->sel)
            s->sel--;
        return;
    case KEY_DOWN:
        if (s->sel + 1 < s->n)
            s->sel++;
        return;
    case KEY_ENTER: {
        int mode = s->mode;
        s->mode = SW_OFF;
        if (mode == SW_RENAME) {
            nav_ask_rename(&A, s->q, s->qn);
        } else if (mode == SW_OPEN && s->n > 0) {
            char rel[PATH_MAX];
            snprintf(rel, sizeof rel, "%s", idx_path(&A.v->ix, &A.v->ix.notes[s->it[s->sel].note]));
            nav_open_rel(&A, rel, NULL);
        } else if (s->qn) {
            nav_create(&A, s->q, s->qn, NULL);
        }
        return;
    }
    case KEY_BS:
        if (s->qn) {
            s->qn--;
            while (s->qn && (s->q[s->qn] & 0xc0) == 0x80)
                s->qn--;
        } else {
            s->mode = SW_OFF;
            return;
        }
        sw_refresh();
        return;
    case 21: /* Ctrl-U */
        s->qn = 0;
        sw_refresh();
        return;
    default:
        if (key >= 0x20 && key < 0x110000 && key != 0x7f && !k->mod) {
            char u[4];
            size_t l = utf8_encode((uint32_t)key, u);
            sw_type(u, l);
        }
        return;
    }
}

/* ---- keys ------------------------------------------------------------- */

static void do_quit(void)
{
    if (g_quit_armed || nav_flush_all(&A, mono_ns(), 0) == 0) {
        g_quit = 1;
        return;
    }
    g_quit_armed = 1;
    set_msg(&A, "Changes could not be saved. Ctrl-Q again discards them.", 1);
}

static void conflict_key(const kev_t *k)
{
    doc_t *d = A.doc;
    uint64_t now = mono_ns();
    if (k->key == KEY_ESC) {
        A.conflict_hidden = 1;
    } else if (d->conflict == CONFLICT_CHANGED && k->key == 'r') {
        doc_reload(d, now);
    } else if (d->conflict == CONFLICT_CHANGED && k->key == 'k') {
        doc_keep_mine(d, now);
    } else if (d->conflict == CONFLICT_CHANGED && k->key == 'c') {
        doc_save_copy(d, now);
    } else if (d->conflict == CONFLICT_CHANGED && k->key == 'd') {
        views_open(&A, LV_DIFF);
    } else if (d->conflict == CONFLICT_GONE && k->key == 's') {
        doc_recreate(d, now);
    }
}

static void mouse_key(const kev_t *k)
{
    ed_t *e = &A.doc->ed;
    int rows = app_text_rows(&A), left = k->mx < A.lw, right = A.rw && k->mx >= A.cols - A.rw;
    int wheel = k->mb == 64 || k->mb == 65, ry = k->my - app_text_top(&A);
    if (!wheel && (ry < 0 || ry >= rows)) /* the header, the footer, the lines */
        return;
    if (left || right) {
        if (wheel)
            panels_wheel(&A, left, k->mb == 64 ? -3 : 3);
        else if (k->mb == 0 && !k->mrelease)
            panels_click(&A, left, ry);
        return;
    }
    if (A.read.on) {
        if (wheel)
            read_scroll(&A, k->mb == 64 ? -3 : 3);
        else if (k->mb == 0 && !k->mrelease)
            read_click(&A, ry, k->mx - A.x0 - A.margin);
        return;
    }
    if (wheel) {
        ed_scroll(e, rows, k->mb == 64 ? -3 : 3);
        A.follow = 0;
        return;
    }
    int motion = k->mb & 128;
    if ((k->mb & 3) != 0 || k->mrelease)
        return;
    size_t off;
    if (ed_offset_at(e, ry, k->mx - A.x0 - A.margin, rows, &off) == 0) {
        ed_set_cursor(e, off, motion || (k->mod & MOD_SHIFT));
        if ((k->mod & MOD_CTRL) && !motion)
            nav_follow(&A);
    }
    A.follow = 1;
    if (A.pn.focus != FOCUS_TEXT) {
        A.pn.focus = FOCUS_TEXT;
        app_geometry(&A);
    }
}

static void edit_key(const kev_t *k)
{
    ed_t *e = &A.doc->ed;
    int key = k->key, sh = (k->mod & MOD_SHIFT) != 0, ctrl = (k->mod & MOD_CTRL) != 0;
    int rows = app_text_rows(&A);
    if (k->mod & MOD_ALT) {
        switch (key) {
        case 'x': ed_toggle_task(e); break;
        case 'i': ed_format(e, "*"); break;
        case 'm': ed_format(e, "**"); break;
        case 'p':
            e->preview = !e->preview;
            set_msg(&A, e->preview ? "preview" : "source", 0);
            break;
        default: break;
        }
        return;
    }
    switch (key) {
    case KEY_LEFT: ctrl ? ed_word_left(e, sh) : ed_left(e, sh); break;
    case KEY_RIGHT: ctrl ? ed_word_right(e, sh) : ed_right(e, sh); break;
    case KEY_UP: ed_vertical(e, -1, sh); break;
    case KEY_DOWN: ed_vertical(e, 1, sh); break;
    case KEY_PGUP: ed_page(e, -1, rows, sh); break;
    case KEY_PGDN: ed_page(e, 1, rows, sh); break;
    case KEY_HOME: ctrl ? ed_doc_home(e, sh) : ed_home(e, sh); break;
    case KEY_END: ctrl ? ed_doc_end(e, sh) : ed_end(e, sh); break;
    case KEY_ENTER: ed_newline(e); break;
    case KEY_BS: ed_backspace(e); break;
    case KEY_DEL: ed_delete(e); break;
    case KEY_BTAB: ed_outdent(e); break;
    case '\t': ed_tab(e); break;
    case 1: ed_select_all(e); break;
    case 3: copy_selection(); break;
    case 24:
        copy_selection();
        ed_delete_selection(e);
        break;
    case 22:
        if (g_clip)
            ed_insert(e, g_clip, g_clip_n);
        break;
    case 26: ed_undo(e); break;
    case 25: ed_redo(e); break;
    case 23: ed_delete_word_left(e); break;
    case 12: render_invalidate(1); break;
    default:
        if (key >= 0x20 && key < 0x110000 && key != 0x7f)
            ed_type(e, (unsigned)key);
        break;
    }
}

static int comp_key(const kev_t *k)
{
    comp_t *c = &A.comp;
    if (!c->on || k->mod)
        return 0;
    switch (k->key) {
    case KEY_UP:
        if (c->sel)
            c->sel--;
        return 1;
    case KEY_DOWN:
        if (c->sel + 1 < c->n)
            c->sel++;
        return 1;
    case KEY_ENTER:
    case '\t':
        nav_comp_accept(&A);
        return 1;
    case KEY_ESC:
        c->dismissed = c->start;
        c->on = 0;
        return 1;
    default:
        return 0;
    }
}

static void dispatch(const kev_t *k);

static void handle_key(const kev_t *k)
{
    doc_t *d = A.doc;
    if (k->key == KEY_PASTE_BEGIN) {
        A.menu.on = 0;
        g_paste = 1;
        g_paste_cr = 0;
        return;
    }
    if (k->key == KEY_PASTE_END) {
        g_paste = 0;
        if ((d->conflict && !A.conflict_hidden && A.sw.mode == SW_OFF) ||
            (A.read.on && A.sw.mode == SW_OFF && A.lv.mode == LV_OFF && !A.find.on))
            g_pasted.len = 0; /* nothing is typed into a note being read */
        else
            finish_paste();
        A.follow = 1;
        nav_comp_update(&A);
        return;
    }
    if (g_paste) {
        paste_key(k);
        return;
    }
    if (k->key == KEY_FOCUS_IN) {
        doc_check(d, mono_ns());
        if (A.v)
            vault_rescan(A.v);
        return;
    }
    if (k->key == KEY_FOCUS_OUT) {
        doc_save_soon(d);
        return;
    }
    if (k->key == KEY_UNKNOWN)
        return;
    if (k->key != 17)
        g_quit_armed = 0;
    kev_t out;
    if (A.menu.on) {
        if (menu_key(&A, k, &out))
            dispatch(&out);
        return;
    }
    if (k->key == KEY_ESC && menu_open(&A))
        return;
    dispatch(k);
}

/* a key, typed or chosen from the menu, goes to what is in front */
static void dispatch(const kev_t *k)
{
    doc_t *d = A.doc;
    if (k->key == 17 && !k->mod) {
        do_quit();
        return;
    }
    if (A.confirm[0]) {
        if (k->key == 'y' || k->key == 'Y' || k->key == KEY_ENTER)
            nav_confirm_yes(&A);
        A.confirm[0] = '\0';
        return;
    }
    if (A.sw.mode != SW_OFF) {
        if (k->key != KEY_MOUSE)
            sw_key(k);
        return;
    }
    if (A.lv.mode != LV_OFF) {
        if (k->key != KEY_MOUSE)
            views_key(&A, k->key, k->mod);
        return;
    }
    if (A.find.on) {
        if (k->key != KEY_MOUSE)
            find_key(&A, k->key, k->mod);
        return;
    }
    if (A.read.guide && k->key != KEY_MOUSE) {
        guide_key(&A, k->key);
        return;
    }
    if (!k->mod && k->key == KEY_F1) {
        guide_toggle(&A);
        return;
    }
    if ((k->mod & MOD_ALT) && k->key == 'h') {
        guide_toggle(&A);
        return;
    }
    if (d->conflict && !A.conflict_hidden) {
        conflict_key(k);
        return;
    }
    if (k->key == 19 && !k->mod) { /* Ctrl-S */
        A.conflict_hidden = 0;
        doc_save_soon(d);
        return;
    }
    if (k->key == KEY_MOUSE) {
        mouse_key(k);
        nav_comp_update(&A);
        return;
    }
    if (A.pn.focus != FOCUS_TEXT && !(k->mod & MOD_ALT) && k->key != 16 && k->key != 15 && k->key != 14) {
        panels_key(&A, k->key);
        return;
    }
    if (k->mod & MOD_ALT) {
        A.follow = 1;
        switch (k->key) {
        case KEY_LEFT: nav_back(&A); return;
        case KEY_RIGHT: nav_forward(&A); return;
        case KEY_ENTER:
            if (A.read.on)
                read_follow(&A);
            else
                nav_follow(&A);
            return;
        case 'e': read_toggle(&A); return;
        case 'w': panels_cycle(&A); return;
        case ',': panels_resize(&A, -2); return;
        case '.': panels_resize(&A, 2); return;
        case 't': panels_toggle(&A, 1); return;
        case 'b': panels_toggle(&A, 0); return;
        case 'f': views_open(&A, LV_SEARCH); return;
        case 'g': views_open(&A, LV_NEIGHBOURS); return;
        case 'o': views_open(&A, LV_OUTLINE); return;
        case 'd': views_daily(&A); return;
        case 'r': nav_rename_open(&A); return;
        default: break;
        }
    }
    if (!k->mod) {
        if (k->key == 15) { /* Ctrl-O */
            nav_sw_open(&A, SW_OPEN);
            return;
        }
        if (k->key == 14) { /* Ctrl-N */
            nav_sw_open(&A, SW_NEW);
            return;
        }
        if (k->key == 6 || k->key == 18) { /* Ctrl-F, Ctrl-R */
            if (A.read.on)
                read_toggle(&A); /* finding happens in the text */
            if (k->key == 6)
                find_open(&A);
            else
                find_replace_open(&A);
            return;
        }
        if (k->key == 16) { /* Ctrl-P */
            views_open(&A, LV_PALETTE);
            return;
        }
        if (k->key == 29) { /* Ctrl-] */
            if (A.read.on)
                read_follow(&A);
            else
                nav_follow(&A);
            A.follow = 1;
            return;
        }
    }
    A.msg[0] = '\0';
    if (A.read.on) { /* nothing below this may change the text */
        if (!k->mod)
            read_key(&A, k->key);
        return;
    }
    A.follow = 1;
    if (comp_key(k)) {
        if (!A.comp.on)
            nav_comp_update(&A);
        return;
    }
    edit_key(k);
    nav_comp_update(&A);
}

static void take_notes(void)
{
    doc_t *d = A.doc;
    ed_t *e = &d->ed;
    if (d->note[0]) {
        set_msg(&A, d->note, d->note_alert);
        d->note[0] = '\0';
    }
    if (e->denied) {
        set_msg(&A, d->too_big ? "read-only: the file is too large to edit" : "read-only", 1);
        e->denied = 0;
    }
    if (e->oom) {
        set_msg(&A, "out of memory: the change was not made", 1);
        e->oom = 0;
    }
}

/* ---- index upkeep ----------------------------------------------------- */

static void on_vault_event(void *ctx, int kind, const char *rel)
{
    (void)ctx;
    (void)kind;
    vault_update(A.v, rel);
    const char *cur = nav_rel(&A, A.doc);
    if (cur && !strcmp(cur, rel))
        doc_check_soon(A.doc, mono_ns());
}

static void on_solo_event(void *ctx, int kind, const char *rel)
{
    (void)ctx;
    (void)kind;
    (void)rel;
    doc_check_soon(A.doc, mono_ns());
}

/* the buffer as it is now goes to the index, also before it is saved */
static void index_buffer(void)
{
    const char *rel = nav_rel(&A, A.doc);
    uint32_t id = rel ? idx_find(&A.v->ix, rel) : IDX_NONE;
    if (id == IDX_NONE)
        return;
    const buf_t *b = &A.doc->ed.b;
    size_t n = buf_len(b);
    char *t = malloc(n + 1);
    if (!t)
        return;
    buf_copy(b, 0, n, t);
    idx_index_text(&A.v->ix, id, t, n, 0);
    free(t);
}

/* ---- main loop -------------------------------------------------------- */

static int detect_utf8(void)
{
    const char *v = getenv("LC_ALL");
    if (!v || !*v)
        v = getenv("LC_CTYPE");
    if (!v || !*v)
        v = getenv("LANG");
    if (!v || !*v)
        return 1;
    return strcasestr(v, "utf-8") || strcasestr(v, "utf8");
}

static int detect_colors(const config_t *c)
{
    const char *nc = getenv("NO_COLOR"), *t = getenv("TERM"), *ct = getenv("COLORTERM");
    if (c->no_colors || (nc && *nc) || !t || !strcmp(t, "dumb"))
        return CM_NONE;
    if ((ct && (strstr(ct, "truecolor") || strstr(ct, "24bit"))) || strstr(t, "direct"))
        return CM_TRUE;
    if (strstr(t, "256"))
        return CM_256;
    return CM_16;
}

static int run(void)
{
    sigset_t ss;
    sigemptyset(&ss);
    int sigs[] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGWINCH, SIGTSTP, SIGCONT};
    for (size_t i = 0; i < ARRAY_LEN(sigs); i++)
        sigaddset(&ss, sigs[i]);
    sigprocmask(SIG_BLOCK, &ss, NULL);
    int sfd = signalfd(-1, &ss, SFD_CLOEXEC | SFD_NONBLOCK);
    if (sfd < 0) {
        fprintf(stderr, "dcnotes: signalfd: %s\n", strerror(errno));
        return 2;
    }
    term_size(&A.cols, &A.rows);
    app_geometry(&A);
    term_install_fatal_handlers();
    if (term_open(!A.cfg.no_mouse) != 0) {
        fprintf(stderr, "dcnotes: cannot set up the terminal: %s\n", strerror(errno));
        close(sfd);
        return 2;
    }
    if (A.v)
        vault_step(A.v, 30 * NS_PER_MS); /* a small vault is ready for the first frame */
    if (A.v && (A.lw || A.rw))
        panels_refresh(&A, mono_ns());
    ed_follow(&A.doc->ed, app_text_rows(&A));
    render_frame(&A);

    unsigned char ib[4096];
    size_t il = 0;
    uint64_t esc_at = 0;
    int limited_said = 0;
    while (!g_quit && !g_killed && !term_dead()) {
        uint64_t now = mono_ns();
        int timeout = doc_timeout_ms(A.doc, now);
#define CAP(ms)                                 \
    do {                                        \
        int t_ = (ms);                          \
        if (timeout < 0 || t_ < timeout)        \
            timeout = t_;                       \
    } while (0)
#define UNTIL(at) ((at) > now ? (int)(((at) - now) / NS_PER_MS) + 1 : 0)
        if (A.msg[0])
            CAP(UNTIL(A.msg_until));
        if (il && esc_at)
            CAP(UNTIL(esc_at));
        if (A.idx_at)
            CAP(UNTIL(A.idx_at));
        if (A.rescan_at)
            CAP(UNTIL(A.rescan_at));
        if ((A.v && A.v->scanning) || A.lv.running)
            timeout = 0;
        else if (A.v && ((A.lw && A.pn.tree_gen != A.v->ix.gen) || (A.rw && A.pn.links_gen != A.v->ix.links_gen)))
            CAP(250); /* a panel is waiting for its rebuild */
        struct pollfd pf[4] = {{sfd, POLLIN, 0},
                               {g_in_fd, POLLIN, 0},
                               {A.v ? A.v->w.fd : A.solo.fd, POLLIN, 0},
                               {doc_job_fd(A.doc), POLLIN, 0}};
        int r = poll(pf, 4, timeout);
        if (r < 0 && errno != EINTR)
            break;
        int dirty = 0;
        now = mono_ns();

        if (pf[0].revents & POLLIN) {
            struct signalfd_siginfo si;
            while (read(sfd, &si, sizeof si) == (ssize_t)sizeof si) {
                switch (si.ssi_signo) {
                case SIGWINCH:
                    term_size(&A.cols, &A.rows);
                    app_geometry(&A);
                    dirty = 1;
                    break;
                case SIGTSTP:
                    term_close();
                    raise(SIGSTOP);
                    term_open(!A.cfg.no_mouse);
                    term_size(&A.cols, &A.rows);
                    app_geometry(&A);
                    dirty = 1;
                    break;
                case SIGCONT:
                    render_invalidate(1);
                    dirty = 1;
                    break;
                default:
                    g_killed = 1;
                    break;
                }
            }
        }
        if (pf[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            ssize_t n = read(g_in_fd, ib + il, sizeof ib - il);
            if (n > 0)
                il += (size_t)n;
            else if (n == 0 || (errno != EINTR && errno != EAGAIN))
                g_killed = 1;
        }
        if (il) {
            size_t o = 0;
            int flush = esc_at && now >= esc_at;
            while (o < il) {
                kev_t e;
                size_t u = input_decode(ib + o, il - o, flush, &e);
                if (!u)
                    break;
                o += u;
                handle_key(&e);
                dirty = 1;
                if (g_quit)
                    break;
            }
            memmove(ib, ib + o, il - o);
            il -= o;
            esc_at = il ? (esc_at ? esc_at : now + ESC_NS) : 0;
        }
        if (A.want_quit) {
            A.want_quit = 0;
            do_quit();
            dirty = 1;
        }
        if (g_quit || g_killed)
            break;
        if (A.lv.running)
            dirty |= views_step(&A, SLICE_NS);

        if (pf[2].revents & POLLIN) {
            if (A.v) {
                uint32_t g = A.v->ix.gen, lg = A.v->ix.links_gen;
                if (watch_read(&A.v->w, on_vault_event, NULL))
                    vault_rescan(A.v);
                dirty |= g != A.v->ix.gen || lg != A.v->ix.links_gen;
            } else {
                watch_read(&A.solo, on_solo_event, NULL);
            }
        }
        if (pf[3].revents & (POLLIN | POLLHUP | POLLERR)) {
            doc_job_poll(A.doc, now);
            dirty = 1;
        }
        if (A.v && A.v->scanning) {
            uint32_t was = A.v->ix.live;
            int ready = A.v->ix.ready;
            vault_step(A.v, SLICE_NS);
            if (was != A.v->ix.live || ready != A.v->ix.ready || !A.v->scanning)
                dirty = 1;
        }
        if (A.v && A.v->w.limited) {
            if (!limited_said) {
                limited_said = 1;
                set_msg(&A, "inotify limit reached: looking for changes every 30 s", 1);
                A.rescan_at = now + RESCAN_NS;
                dirty = 1;
            }
            if (A.rescan_at && now >= A.rescan_at) {
                vault_rescan(A.v);
                A.rescan_at = now + RESCAN_NS;
            }
        }
        int was_conflict = A.doc->conflict, was_job = A.doc->job_on;
        uint64_t rev = A.doc->ed.b.rev;
        doc_changed(A.doc, now);
        doc_tick(A.doc, now);
        if (A.doc->conflict != was_conflict) {
            if (A.doc->conflict)
                A.conflict_hidden = 0;
            dirty = 1;
        }
        if (A.doc->job_on != was_job || A.doc->ed.b.rev != rev)
            dirty = 1;
        if (A.v && A.doc->ed.b.rev != g_idx_rev) { /* each new text once */
            g_idx_rev = A.doc->ed.b.rev;
            A.idx_at = now + IDX_NS;
        }
        if (A.idx_at && now >= A.idx_at) {
            A.idx_at = 0;
            if (A.v)
                index_buffer();
        }
        if (A.doc->note[0] || A.doc->ed.denied || A.doc->ed.oom) {
            take_notes();
            dirty = 1;
        }
        if (A.msg[0] && now >= A.msg_until) {
            A.msg[0] = '\0';
            dirty = 1;
        }
        if (A.v && (A.lw || A.rw)) {
            uint32_t tg = A.pn.tree_gen, lg = A.pn.links_gen;
            panels_refresh(&A, now);
            dirty |= tg != A.pn.tree_gen || lg != A.pn.links_gen;
        }
        if (dirty) {
            if (A.follow)
                ed_follow(&A.doc->ed, app_text_rows(&A));
            menu_sync(&A);
            render_frame(&A);
        }
    }
    /* the session may be gone: everything still unsaved goes to disk */
    uint64_t now = mono_ns();
    int lost = !g_quit && nav_flush_all(&A, now, 1) != 0;
    term_close();
    close(sfd);
    if (lost) {
        fprintf(stderr, "dcnotes: unsaved changes could not be written\n");
        return 1;
    }
    return 0;
}

/* ---- where the vault is ----------------------------------------------- */

static int is_dir(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static int has_marker(const char *dir)
{
    char p[PATH_MAX + 16];
    snprintf(p, sizeof p, "%s/.obsidian", dir);
    if (is_dir(p))
        return 1;
    snprintf(p, sizeof p, "%s/.dcnotes", dir);
    return is_dir(p);
}

/* walk up from dir to a folder that is marked as a vault */
static int find_up(const char *dir, char *out, size_t cap)
{
    char p[PATH_MAX];
    if (!realpath(dir, p))
        return 0;
    for (;;) {
        if (has_marker(p)) {
            snprintf(out, cap, "%s", p);
            return 1;
        }
        char *sl = strrchr(p, '/');
        if (!sl || sl == p)
            return 0;
        *sl = '\0';
    }
}

/* an absolute path whose folder is real; the file itself may be a link or missing */
static int abs_file(const char *path, char *out, size_t cap)
{
    char dir[PATH_MAX], real[PATH_MAX];
    const char *sl = strrchr(path, '/'), *base = sl ? sl + 1 : path;
    if (!sl)
        snprintf(dir, sizeof dir, ".");
    else
        snprintf(dir, sizeof dir, "%.*s", sl == path ? 1 : (int)(sl - path), path);
    if (!realpath(dir, real))
        return -1;
    return (size_t)snprintf(out, cap, "%s/%s", real, base) < cap ? 0 : -1;
}

/* The vault setting; ~/ is the home folder.  1 = found, 0 = not set.  A vault
 * that is set but missing is an error (-1): the notes must not quietly go
 * somewhere else because a disk is not mounted. */
static int config_vault(char *root, char *err, size_t cap)
{
    const char *v = A.cfg.vault, *h = getenv("HOME");
    char p[PATH_MAX];
    if (!v[0])
        return 0;
    if (v[0] == '~' && (v[1] == '/' || !v[1]) && h && h[0] == '/')
        snprintf(p, sizeof p, "%.3000s%s", h, v + 1);
    else
        snprintf(p, sizeof p, "%s", v);
    if (realpath(p, root) && is_dir(root))
        return 1;
    root[0] = '\0';
    snprintf(err, cap, "the vault in the settings is not there: %.200s", v);
    return -1;
}

/* The vault in the home folder, for when there is no other.  It is not
 * ~/.dcnotes: that name would mark the whole home folder as a vault.
 * 1 = found, 2 = made now, 0 = not there, -1 = cannot be made. */
static int home_vault(char *root, int make, char *err, size_t cap)
{
    const char *x = getenv("XDG_DATA_HOME"), *h = getenv("HOME");
    char p[PATH_MAX];
    root[0] = '\0';
    if (x && x[0] == '/')
        snprintf(p, sizeof p, "%.4000s/dcnotes", x);
    else if (h && h[0] == '/')
        snprintf(p, sizeof p, "%.4000s/.local/share/dcnotes", h);
    else {
        snprintf(err, cap, "no vault found, and HOME is not set");
        return make ? -1 : 0;
    }
    int made = 0;
    if (make && !is_dir(p)) {
        if (save_mkdirs(p) != 0) {
            snprintf(err, cap, "cannot make the vault %.200s: %s", p, strerror(errno));
            return -1;
        }
        made = 1;
    }
    if (is_dir(p) && realpath(p, root))
        return 1 + made;
    root[0] = '\0';
    if (make)
        snprintf(err, cap, "cannot open the vault %.200s", p);
    return make ? -1 : 0;
}

/* is the file somewhere under dir? */
static int is_under(const char *file, const char *dir)
{
    size_t n = strlen(dir);
    return n && !strncmp(file, dir, n) && file[n] == '/';
}

static int start_up(char *err, size_t cap)
{
    int made = 0;
    const char *arg = A.cfg.file, *env = getenv("DCNOTES_VAULT");
    char root[PATH_MAX] = "", file[PATH_MAX] = "";
    if (arg && is_dir(arg)) {
        if (!realpath(arg, root)) {
            snprintf(err, cap, "%.200s: %s", arg, strerror(errno));
            return -1;
        }
    } else if (arg) {
        char dir[PATH_MAX];
        if (abs_file(arg, file, sizeof file) == 0) {
            snprintf(dir, sizeof dir, "%.*s", (int)(strrchr(file, '/') - file), file);
            if (dir[0] && !find_up(dir, root, sizeof root)) {
                char real[PATH_MAX];
                if (env && env[0] == '/' && realpath(env, real) && is_under(file, real))
                    snprintf(root, sizeof root, "%s", real);
                else if (home_vault(real, 0, err, cap) > 0 && is_under(file, real))
                    snprintf(root, sizeof root, "%s", real);
            }
        } else {
            snprintf(file, sizeof file, "%s", arg);
        }
    } else {
        if (env && *env && !realpath(env, root)) {
            snprintf(err, cap, "DCNOTES_VAULT %.200s: %s", env, strerror(errno));
            return -1;
        }
        if (!root[0])
            find_up(".", root, sizeof root);
        if (!root[0] && config_vault(root, err, cap) < 0)
            return -1;
        if (!root[0]) {
            int r = home_vault(root, 1, err, cap);
            if (r < 0)
                return -1;
            made = r == 2;
        }
    }
    nav_backup_root(A.backup, sizeof A.backup);
    if (root[0]) {
        A.v = malloc(sizeof *A.v);
        if (!A.v || vault_open(A.v, root, 1) != 0) {
            snprintf(err, cap, "cannot open the vault %.200s", root);
            free(A.v);
            A.v = NULL;
            return -1;
        }
        A.solo.fd = -1;
        A.pn.left_open = !A.cfg.no_file_panel;
        A.pn.left_w = A.cfg.left_width;
        A.pn.right_w = A.cfg.right_width;
        char vc[PATH_MAX + 32];
        snprintf(vc, sizeof vc, "%s/.dcnotes/config", root);
        cli_vault_config(&A.cfg, vc);
    } else {
        char dir[PATH_MAX];
        doc_dir(file, dir, sizeof dir);
        if (watch_init(&A.solo) >= 0)
            watch_add(&A.solo, dir, "");
    }
    if (!file[0]) {
        char rel[PATH_MAX];
        if (nav_load_last(&A, rel, sizeof rel) != 0 || faccessat(A.v->rootfd, rel, F_OK, AT_SYMLINK_NOFOLLOW) != 0)
            snprintf(rel, sizeof rel, "%s", DEFAULT_NOTE);
        snprintf(file, sizeof file, "%.2000s/%.2000s", root, rel);
    }
    if (nav_open_path(&A, file, (size_t)-1, 1) != 0) {
        snprintf(err, cap, "%s", A.msg[0] ? A.msg : "cannot open the note");
        return -1;
    }
    A.msg[0] = '\0';
    if (made) { /* say once where the notes go */
        char m[300];
        snprintf(m, sizeof m, "New vault: %.250s", root);
        set_msg(&A, m, 0);
    }
    return 0;
}

int main(int argc, char **argv)
{
    char err[512];
    int r = cli_parse(argc, argv, &A.cfg, err, sizeof err);
    if (r == CLI_HELP) {
        fputs(cli_usage(), stdout);
        return 0;
    }
    if (r == CLI_VERSION) {
        puts("dcnotes " DCNOTES_VERSION);
        return 0;
    }
    if (r == CLI_ERROR) {
        fprintf(stderr, "dcnotes: %s\nTry 'dcnotes --help'.\n", err);
        return 2;
    }
    if (!A.cfg.no_config && cli_config(&A.cfg, A.cfg.config, err, sizeof err) != 0) {
        fprintf(stderr, "dcnotes: %s\n", err);
        return 2;
    }
    if (A.cfg.cmd) {
        char root[PATH_MAX];
        const char *env = getenv("DCNOTES_VAULT");
        root[0] = '\0';
        if (A.cfg.vault_arg ? !realpath(A.cfg.vault_arg, root) : 0)
            root[0] = '\0';
        else if (!A.cfg.vault_arg && env && *env && !realpath(env, root)) {
            fprintf(stderr, "dcnotes: DCNOTES_VAULT %.200s: %s\n", env, strerror(errno));
            return 2;
        }
        if (!root[0] && !A.cfg.vault_arg && !find_up(".", root, sizeof root)) {
            /* only a command that writes a note makes the home vault */
            int make = (!strcmp(A.cfg.cmd, "new") && A.cfg.arg1) || !strcmp(A.cfg.cmd, "daily");
            if (config_vault(root, err, sizeof err) < 0 || (!root[0] && home_vault(root, make, err, sizeof err) < 0)) {
                fprintf(stderr, "dcnotes: %s\n", err);
                return 2;
            }
        }
        if (!root[0] || !is_dir(root)) {
            fprintf(stderr, "dcnotes: no vault found (--vault DIR, $DCNOTES_VAULT, or a folder with .obsidian)\n");
            return 2;
        }
        return batch_run(&A.cfg, root);
    }
    if (A.cfg.dump_links) {
        char root[PATH_MAX];
        const char *arg = A.cfg.file ? A.cfg.file : ".";
        if (!realpath(arg, root) || !is_dir(root)) {
            fprintf(stderr, "dcnotes: --dump-links needs a vault folder\n");
            return 2;
        }
        return batch_dump_links(root);
    }
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        fprintf(stderr, "dcnotes: a terminal is required\n");
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    A.color_mode = detect_colors(&A.cfg);
    A.utf8 = !A.cfg.ascii && detect_utf8();
    A.theme = A.cfg.theme < 0 ? 0 : A.cfg.theme;
    A.comp.dismissed = (size_t)-1;
    A.solo.fd = -1;
    A.follow = 1;
    if (start_up(err, sizeof err) != 0) {
        fprintf(stderr, "dcnotes: %s\n", err);
        return 2;
    }
    A.clip.mode = A.cfg.clipboard;
    A.clip.command = A.cfg.copy_command;
    A.clip.max = A.cfg.clip_max;

    r = run();

    render_free();
    read_free(&A);
    views_free(&A);
    panels_free(&A);
    nav_free(&A);
    if (A.v) {
        vault_close(A.v);
        free(A.v);
    }
    watch_free(&A.solo);
    sb_free(&g_pasted);
    free(g_clip);
    return r;
}
