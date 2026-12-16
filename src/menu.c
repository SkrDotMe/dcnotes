/* menu.c - the Esc menu.  It lists what fits the place it was opened in.
 * Nearly every item is a key: choosing it closes the menu and the key is
 * handled as if it had been typed, so an item cannot do something else than
 * its shortcut.  A second Esc is the Esc of that place. */
#include "menu.h"

#include <string.h>

#include "edit.h"
#include "nav.h"

/* where the menu was opened; a change of place builds it again */
enum { MC_CONFIRM = 1, MC_SWITCHER, MC_LIST, MC_FIND, MC_GUIDE, MC_CONFLICT, MC_PANEL, MC_READ, MC_COMP, MC_EDIT };

enum { MA_KEY, MA_CREATE, MA_SEARCH }; /* what an item does */

#define CTRL(c) ((c) & 31)

/* the same order as in handling a key: who would get it? */
static int place(const app_t *a)
{
    if (a->confirm[0])
        return MC_CONFIRM * 100 + a->confirm_kind;
    if (a->sw.mode != SW_OFF)
        return MC_SWITCHER * 100 + a->sw.mode;
    if (a->lv.mode != LV_OFF)
        return MC_LIST * 100 + a->lv.mode;
    if (a->find.on)
        return MC_FIND * 100;
    if (a->read.guide)
        return MC_GUIDE * 100;
    if (a->doc->conflict && !a->conflict_hidden)
        return MC_CONFLICT * 100 + a->doc->conflict;
    if (a->pn.focus != FOCUS_TEXT)
        return MC_PANEL * 100 + a->pn.focus;
    if (a->read.on)
        return MC_READ * 100;
    if (a->comp.on)
        return MC_COMP * 100;
    return MC_EDIT * 100;
}

static void add(menu_t *m, const char *label, const char *name, int key, int mod, int act)
{
    if (m->n < MENU_MAX)
        m->it[m->n++] = (mitem_t){label, name, key, mod, act};
}

static void key(menu_t *m, const char *label, const char *name, int k) { add(m, label, name, k, 0, MA_KEY); }
static void alt(menu_t *m, const char *label, const char *name, int k) { add(m, label, name, k, MOD_ALT, MA_KEY); }

static void line(menu_t *m)
{
    if (m->n && m->it[m->n - 1].label)
        add(m, NULL, "", 0, 0, MA_KEY);
}

static void add_go(app_t *a)
{
    menu_t *m = &a->menu;
    if (!a->v)
        return;
    line(m);
    if (a->hpos > 0)
        alt(m, "Back to the previous note", "Alt-Left", KEY_LEFT);
    key(m, "Open a note", "Ctrl-O", CTRL('O'));
    key(m, "New note", "Ctrl-N", CTRL('N'));
    alt(m, "Search all notes", "Alt-f", 'f');
    if (a->pn.focus != FOCUS_LEFT)
        alt(m, "Go to the note list", "Alt-t", 't');
    if (a->pn.focus != FOCUS_RIGHT)
        alt(m, "Links and backlinks", "Alt-b", 'b');
}

static void add_end(menu_t *m)
{
    line(m);
    key(m, "All commands", "Ctrl-P", CTRL('P'));
    alt(m, "Help", "Alt-h", 'h');
    key(m, "Quit", "Ctrl-Q", CTRL('Q'));
}

static void build_switcher(app_t *a)
{
    menu_t *m = &a->menu;
    const sw_t *s = &a->sw;
    if (s->mode == SW_RENAME) {
        m->title = "Rename";
        key(m, "Cancel, keep the name", "Esc", KEY_ESC);
        key(m, "Rename to this", "Enter", KEY_ENTER);
    } else if (s->mode == SW_NEW) {
        m->title = "New note";
        key(m, "Cancel", "Esc", KEY_ESC);
        if (s->qn)
            key(m, "Create the note", "Enter", KEY_ENTER);
    } else {
        m->title = "Open a note";
        key(m, "Back to the note", "Esc", KEY_ESC);
        if (s->n > 0)
            key(m, "Open the selected note", "Enter", KEY_ENTER);
        if (s->qn) {
            add(m, "Create a note with this name", "", 0, 0, MA_CREATE);
            add(m, "Search for this in all notes", "", 0, 0, MA_SEARCH);
        }
    }
    if (s->qn)
        key(m, "Clear the text", "Ctrl-U", CTRL('U'));
}

