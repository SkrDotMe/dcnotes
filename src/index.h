/* index.h - what the vault contains: notes, names, links and tags.
 * Lives in memory only; the files are the truth. */
#ifndef DN_INDEX_H
#define DN_INDEX_H

#include <stddef.h>
#include <stdint.h>

#include "md.h"

#define IDX_NONE 0xffffffffu

typedef struct {
    uint32_t target;  /* a symbol, not a note */
    uint32_t off;     /* start of the link in the file */
    uint32_t line;
    uint16_t len;
    uint8_t  kind;    /* MD_EV_WIKI, _EMBED, _LINK, _IMAGE */
    uint8_t  flags;
} link_t;             /* 16 bytes */

enum { NOTE_LIVE = 1, NOTE_ATTACH = 2, NOTE_INDEXED = 4 };

typedef struct {
    uint32_t path, path_len;    /* raw, vault-relative, in the string arena */
    uint32_t name_sym, path_sym;
    uint64_t mtime_ns, size, hash;
    link_t   *links;
    uint32_t *tags;             /* symbols */
    uint32_t *aliases;          /* triples: raw offset, raw length, symbol */
    uint32_t nlinks, ntags, naliases;
    uint32_t next_same;         /* next note with the same name */
    uint32_t seen, flags;
} note_t;

typedef struct {
    uint32_t off, len;
    uint32_t head_name, head_path;
    uint32_t resolved, gen;
    uint32_t raw, raw_len;   /* the first spelling seen in a link */
    uint32_t ambiguous;      /* several candidates: the source decides */
} sym_t;

typedef struct {
    char     *str;
    size_t    str_n, str_cap;
    sym_t    *sym;
    uint32_t  nsym, sym_cap;
    uint32_t *tab;
    uint32_t  tab_cap;
    note_t   *notes;
    uint32_t  nnotes, notes_cap, live;
    uint32_t  free_head;
    uint32_t  gen;        /* notes were added or removed            */
    uint32_t  links_gen;  /* links of some note changed             */
    int       ready;      /* the first scan has finished            */
    /* scratch */
    md_line_t ml;
    link_t   *tl;
    uint32_t *tt, *ta;
    size_t    tl_cap, tt_cap, ta_cap;
    char     *nb;
    size_t    nb_cap;
} index_t;

void     idx_init(index_t *ix);
void     idx_free(index_t *ix);

/* the live note at this exact vault-relative path, or IDX_NONE */
uint32_t idx_find(index_t *ix, const char *rel);
uint32_t idx_add(index_t *ix, const char *rel, int attachment);
void     idx_remove(index_t *ix, uint32_t id);

/* (Re)parse the text of a note.  from_disk = 0 for a buffer being edited:
 * then only a changed set of links counts as a change. */
int      idx_index_text(index_t *ix, uint32_t id, const char *t, size_t n, int from_disk);

static inline const char *idx_str(const index_t *ix, uint32_t off) { return ix->str + off; }
static inline const char *idx_path(const index_t *ix, const note_t *n) { return ix->str + n->path; }

/* The note a symbol refers to when linked from note src, or IDX_NONE.  An
 * exact path wins, then the shortest candidate under the folder of src, then
 * the shortest anywhere (Obsidian's order; equal lengths go alphabetically).
 * src may be IDX_NONE. */
uint32_t idx_resolve(index_t *ix, uint32_t sym, uint32_t src);
/* the same for a raw link target; nothing is added to the symbol table */
uint32_t idx_resolve_text(index_t *ix, const char *s, size_t n, uint32_t src);

/* Turn the destination of a Markdown link in the note at src_rel into a
 * vault-relative target: percent-decoded, without #fragment, . and ..
 * applied.  Returns its length, or -1 when it is not inside the vault (an
 * URL, or it climbs out).  out holds cap bytes. */
int      idx_link_target(const char *src_rel, const char *s, size_t n, char *out, size_t cap);

/* The text a link event points at: what the index looks up.  tb holds cap
 * bytes.  0 = it does not lead into the vault.  *rawn = 0: the note itself. */
int      idx_event_target(const char *src_rel, const md_ev_t *ev, const char *line, char *tb, size_t cap, const char **raw, size_t *rawn);

/* the shortest name that leads to this note from a [[link]] in src */
const char *idx_link_name(index_t *ix, uint32_t id, uint32_t src, size_t *n);

#endif
