/* edit.h - cursor, selection and editing commands of one note */
#ifndef DN_EDIT_H
#define DN_EDIT_H

#include <stddef.h>

#include "buffer.h"
#include "layout.h"
#include "md.h"
#include "view.h"

typedef struct {
    buf_t       b;
    size_t      cur, anc;    /* cursor and selection anchor (bytes)      */
    int         sel;         /* a selection exists                       */
    int         want;        /* column kept by vertical moves, -1 = none */
    size_t      top;         /* first line on screen                     */
    size_t      top_row;     /* first visual row of that line on screen  */
    int         width, tab;  /* text columns, tab stop                   */
    int         readonly;
    int         denied;      /* an edit was refused: read-only           */
    int         oom;         /* an edit failed: out of memory            */
    const char *eol;         /* "\n" or "\r\n", the file's own           */
    char       *s;           /* scratch: the text of one line            */
    size_t      sn, scap;
    wrap_t      wr;
    int         preview;     /* hide markup on lines without the cursor  */
    int         ascii;       /* glyphs in ASCII                          */
    md_line_t   ml;
    view_t      v;
    /* called on each parsed line that is about to be drawn */
    void      (*mark_links)(void *ctx, const char *s, size_t n, md_line_t *m);
    void       *mark_ctx;
} ed_t;

/* The raw text of a line and its wrapping in e->s, e->sn and e->wr */
void   ed_fetch(ed_t *e, size_t line);

/* The line as it is drawn, in e->v, e->ml and e->wr (which then counts rows
 * of the display text).  The cursor's line and selected lines are shown raw,
 * so the cursor always moves in raw text. */
void   ed_view(ed_t *e, size_t line);

/* bring the block states of all lines up to date */
void   ed_sync_states(ed_t *e);

/* the screen row of the cursor from the top of the text, or -1 */
int    ed_cursor_row(ed_t *e, int rows);
/* replace a range; the cursor goes to `after` */
/* change text somewhere else: the cursor and selection stay where they are */
void   ed_patch(ed_t *e, size_t off, size_t ndel, const char *ins, size_t nins);
void   ed_replace_range(ed_t *e, size_t off, size_t ndel, const char *ins, size_t nins, size_t after);

int    ed_load(ed_t *e, const char *p, size_t n);
void   ed_free(ed_t *e);

void   ed_pos(ed_t *e, size_t *line, size_t *row, int *col);
void   ed_follow(ed_t *e, int rows);      /* keep the cursor on screen */
void   ed_scroll(ed_t *e, int rows, int by);
int    ed_offset_at(ed_t *e, int y, int x, int rows, size_t *off); /* 0 or -1: screen -> byte */

void   ed_set_cursor(ed_t *e, size_t off, int extend);
void   ed_left(ed_t *e, int extend);
void   ed_right(ed_t *e, int extend);
void   ed_word_left(ed_t *e, int extend);
void   ed_word_right(ed_t *e, int extend);
void   ed_vertical(ed_t *e, int dir, int extend);
void   ed_page(ed_t *e, int dir, int rows, int extend);
void   ed_home(ed_t *e, int extend);
void   ed_end(ed_t *e, int extend);
void   ed_doc_home(ed_t *e, int extend);
void   ed_doc_end(ed_t *e, int extend);
void   ed_select_all(ed_t *e);

void   ed_type(ed_t *e, unsigned cp);     /* one typed character, with bracket pairs */
void   ed_insert(ed_t *e, const char *p, size_t n);  /* pasted text, one undo step */
void   ed_newline(ed_t *e);               /* continues lists and quotes */
void   ed_backspace(ed_t *e);
void   ed_delete(ed_t *e);
void   ed_delete_word_left(ed_t *e);
void   ed_tab(ed_t *e);
void   ed_outdent(ed_t *e);
void   ed_toggle_task(ed_t *e);
int    ed_task(ed_t *e);               /* the line: 1 an open task, 2 a done one, 0 neither */
void   ed_format(ed_t *e, const char *mark);  /* "*" or "**" around the selection */
void   ed_undo(ed_t *e);
void   ed_redo(ed_t *e);

/* the selected text (malloc'ed, *n bytes), or NULL when nothing is selected */
char  *ed_selection(ed_t *e, size_t *n);
void   ed_delete_selection(ed_t *e);
/* the selected byte range: 1, or 0 when there is none */
int    ed_sel_range(const ed_t *e, size_t *a, size_t *c);

#endif
