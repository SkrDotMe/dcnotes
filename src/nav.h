/* nav.h - moving between notes: open buffers, links and history */
#ifndef DN_NAV_H
#define DN_NAV_H

#include "app.h"

/* the vault-relative path of an open note, or NULL outside the vault */
const char *nav_rel(const app_t *a, const doc_t *d);

/* Open a note by absolute path.  cursor = (size_t)-1 keeps its place. */
int  nav_open_path(app_t *a, const char *path, size_t cursor, int push);
int  nav_open_rel(app_t *a, const char *rel, const char *sub);
/* create-or-open by a name typed or linked; refuses unsafe names */
int  nav_create(app_t *a, const char *name, size_t n, const char *sub);

void nav_back(app_t *a);
void nav_forward(app_t *a);
void nav_follow(app_t *a);          /* the link under the cursor */
int  nav_on_link(app_t *a);         /* is there one? */
/* kind: 0 a note, 1 an address, 2 an embed */
void nav_follow_target(app_t *a, int kind, const char *t, size_t n, const char *sub);
void nav_confirm_yes(app_t *a);     /* the question in a->confirm got a yes */
void nav_ask_rename(app_t *a, const char *name, size_t n);
void nav_ask_delete(app_t *a);
int  nav_safe_rel(const char *s, size_t n, char *out, size_t cap);
void nav_make_parents(int rootfd, const char *rel);
void nav_backup_root(char *out, size_t cap);

void nav_comp_update(app_t *a);
void nav_comp_accept(app_t *a);

int  nav_flush_all(app_t *a, uint64_t now, int copy_on_conflict);
void nav_free(app_t *a);
void nav_mark_links(void *ctx, const char *s, size_t n, md_line_t *m);
void nav_save_last(const app_t *a);
int  nav_load_last(const app_t *a, char *rel, size_t cap);

/* Panels */
void panels_refresh(app_t *a, uint64_t now);
void panels_reveal(app_t *a);
void panels_key(app_t *a, int key);
void panels_click(app_t *a, int left, int row);
void panels_wheel(app_t *a, int left, int by);
void panels_free(app_t *a);
void panels_toggle(app_t *a, int left);
void panels_cycle(app_t *a);            /* to the next pane */
void panels_resize(app_t *a, int by);   /* the panel in use, or the file list */
pitem_t *plist_add(plist_t *l, const char *t, size_t n, int depth, int kind);
void plist_clear(plist_t *l);

/* The quick switcher */
void nav_sw_open(app_t *a, int mode);
void nav_rename_open(app_t *a); /* with the present name to edit */
void nav_sw_refresh(app_t *a);

/* Go to a line of the current note */
void nav_goto_line(app_t *a, size_t line);

/* List views, Ctrl-F, daily notes, templates (views.c) */
void views_open(app_t *a, int mode);
void views_close(app_t *a);
void views_key(app_t *a, int key, int mod);
int  views_step(app_t *a, uint64_t budget_ns); /* 1 = the list changed */
void views_daily(app_t *a);
int  views_daily_rel(const app_t *a, char *rel, size_t cap); /* 0, or -1 */
void views_search(app_t *a, const char *q, size_t n);
void views_report(app_t *a, const char *lines, size_t n);
void views_free(app_t *a);

void find_open(app_t *a);
void find_replace_open(app_t *a); /* find with the replace field */
void find_key(app_t *a, int key, int mod);
int  find_at(const app_t *a, size_t off);      /* inside a match? */

/* expand {{title}}, {{date}}, {{time}}, {{date:FORMAT}} */
void tmpl_expand(const char *t, size_t n, const char *title, sbuf_t *out);

#endif
