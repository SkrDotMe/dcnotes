/* doc.h - one open note: its text, its file and when to save it */
#ifndef DN_DOC_H
#define DN_DOC_H

#include <limits.h>
#include <stdint.h>

#include "edit.h"
#include "save.h"

enum { CONFLICT_NONE, CONFLICT_CHANGED, CONFLICT_GONE };
enum { JOB_NORMAL, JOB_FORCE, JOB_RECREATE, JOB_COPY };

typedef struct {
    ed_t       ed;
    char       path[PATH_MAX];
    char       backup_root[PATH_MAX];
    fid_t      disk;
    uint64_t   saved_rev;
    int        backed_up;
    int        conflict;
    int        too_big;
    unsigned   mode;          /* permissions of the file when opened */
    /* save in progress */
    int        job_on, job_kind;
    save_job_t job;
    uint64_t   job_rev, job_t0;
    char       copy_path[PATH_MAX];
    int        copy_n;
    /* timers (mono_ns); 0 = not set */
    uint64_t   dirty_since, retry_at, check_at;
    int        check_pending;
    int        save_err;      /* errno of the last failed save, or -1 for a crash */
    int        backup_warned;
    /* last event for the status line */
    char       note[256];
    int        note_alert;
    uint64_t   words_rev;
    long       words;
} doc_t;

/* Open path; a missing file is a new empty note.  0, or -1 with err set. */
int  doc_open(doc_t *d, const char *path, const char *backup_root, char *err, size_t cap);
void doc_close(doc_t *d);

static inline int doc_dirty(const doc_t *d) { return d->ed.b.rev != d->saved_rev; }

void doc_changed(doc_t *d, uint64_t now);  /* after edits: arms the save timer */
void doc_save_soon(doc_t *d);              /* Ctrl-S, focus lost */
void doc_tick(doc_t *d, uint64_t now);     /* start a save or a check when due */
int  doc_timeout_ms(const doc_t *d, uint64_t now);  /* -1 = nothing due */

int  doc_job_fd(const doc_t *d);           /* -1 when no save is running */
void doc_job_poll(doc_t *d, uint64_t now);

/* the file as it is now: 0 and a malloc'ed text, or -1 */
int  doc_read_disk(const doc_t *d, char **p, size_t *n);
void doc_check_soon(doc_t *d, uint64_t now); /* something changed in its folder */
void doc_check(doc_t *d, uint64_t now);    /* compare with the disk now */
void doc_dir(const char *path, char *dir, size_t cap); /* the folder of a note */

/* conflict answers */
void doc_reload(doc_t *d, uint64_t now);
void doc_keep_mine(doc_t *d, uint64_t now);
void doc_save_copy(doc_t *d, uint64_t now);
void doc_recreate(doc_t *d, uint64_t now);

/* Finish everything before exit (blocks).  With copy_on_conflict a text that
 * cannot go to its own file goes to a conflict copy.  0 when nothing is left
 * unsaved. */
int  doc_flush(doc_t *d, uint64_t now, int copy_on_conflict);

long doc_words(doc_t *d);                  /* -1 when too large to count */

#endif