static void build_list(app_t *a)
{
    menu_t *m = &a->menu;
    const lv_t *l = &a->lv;
    m->title = "List";
    key(m, "Back to the note", "Esc", KEY_ESC);
    if (l->sel < l->nvis) {
        const char *what = NULL;
        switch (l->all.v[l->vis[l->sel]].kind) {
        case P_CMD: what = "Run the selected command"; break;
        case P_HEADING: what = "Go to the selected heading"; break;
        case P_TAG: what = "Notes with the selected tag"; break;
        case P_THEME: what = "Use the selected theme"; break;
        case P_TEMPLATE: what = "Insert the selected template"; break;
        case P_OUT_BROKEN: what = "Create the missing note"; break;
        case P_DOC:
        case P_NOTE:
        case P_BACK_NOTE:
        case P_BACK_LINE: what = "Open the selected note"; break;
        default: break;
        }
        if (what)
            key(m, what, "Enter", KEY_ENTER);
    }
    if (l->qn)
        key(m, "Clear the text", "Ctrl-U", CTRL('U'));
}

static void build_find(app_t *a)
{
    menu_t *m = &a->menu;
    const find_t *f = &a->find;
    m->title = f->rep ? "Find and replace" : "Find";
    key(m, "Back to the note", "Esc", KEY_ESC);
    if (f->nm) {
        key(m, "Next match", "Down", KEY_DOWN);
        key(m, "Previous match", "Up", KEY_UP);
        if (f->in_rep)
            key(m, "Replace this match", "Enter", KEY_ENTER);
        if (f->rep)
            key(m, "Replace all matches", "Ctrl-A", CTRL('A'));
    }
    key(m, !f->rep ? "Replace with..." : f->in_rep ? "Edit the search text" : "Edit the replacement", "Tab", '\t');
    if (f->rep)
        key(m, "Undo", "Ctrl-Z", CTRL('Z'));
    if (f->in_rep ? f->rn : f->qn)
        key(m, "Clear the text", "Ctrl-U", CTRL('U'));
}

static void build_panel(app_t *a)
{
    menu_t *m = &a->menu;
    int left = a->pn.focus == FOCUS_LEFT;
    const plist_t *l = left ? &a->pn.tree : &a->pn.links;
    m->title = left ? "Note list" : "Links";
    key(m, "Back to the note", "Esc", KEY_ESC);
    if (l->sel < l->n) {
        const pitem_t *it = &l->v[l->sel];
        if (it->kind == P_DIR)
            key(m, it->open ? "Close the folder" : "Open the folder", "Enter", KEY_ENTER);
        else if (it->kind == P_OUT_BROKEN)
            key(m, "Create the missing note", "Enter", KEY_ENTER);
        else if (it->kind != P_HEAD)
            key(m, "Open the selected note", "Enter", KEY_ENTER);
    }
    line(m);
    alt(m, "Wider", "Alt-.", '.');
    alt(m, "Narrower", "Alt-,", ',');
    alt(m, "Close this pane", left ? "Alt-t" : "Alt-b", left ? 't' : 'b');
    add_go(a);
    add_end(m);
}

static void build_read(app_t *a)
{
    menu_t *m = &a->menu;
    m->title = "Reading";
    alt(m, "Edit the note", "Alt-e", 'e');
    if (a->read.sel >= 0)
        key(m, "Follow the selected link", "Enter", KEY_ENTER);
    if (a->read.nlinks)
        key(m, "Select the next link", "Tab", '\t');
    line(m);
    key(m, "Find in this note", "Ctrl-F", CTRL('F'));
    alt(m, "Headings", "Alt-o", 'o');
    add_go(a);
    add_end(m);
}

