/* buffer.h - the text of one note: gap buffer, line table and undo log */
#ifndef DN_BUFFER_H
#define DN_BUFFER_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    size_t   off;
    char    *del, *ins;
    size_t   ndel, nins;
    size_t   cur_before, cur_after;
    uint64_t rev_before, rev_after;
    uint64_t t_ns;   /* last merged edit                 */
    uint32_t group;  /* undone and redone as one step    */
    int      merge;  /* later typing may join this op    */
} uop_t;

typedef struct {
    char    *p;
    size_t   cap, gs, ge;      /* the gap is p[gs..ge)                 */
    size_t  *ls;               /* start offset of each line            */
    uint8_t *bs;               /* block state at the start of each line */
    size_t   nl, lcap;         /* nl >= 1 after buf_load               */
    int      bs_dirty;         /* bs[] may be stale from line bs_lo on */
    size_t   bs_lo, bs_hi;     /* ... at least through line bs_hi      */
    uop_t   *u;
    size_t   nu, ucap, upos;   /* u[0..upos) are applied, the rest redo */
    size_t   ubytes;           /* text held by the undo log            */
    uint64_t rev, next_rev;    /* identifies the current text          */
    uint32_t group_next, group_cur;
    int      group_depth;
} buf_t;

/* Replace the contents and forget the history.  0, or -1 (out of memory,
 * the buffer is unchanged). */
int    buf_load(buf_t *b, const char *p, size_t n);
/* the whole text as one piece (moves the gap, not the text) */
const char *buf_linear(buf_t *b);
void   buf_free(buf_t *b);

static inline size_t buf_len(const buf_t *b) { return b->cap - (b->ge - b->gs); }

static inline unsigned char buf_at(const buf_t *b, size_t i)
{
    return (unsigned char)(i < b->gs ? b->p[i] : b->p[i + (b->ge - b->gs)]);
}

void   buf_copy(const buf_t *b, size_t off, size_t n, char *out);
void   buf_segments(const buf_t *b, const char **a, size_t *na, const char **c, size_t *nc);

size_t buf_line_of(const buf_t *b, size_t off);
size_t buf_line_start(const buf_t *b, size_t line);
/* end of the line's text: the newline, or the CR of a CR LF, is not in it */
size_t buf_line_end(const buf_t *b, size_t line);

/* Replace p[off..off+ndel) with ins[0..nins) and log it.  With merge set the
 * edit may join the previous one (typing, backspace).  0, or -1 (out of
 * memory or bad range; the buffer is unchanged). */
int    buf_edit(buf_t *b, size_t off, size_t ndel, const char *ins, size_t nins, size_t cur_before,
                size_t cur_after, int merge);

/* Edits between begin and end form one undo step.  Calls nest. */
void   buf_group_begin(buf_t *b);
void   buf_group_end(buf_t *b);

/* 1 = done (*cur is the new cursor), 0 = nothing to do, -1 = out of memory */
int    buf_undo(buf_t *b, size_t *cur);
int    buf_redo(buf_t *b, size_t *cur);

#endif
