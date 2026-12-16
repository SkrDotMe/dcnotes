/* save.h - atomic saving in a forked child, and conflict detection */
#ifndef DN_SAVE_H
#define DN_SAVE_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "buffer.h"

/* what we believe is on disk; hash = 0 when not computed */
typedef struct {
    int      exists;
    uint64_t ino, size, mtime_ns, ctime_ns, hash;
} fid_t;

enum { SAVE_OK, SAVE_CONFLICT, SAVE_GONE, SAVE_ERROR, SAVE_CRASHED };

enum { SAVE_FORCE = 1,   /* do not compare with what is on disk      */
       SAVE_BACKUP = 2}; /* keep a copy of the old file first        */

/* Stages of a save.  The test build can kill the child or inject a fault
 * at each of them. */
enum { ST_BACKUP, ST_TMP, ST_WRITE, ST_SYNC, ST_PRERENAME, ST_RENAME, ST_DIRSYNC, ST_COUNT };

typedef struct {
    int   status;
    int   err;         /* errno for SAVE_ERROR                     */
    int   stage;       /* ST_* where SAVE_ERROR happened           */
    int   backup_err;  /* the backup failed; the save still ran    */
    int   backed_up;   /* an old file was copied                   */
    int   in_place;    /* written over the old file (no atomicity) */
    fid_t fid;         /* the file as written                      */
} save_res_t;

typedef struct {
    pid_t      pid;
    int        fd;     /* readable when the result is in           */
    size_t     got;
    save_res_t res;
} save_job_t;

int      save_mkdirs(char *p); /* mkdir -p, for the user only; 0 or -1 */
uint64_t save_hash(uint64_t h, const char *p, size_t n); /* start with SAVE_HASH_INIT */
#define SAVE_HASH_INIT 0xcbf29ce484222325ULL

int  save_stat(const char *path, fid_t *f);        /* 0 (exists may be 0), or -1 */
int  save_hash_file(const char *path, uint64_t *h);
int  fid_same(const fid_t *a, const fid_t *b);     /* same identity; hash ignored */

/* Fork a child that writes b to path.  backup_root may be "" (no backups).
 * expect->exists = 0 means the file must not exist.  new_mode is the mode of
 * a file created by this save (0 = the umask default).  0, or -1 (errno). */
int  save_start(save_job_t *j, const buf_t *b, const char *path, const fid_t *expect, int flags,
                const char *backup_root, unsigned new_mode);
int  save_poll(save_job_t *j, save_res_t *r);      /* 1 = finished, 0 = not yet */
void save_wait(save_job_t *j, save_res_t *r);

/* Remove our temporary files older than an hour from dir (left by a crash) */
void save_sweep(const char *dir);

#ifdef DN_TEST
extern int g_save_die_at, g_save_fail_at, g_save_fail_errno;
#endif

#endif