static void build_edit(app_t *a)
{
    menu_t *m = &a->menu;
    ed_t *e = &a->doc->ed;
    size_t x, y;
    int rw = !e->readonly;
    m->title = "Note";
    if (a->comp.on) { /* also when the cursor only moved into a finished link */
        m->title = "Link to a note";
        if (nav_on_link(a))
            key(m, "Follow the link", "Ctrl-]", 29);
        key(m, "Use the selected note", "Enter", KEY_ENTER);
        key(m, "Close the list", "Esc", KEY_ESC);
    } else if (ed_sel_range(e, &x, &y)) {
        m->title = "Selected text";
        key(m, "Copy", "Ctrl-C", CTRL('C'));
        if (rw) {
            key(m, "Cut", "Ctrl-X", CTRL('X'));
            alt(m, "Bold", "Alt-m", 'm');
            alt(m, "Italic", "Alt-i", 'i');
        }
    } else {
        if (nav_on_link(a))
            key(m, "Follow the link", "Ctrl-]", 29);
        if (rw) {
            int t = ed_task(e);
            alt(m, t == 1 ? "Tick the task off" : t == 2 ? "Untick the task" : "Make this line a task", "Alt-x", 'x');
            if (a->can_paste)
                key(m, "Paste", "Ctrl-V", CTRL('V'));
        }
    }
    line(m);
    key(m, "Find in this note", "Ctrl-F", CTRL('F'));
    if (rw)
        key(m, "Find and replace", "Ctrl-R", CTRL('R'));
    alt(m, "Headings", "Alt-o", 'o');
    alt(m, "Reading mode", "Alt-e", 'e');
    if (a->v)
        alt(m, "Rename the note", "Alt-r", 'r');
    add_go(a);
    add_end(m);
}

static void build(app_t *a)
{
    menu_t *m = &a->menu;
    m->place = place(a);
    m->n = m->sel = m->top = 0;
    switch (m->place / 100) {
    case MC_CONFIRM:
        m->title = "Are you sure?";
        key(m, "No, cancel", "Esc", KEY_ESC);
        key(m, a->confirm_kind == ASK_OPEN ? "Yes, open it" : a->confirm_kind == ASK_RENAME ? "Yes, rename" : "Yes, move to trash", "y", 'y');
        break;
    case MC_SWITCHER: build_switcher(a); break;
    case MC_LIST: build_list(a); break;
    case MC_FIND: build_find(a); break;
    case MC_GUIDE:
        m->title = "Help";
        key(m, "Close the help", "Esc", KEY_ESC);
        key(m, "Next page", "PgDn", KEY_PGDN);
        key(m, "Previous page", "PgUp", KEY_PGUP);
        key(m, "To the beginning", "Home", KEY_HOME);
        break;
    case MC_CONFLICT:
        if (a->doc->conflict == CONFLICT_CHANGED) {
            m->title = "The file changed on disk";
            key(m, "Show the differences", "d", 'd');
            key(m, "Take the version on disk", "r", 'r');
            key(m, "Keep my version", "k", 'k');
            key(m, "Save mine as a copy", "c", 'c');
        } else {
            m->title = "The file was deleted";
            key(m, "Write the file again", "s", 's');
        }
        key(m, "Decide later", "Esc", KEY_ESC);
        break;
    case MC_PANEL: build_panel(a); break;
    case MC_READ: build_read(a); break;
    default: build_edit(a); break;
    }
}

int menu_open(app_t *a)
{
    if (a->rows < 5 || a->cols < 20)
        return 0;
    build(a);
    a->menu.on = 1;
    return 1;
}

