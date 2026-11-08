/* vault.h - a folder of notes: walking it and following its changes */
#ifndef DN_VAULT_H
#define DN_VAULT_H

#include <limits.h>
#include <stdint.h>

#include "index.h"
#include "util.h"

typedef struct {
    char   **rel;     /* by watch descriptor */
    int      cap;
    int      fd;
    int      limited; /* out of inotify watches: fall back to rescans */
} watch_t;

enum { WE_CHANGED, WE_REMOVED };

typedef struct {
    char     root[PATH_MAX];
    int      rootfd;
    index_t  ix;
    watch_t  w;
    /* the walk in progress */
    int      scanning, rescan_wanted;
    uint32_t scan_gen;
    char   **stack;
    size_t   nstack, stack_cap;
    void    *dir;     /* DIR *            */
    char    *dir_rel;
    sbuf_t   rb;      /* read buffer      */
} vault_t;

/* Open root (0, or -1 with errno).  The first walk is left to vault_step. */
int  vault_open(vault_t *v, const char *root, int watch);
void vault_close(vault_t *v);

void vault_rescan(vault_t *v);                 /* compare the folder with the index */
int  vault_step(vault_t *v, uint64_t budget_ns); /* 1 = more to do */

/* Look at one file again (changed, created or gone).  1 = the index changed */
int  vault_update(vault_t *v, const char *rel);

/* Open a path under the root; never leaves it and follows no links. */
int  vault_openat(int rootfd, const char *rel, int flags);

/* the text of a file, in v->rb; 0 or -1 */
int  vault_read(vault_t *v, const char *rel);

typedef void (*watch_fn)(void *ctx, int kind, const char *rel);
int  watch_init(watch_t *w);
void watch_free(watch_t *w);
int  watch_add(watch_t *w, const char *full, const char *rel);
/* Read what is waiting.  Returns 1 if the folder structure changed and a
 * rescan is needed. */
int  watch_read(watch_t *w, watch_fn fn, void *ctx);

#endif
