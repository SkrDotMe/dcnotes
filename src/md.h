/* md.h - the Markdown parser.  One parser serves drawing and indexing, so
 * what looks like a link on screen is a link in the index. */
#ifndef DN_MD_H
#define DN_MD_H

#include <stddef.h>
#include <stdint.h>

/* Longer lines get no inline parsing: the parser has to stay fast on any
 * input. */
#define MD_MAX_LINE (64u << 10)

/* block state at the start of a line */
enum {
    BS_NORMAL = 0,
    BS_FRONT = 1,         /* inside frontmatter                     */
    BS_FRONT_TAGS = 2,    /* ... in a `tags:` list                  */
    BS_FRONT_ALIASES = 3, /* ... in an `aliases:` list              */
    BS_COMMENT = 4,       /* inside a %% comment                    */
    BS_BLANK = 5,         /* text, after a blank line               */
    BS_LIST = 6,          /* text, inside a list                    */
    BS_ICODE = 7,         /* text, after an indented code line      */
    BS_HTML = 8,          /* inside an HTML comment                 */
    BS_HTML_P = 9,        /* ... begun inside a paragraph: a blank line ends it */
    BS_FENCE = 0x40,      /* 0x40 | n: code fence of n backticks    */
    BS_TILDE = 0x80,      /* 0x80 | n: code fence of n tildes       */
    BS_UNKNOWN = 0xff     /* used by the line table: not computed   */
};

/* attributes of one source byte */
enum {
    MD_BOLD = 1 << 0,
    MD_ITALIC = 1 << 1,
    MD_STRIKE = 1 << 2,
    MD_HIGHLIGHT = 1 << 3,
    MD_CODE = 1 << 4,
    MD_LINK = 1 << 5,
    MD_URL = 1 << 6,
    MD_TAG = 1 << 7,
    MD_COMMENT = 1 << 8,
    MD_MARK = 1 << 9,    /* markup punctuation                        */
    MD_HEADING = 1 << 10,
    MD_QUOTE = 1 << 11,
    MD_CALLOUT = 1 << 12,
    MD_DONE = 1 << 13,   /* text of a finished task                   */
    MD_CONCEAL = 1 << 14, /* hidden in live preview                   */
    MD_GLYPH = 1 << 15   /* display only: drawn in place of markup    */
};

enum { GL_BULLET, GL_TODO, GL_CHECKED, GL_QUOTE, GL_RULE, GL_EMBED };

typedef struct {
    uint32_t off;
    uint8_t  id;
} md_glyph_t;

enum {
    MD_EV_WIKI,     /* off/len whole; target; text = alias (len 0 = none); sub = "#..." */
    MD_EV_EMBED,
    MD_EV_LINK,     /* [text](target)                                 */
    MD_EV_IMAGE,    /* ![text](target)                                */
    MD_EV_URL,      /* a bare http(s) address                         */
    MD_EV_TAG,      /* target = the tag without '#'                   */
    MD_EV_HEADING,  /* target = the text; level                       */
    MD_EV_BLOCKID,  /* target = the id without '^'                    */
    MD_EV_TASK,     /* level = 1 when done                            */
    MD_EV_FM_TAG,   /* target = a tag from the frontmatter            */
    MD_EV_FM_ALIAS, /* target = an alias from the frontmatter         */
};

typedef struct {
    uint8_t  kind, level;
    uint32_t off, len;
    uint32_t target, target_len;
    uint32_t text, text_len;
    uint32_t sub, sub_len;
} md_ev_t;

#define MD_MAX_GLYPH 12

typedef struct {
    uint16_t  *a;       /* one attribute per source byte            */
    size_t     n, cap;
    md_glyph_t g[MD_MAX_GLYPH]; /* in offset order                  */
    int        ng;
    md_ev_t   *ev;
    size_t     nev, evcap;
    int        heading; /* level 1..6, 0 = not a heading            */
    int        oom;     /* attributes are unusable (out of memory)  */
} md_line_t;

/* Parse a line (without its line ending) that starts in `state`.  first =
 * this is the first line of the note.  Returns the state of the next line. */
uint8_t md_parse(const char *s, size_t n, uint8_t state, int first, md_line_t *m);

/* is this state ordinary text (not code, a comment or frontmatter)? */
static inline int md_state_text(uint8_t s) { return s == BS_NORMAL || s == BS_BLANK || s == BS_LIST; }

/* The same state as md_parse returns, usually without parsing the line. */
uint8_t md_next_state(const char *s, size_t n, uint8_t state, int first, md_line_t *m);

void    md_free(md_line_t *m);

#endif