int menu_box(const app_t *a, int *x, int *y, int *w, int *h)
{
    const menu_t *m = &a->menu;
    if (!m->on)
        return 0;
    size_t l = 0, k = 0;
    for (int i = 0; i < m->n; i++) {
        if (!m->it[i].label)
            continue;
        size_t ll = strlen(m->it[i].label), kl = strlen(m->it[i].name);
        l = ll > l ? ll : l;
        k = kl > k ? kl : k;
    }
    /* border, marker, label, gap, key, space, border */
    int bw = (int)(l + k) + 8, tw = (int)strlen(m->title) + 6;
    bw = bw < tw ? tw : bw;
    bw = bw < 34 ? 34 : bw; /* the hint on the lower border */
    int top = app_text_top(a), room = app_text_rows(a);
    if (room < 5) {
        top = 0;
        room = a->rows;
    }
    *w = bw < a->cols ? bw : a->cols;
    *h = m->n + 2 < room ? m->n + 2 : room;
    *x = (a->cols - *w) / 2;
    *y = top + (room - *h) / 2;
    return 1;
}

void menu_sync(app_t *a)
{
    menu_t *m = &a->menu;
    if (!m->on)
        return;
    if (a->rows < 5 || a->cols < 20) {
        m->on = 0;
        return;
    }
    if (m->place != place(a))
        build(a);
    int x, y, w, h;
    menu_box(a, &x, &y, &w, &h);
    if (h - 2 < m->n) { /* in a low window the lines between groups go first */
        int n = 0, sel = 0;
        for (int i = 0; i < m->n; i++) {
            if (!m->it[i].label)
                continue;
            if (i == m->sel)
                sel = n;
            m->it[n++] = m->it[i];
        }
        m->n = n;
        m->sel = sel;
        menu_box(a, &x, &y, &w, &h);
    }
    h -= 2;
    if (m->top > m->n - h)
        m->top = m->n - h;
    if (m->sel < m->top)
        m->top = m->sel;
    else if (m->sel >= m->top + h)
        m->top = m->sel - h + 1;
}

static void step(menu_t *m, int by)
{
    do
        m->sel = (m->sel + by + m->n) % m->n;
    while (!m->it[m->sel].label);
}

static int choose(app_t *a, kev_t *out)
{
    menu_t *m = &a->menu;
    mitem_t it = m->it[m->sel];
    m->on = 0;
    if (it.act == MA_KEY) {
        memset(out, 0, sizeof *out);
        out->key = it.key;
        out->mod = it.mod;
        return 1;
    }
    char q[sizeof a->sw.q];
    size_t n = a->sw.qn;
    memcpy(q, a->sw.q, n);
    a->sw.mode = SW_OFF;
    if (it.act == MA_CREATE)
        nav_create(a, q, n, NULL);
    else
        views_search(a, q, n);
    return 0;
}

static int menu_mouse(app_t *a, const kev_t *k, kev_t *out)
{
    menu_t *m = &a->menu;
    int x, y, w, h;
    if (k->mb == 64 || k->mb == 65) {
        step(m, k->mb == 64 ? -1 : 1);
        return 0;
    }
    if (k->mb != 0 || k->mrelease || !menu_box(a, &x, &y, &w, &h))
        return 0;
    if (k->mx < x || k->mx >= x + w || k->my < y || k->my >= y + h) {
        m->on = 0;
        return 0;
    }
    int i = k->my - y - 1 + m->top;
    if (k->my == y || k->my == y + h - 1 || i >= m->n || !m->it[i].label)
        return 0;
    m->sel = i;
    return choose(a, out);
}

int menu_key(app_t *a, const kev_t *k, kev_t *out)
{
    menu_t *m = &a->menu;
    menu_sync(a); /* what is chosen must fit the place it happens in */
    switch (k->mod ? 0 : k->key) {
    case KEY_UP:
    case KEY_BTAB: step(m, -1); return 0;
    case KEY_DOWN:
    case '\t': step(m, 1); return 0;
    case KEY_HOME:
    case KEY_PGUP: m->sel = 0; return 0;
    case KEY_END:
    case KEY_PGDN: m->sel = m->n - 1; return 0;
    case KEY_LEFT:
    case KEY_RIGHT: return 0;
    case KEY_ENTER: return choose(a, out);
    default: break;
    }
    if (k->key == KEY_MOUSE)
        return menu_mouse(a, k, out);
    /* a second Esc goes back; any other key does what it does without a menu */
    m->on = 0;
    *out = *k;
    return 1;
}
