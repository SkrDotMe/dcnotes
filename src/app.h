/* app.h - state of the running program */
#ifndef DN_APP_H
#define DN_APP_H

#include <stdint.h>

#include "cli.h"
#include "clip.h"
#include "doc.h"
#include "switcher.h"
#include "vault.h"

#define MAX_DOCS 64
#define HIST_MAX 128
#define COMP_MAX 8

enum { P_DIR, P_NOTE, P_HEAD, P_BACK_NOTE, P_BACK_LINE, P_OUT, P_OUT_BROKEN, P_CMD, P_TAG, P_HEADING, P_TEMPLATE, P_DIFF_DISK, P_DIFF_MINE, P_DOC, P_THEME };
enum { FOCUS_TEXT, FOCUS_LEFT, FOCUS_RIGHT };
enum { LV_OFF, LV_SEARCH, LV_TAGS, LV_ORPHANS, LV_BROKEN, LV_TASKS, LV_OUTLINE, LV_NEIGHBOURS, LV_PALETTE, LV_MENTIONS, LV_TEMPLATES, LV_DIFF, LV_UNSAVED, LV_REPORT, LV_THEMES };
enum { ASK_OPEN, ASK_RENAME, ASK_DELETE };

typedef struct {
    uint32_t text, len;  /* in the list's text buffer */
    uint16_t depth;
    uint8_t  kind, open;
    uint32_t note, line;
    uint64_t key;        /* folder identity */
} pitem_t;

typedef struct {
    pitem_t *v;
    size_t   n, cap;
    sbuf_t   text;
    size_t   sel, top;
} plist_t;

typedef struct {
    int       left_open, right_open, focus;
    int       left_w, right_w;  /* 0 = the default width */
    plist_t   tree, links;
    uint32_t  tree_gen, links_gen;
    const doc_t *links_doc;
    uint64_t  built_ns;
    uint64_t *opened;    /* folders that are open */
    size_t    nopened, opened_cap;
    uint32_t *order;
    size_t    order_cap;
    uint64_t  order_gen;
} panels_t;

typedef struct {
    int       on, n, sel;
    size_t    start;      /* offset after the opening [[ */
    size_t    dismissed;  /* Esc was pressed at this start */
    sw_item_t it[COMP_MAX];
} comp_t;

#define SEARCH_TERMS 8

enum { T_TEXT, T_TAG, T_PATH, T_FILE, T_LINE };

typedef struct {
    int    kind;
    char   q[256];    /* normalised */
    size_t n;
} term_t;

/* a list on the whole window: search results, tags, commands ... */
typedef struct {
    int      mode;
    char     q[512];
    size_t   qn;
    plist_t  all;
    size_t  *vis;     /* indices into all: what the filter lets through */
    size_t   nvis, vis_cap;
    size_t   sel, top;
    /* the background job of a search */
    int      running, job;  /* 0 query, 1 tasks, 2 mentions */
    uint32_t next, me;
    term_t   t[SEARCH_TERMS];
    int      nt;
    size_t   found;
} lv_t;

/* Ctrl-F, and Ctrl-R with a replacement */
typedef struct {
    int      on;
    int      rep, in_rep; /* the replace field is shown; typing goes there */
    char     q[256];
    size_t   qn;
    char     r[256];
    size_t   rn;
    size_t   orig;
    size_t  *m;       /* pairs: start, end */
    size_t   nm, cap, idx;
    uint64_t rev;
} find_t;

/* the Esc menu */
#define MENU_MAX 32

typedef struct {
    const char *label;   /* NULL: a line between groups */
    const char *name;    /* of the key, "" if it has none */
    int         key, mod, act;
} mitem_t;

typedef struct {
    int         on, place, n, sel, top;
    const char *title;
    mitem_t     it[MENU_MAX];
} menu_t;

/* reading mode */
typedef struct {
    uint32_t off, n;    /* in t and at */
    uint32_t line;      /* the source line it came from */
    uint8_t  heading;
} rrow_t;

typedef struct {
    uint32_t row, a, b; /* the bytes of the link in t */
    uint32_t target, tlen, sub, sublen; /* in str */
    uint8_t  kind;
} rlink_t;

typedef struct {
    int         on;
    int         guide, guide_built;    /* showing the guide, not the note */
    int         was_on;                /* what to go back to from the guide */
    size_t      was_top;
    const doc_t *doc;
    uint64_t    rev;
    uint32_t    gen;
    int         width, tab, ascii;
    char       *t;
    uint16_t   *at;
    size_t      n, cap;
    rrow_t     *rows;
    size_t      nrows, rcap, top;
    rlink_t    *links;
    size_t      nlinks, lcap;
    int         sel;
    sbuf_t      str;
    md_line_t   ml;
    view_t      v;
    wrap_t      wr;
} read_t;

typedef struct {
    char  *path;
    size_t cur;
} hist_t;

typedef struct {
    config_t  cfg;
    doc_t    *doc;
    doc_t    *docs[MAX_DOCS]; /* most recently used first */
    int       ndocs;
    vault_t  *v;              /* NULL: a single file      */
    watch_t   solo;           /* the folder of that file  */
    char      backup[PATH_MAX];
    hist_t    hist[HIST_MAX];
    int       nhist, hpos;
    clipcfg_t clip;
    panels_t  pn;
    sw_t      sw;
    comp_t    comp;
    lv_t      lv;
    find_t    find;
    read_t    read;
    menu_t    menu;
    int       can_paste;      /* something was copied here */
    int       want_quit;
    int       cols, rows;
    int       theme, color_mode, utf8;
    int       lw, rw, x0, tw, margin; /* panes: left, right, text start and width */
    int       geo_cols, geo_rows;     /* the window app_geometry last saw */
    int       conflict_hidden;
    char      confirm[PATH_MAX + 32]; /* waiting for y/n: what to ask about */
    int       confirm_kind;           /* ASK_*                              */
    char      confirm_arg[PATH_MAX];  /* the new name of a rename           */
    char      msg[320];
    int       msg_alert;
    uint64_t  msg_until;
    uint64_t  idx_at;         /* index the edited buffer at this time */
    uint64_t  rescan_at;
    int       follow;
} app_t;

/* the header and footer rows get a dividing line when there is room for it */
static inline int app_divided(const app_t *a) { return a->rows >= 8; }
/* the screen row of the first row of text */
static inline int app_text_top(const app_t *a) { return app_divided(a) ? 2 : a->rows > 3 ? 1 : 0; }
static inline int app_text_rows(const app_t *a) { return app_divided(a) ? a->rows - 4 : a->rows > 3 ? a->rows - 2 : 1; }

void set_msg(app_t *a, const char *s, int alert);
void app_geometry(app_t *a);

#endif
