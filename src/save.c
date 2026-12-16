/* save.c - writing a note to disk.
 *
 * The save runs in a forked child.  fsync() can take tens of milliseconds
 * and cannot be sliced, so it must not run between keystrokes; the fork
 * gives the child an immutable copy-on-write snapshot of the text with no
 * locks, and a crash of the child is only a failed save.
 *
 * The child writes a temporary file next to the note, syncs it, compares
 * the note on disk once more and renames the temporary file over it.  The
 * note is therefore always either the complete old text or the complete
 * new text.  The comparison sits right before the rename to keep the
 * window for losing a foreign write as short as POSIX allows. */
#include "save.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>

#include "util.h"

#define BACKUP_DAYS 7
#define TMP_MAX_AGE 3600

#ifdef DN_TEST
int g_save_die_at = -1, g_save_fail_at = -1, g_save_fail_errno = 0;
#define DIE(st)                     \
    do {                            \
        if (g_save_die_at == (st))  \
            raise(SIGKILL);         \
    } while (0)
#define FAULT(st) (g_save_fail_at == (st) ? (errno = g_save_fail_errno, 1) : 0)
#else
#define DIE(st) ((void)0)
#define FAULT(st) 0
#endif

uint64_t save_hash(uint64_t h, const char *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        h ^= (unsigned char)p[i];
        h *= 0x100000001b3ULL;
    }
    return h;
}

static uint64_t ts_ns(const struct timespec *t)
{
    return (uint64_t)t->tv_sec * NS_PER_SEC + (uint64_t)t->tv_nsec;
}

static void fid_from(fid_t *f, const struct stat *st)
{
    f->exists = 1;
    f->ino = st->st_ino;
    f->size = (uint64_t)st->st_size;
    f->mtime_ns = ts_ns(&st->st_mtim);
    f->ctime_ns = ts_ns(&st->st_ctim);
}

int save_stat(const char *path, fid_t *f)
{
    struct stat st;
    memset(f, 0, sizeof *f);
    if (stat(path, &st) != 0)
        return errno == ENOENT || errno == ENOTDIR ? 0 : -1;
    fid_from(f, &st);
    return 0;
}

int fid_same(const fid_t *a, const fid_t *b)
{
    if (a->exists != b->exists)
        return 0;
    return !a->exists || (a->ino == b->ino && a->size == b->size && a->mtime_ns == b->mtime_ns &&
                          a->ctime_ns == b->ctime_ns);
}

int save_hash_file(const char *path, uint64_t *out)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return -1;
    static char buf[65536];
    uint64_t h = SAVE_HASH_INIT;
    for (;;) {
        ssize_t r = read(fd, buf, sizeof buf);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            return -1;
        }
        if (!r)
            break;
        h = save_hash(h, buf, (size_t)r);
    }
    close(fd);
    *out = h;
    return 0;
}

/* ---- backups ---------------------------------------------------------- */

int save_mkdirs(char *p)
{
    for (char *s = p + 1; *s; s++) {
        if (*s != '/')
            continue;
        *s = '\0';
        int r = mkdir(p, 0700);
        *s = '/';
        if (r != 0 && errno != EEXIST)
            return -1;
    }
    return mkdir(p, 0700) != 0 && errno != EEXIST ? -1 : 0;
}

static time_t g_prune_before;

static int prune_cb(const char *p, const struct stat *st, int type, struct FTW *f)
{
    if (f->level == 0)
        return 0;
    if (type == FTW_DP)
        rmdir(p); /* fails, harmlessly, when something is left in it */
    else if (type == FTW_F && st->st_mtime < g_prune_before)
        unlink(p);
    return 0;
}

static int copy_file(const char *from, const char *to)
{
    int in = open(from, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (in < 0)
        return -1;
    int out = open(to, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (out < 0) {
        int e = errno;
        close(in);
        errno = e;
        return -1;
    }
    static char buf[65536];
    int rc = 0;
    for (;;) {
        ssize_t r = read(in, buf, sizeof buf);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0) {
            rc = r < 0 ? -1 : 0;
            break;
        }
        if (write_all(out, buf, (size_t)r) != 0) {
            rc = -1;
            break;
        }
    }
    if (rc == 0 && fsync(out) != 0)
        rc = -1;
    int e = errno;
    close(in);
    close(out);
    if (rc != 0) {
        unlink(to);
        errno = e;
    }
    return rc;
}

static void split_path(const char *path, char *dir, size_t cap, const char **base)
{
    const char *sl = strrchr(path, '/');
    if (!sl) {
        snprintf(dir, cap, ".");
        *base = path;
    } else if (sl == path) {
        snprintf(dir, cap, "/");
        *base = sl + 1;
    } else {
        snprintf(dir, cap, "%.*s", (int)(sl - path), path);
        *base = sl + 1;
    }
}

static int backup_copy(const char *target, const char *root)
{
    char dir[PATH_MAX], real[PATH_MAX], d[PATH_MAX], name[PATH_MAX + 300];
    const char *base;
    split_path(target, dir, sizeof dir, &base);
    if (!realpath(dir, real))
        return -1;
    uint64_t h = save_hash(SAVE_HASH_INIT, real, strlen(real));
    if ((size_t)snprintf(d, sizeof d, "%s/%016llx", root, (unsigned long long)h) >= sizeof d) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (save_mkdirs(d) != 0)
        return -1;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    snprintf(name, sizeof name, "%s/%.200s.%lld-%09ld", d, base, (long long)ts.tv_sec, ts.tv_nsec);
    if (copy_file(target, name) != 0)
        return -1;
    g_prune_before = ts.tv_sec - BACKUP_DAYS * 86400;
    nftw(root, prune_cb, 16, FTW_PHYS | FTW_DEPTH);
    return 0;
}

/* ---- the child -------------------------------------------------------- */

enum { DISK_MATCH, DISK_CHANGED, DISK_GONE, DISK_ERROR };

/* Is the note still what we think it is?  A file that already holds exactly
 * the text we are about to write loses nothing either. */
static int disk_state(const char *target, const fid_t *expect, uint64_t own_hash)
{
    fid_t now;
    if (save_stat(target, &now) != 0)
        return DISK_ERROR;
    if (!expect->exists)
        return now.exists ? DISK_CHANGED : DISK_MATCH;
    if (!now.exists)
        return DISK_GONE;
    if (fid_same(expect, &now))
        return DISK_MATCH;
    uint64_t h;
    if (save_hash_file(target, &h) != 0)
        return DISK_ERROR;
    return h == expect->hash || h == own_hash ? DISK_MATCH : DISK_CHANGED;
}

static int report_state(save_res_t *r, int state)
{
    switch (state) {
    case DISK_MATCH:
        return 0;
    case DISK_CHANGED:
        r->status = SAVE_CONFLICT;
        return -1;
    case DISK_GONE:
        r->status = SAVE_GONE;
        return -1;
    default:
        r->status = SAVE_ERROR;
        r->err = errno;
        return -1;
    }
}

static int make_tmp(const char *dir, char *out, size_t cap, mode_t mode)
{
    static unsigned counter;
    for (int tries = 0; tries < 64; tries++) {
        if ((size_t)snprintf(out, cap, "%s/.dcnotes-%ld-%u.tmp", dir, (long)getpid(), counter++) >= cap) {
            errno = ENAMETOOLONG;
            return -1;
        }
        int fd = open(out, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, mode);
        if (fd >= 0 || errno != EEXIST)
            return fd;
    }
    errno = EEXIST;
    return -1;
}

/* owner, mode, extended attributes (ACLs live there): best effort */
static void copy_attrs(int fd, const char *target, const struct stat *st)
{
    (void)!fchown(fd, st->st_uid, st->st_gid);
    (void)!fchmod(fd, st->st_mode & 07777);
    char names[4096], val[4096];
    ssize_t n = listxattr(target, names, sizeof names);
    for (ssize_t i = 0; i < n; i += (ssize_t)strlen(names + i) + 1) {
        ssize_t v = getxattr(target, names + i, val, sizeof val);
        if (v >= 0)
            (void)!fsetxattr(fd, names + i, val, (size_t)v, 0);
    }
}

static int write_text(int fd, const char *a, size_t na, const char *c, size_t nc)
{
#ifdef DN_TEST
    if (g_save_die_at == ST_WRITE || g_save_fail_at == ST_WRITE) {
        if (write_all(fd, a, na / 2) != 0)
            return -1;
        DIE(ST_WRITE);
        if (FAULT(ST_WRITE))
            return -1;
        a += na / 2;
        na -= na / 2;
    }
#endif
    if (write_all(fd, a, na) != 0)
        return -1;
    return write_all(fd, c, nc);
}

static void fail(save_res_t *r, int stage)
{
    r->status = SAVE_ERROR;
    r->err = errno ? errno : EIO;
    r->stage = stage;
}

static void do_save(const buf_t *b, const char *path, const fid_t *expect, int flags, const char *root,
                    unsigned new_mode, save_res_t *r)
{
    const char *a, *c;
    size_t na, nc;
    buf_segments(b, &a, &na, &c, &nc);
    uint64_t own = save_hash(save_hash(SAVE_HASH_INIT, a, na), c, nc);
    int force = flags & SAVE_FORCE;

    /* a symbolic link stays: the file it points to is what changes */
    char target[PATH_MAX];
    struct stat ls, st;
    if (lstat(path, &ls) == 0 && S_ISLNK(ls.st_mode)) {
        if (!realpath(path, target)) {
            fail(r, ST_TMP);
            return;
        }
    } else if ((size_t)snprintf(target, sizeof target, "%s", path) >= sizeof target) {
        errno = ENAMETOOLONG;
        fail(r, ST_TMP);
        return;
    }
    int present = stat(target, &st) == 0;
    if (!present && errno != ENOENT) {
        fail(r, ST_TMP);
        return;
    }
    if (present && !S_ISREG(st.st_mode)) {
        errno = EINVAL;
        fail(r, ST_TMP);
        return;
    }
    if (!force && report_state(r, disk_state(target, expect, own)) != 0)
        return;
    if (present && access(target, W_OK) != 0) {
        fail(r, ST_TMP);
        return;
    }

    DIE(ST_BACKUP);
    if (present && (flags & SAVE_BACKUP) && root[0]) {
        if (FAULT(ST_BACKUP) || backup_copy(target, root) != 0)
            r->backup_err = errno ? errno : EIO;
        else
            r->backed_up = 1;
    }
    /* A rename would break a hard link, and needs a writable directory.
     * Writing over the old file is not atomic, so it requires the backup
     * whenever this save was asked to make one. */
    int inplace = present && st.st_nlink > 1;

    char dir[PATH_MAX], tmp[PATH_MAX];
    const char *base;
    split_path(target, dir, sizeof dir, &base);
    int fd = -1;
    tmp[0] = '\0';
    if (!inplace) {
        fd = FAULT(ST_TMP) ? -1 : make_tmp(dir, tmp, sizeof tmp, present || new_mode ? 0600 : 0666);
        if (fd < 0) {
            tmp[0] = '\0';
            if (present && errno == EACCES) {
                inplace = 1;
            } else {
                fail(r, ST_TMP);
                return;
            }
        }
    }
    if (inplace) {
        if ((flags & SAVE_BACKUP) && !r->backed_up) {
            errno = r->backup_err ? r->backup_err : EIO;
            fail(r, ST_BACKUP);
            return;
        }
        fd = open(target, O_WRONLY | O_CLOEXEC);
        if (fd < 0) {
            fail(r, ST_TMP);
            return;
        }
        r->in_place = 1;
    } else if (present) {
        copy_attrs(fd, target, &st);
    } else if (new_mode) {
        (void)!fchmod(fd, new_mode & 07777);
    }
    DIE(ST_TMP);

    if (write_text(fd, a, na, c, nc) != 0) {
        fail(r, ST_WRITE);
        goto cleanup;
    }
    DIE(ST_SYNC);
    if (inplace && ftruncate(fd, (off_t)(na + nc)) != 0) {
        fail(r, ST_WRITE);
        goto cleanup;
    }
    if (FAULT(ST_SYNC) || fsync(fd) != 0) {
        fail(r, ST_SYNC);
        goto cleanup;
    }

    if (!inplace) {
        DIE(ST_PRERENAME);
        if (!force && report_state(r, disk_state(target, expect, own)) != 0)
            goto cleanup;
        int rc;
        if (FAULT(ST_RENAME)) {
            rc = -1;
        } else if (expect->exists || force) {
            rc = rename(tmp, target);
        } else {
            rc = renameat2(AT_FDCWD, tmp, AT_FDCWD, target, RENAME_NOREPLACE);
            if (rc != 0 && (errno == EINVAL || errno == ENOSYS))
                rc = access(target, F_OK) == 0 ? (errno = EEXIST, -1) : rename(tmp, target);
        }
        if (rc != 0) {
            if (errno == EEXIST)
                r->status = SAVE_CONFLICT;
            else
                fail(r, ST_RENAME);
            goto cleanup;
        }
        tmp[0] = '\0';
        DIE(ST_RENAME);

        int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dfd >= 0) {
            (void)!fsync(dfd); /* the text is safe; only the name may lag */
            close(dfd);
        }
    }
    DIE(ST_DIRSYNC);

    struct stat fin;
    if (fstat(fd, &fin) != 0) {
        fail(r, ST_DIRSYNC);
        goto cleanup;
    }
    fid_from(&r->fid, &fin);
    r->fid.hash = own;
    r->status = SAVE_OK;

cleanup:
    if (tmp[0])
        unlink(tmp);
    close(fd);
}

int save_start(save_job_t *j, const buf_t *b, const char *path, const fid_t *expect, int flags,
               const char *backup_root, unsigned new_mode)
{
    int p[2];
    if (pipe2(p, O_CLOEXEC) != 0)
        return -1;
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    pid_t pid = fork();
    if (pid < 0) {
        int e = errno;
        close(p[0]);
        close(p[1]);
        errno = e;
        return -1;
    }
    if (pid == 0) {
        close(p[0]);
        signal(SIGPIPE, SIG_IGN);
        save_res_t r;
        memset(&r, 0, sizeof r);
        do_save(b, path, expect, flags, backup_root, new_mode, &r);
        (void)!write_all(p[1], (const char *)&r, sizeof r);
        _exit(0);
    }
    close(p[1]);
    j->pid = pid;
    j->fd = p[0];
    j->got = 0;
    return 0;
}

int save_poll(save_job_t *j, save_res_t *r)
{
    for (;;) {
        ssize_t n = read(j->fd, (char *)&j->res + j->got, sizeof j->res - j->got);
        if (n > 0) {
            j->got += (size_t)n;
            if (j->got < sizeof j->res)
                continue;
            *r = j->res;
            break;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && errno == EAGAIN)
            return 0;
        /* end of file before a full result: the child died */
        memset(r, 0, sizeof *r);
        r->status = SAVE_CRASHED;
        break;
    }
    close(j->fd);
    j->fd = -1;
    while (waitpid(j->pid, NULL, 0) < 0 && errno == EINTR) {
    }
    return 1;
}

void save_wait(save_job_t *j, save_res_t *r)
{
    for (;;) {
        if (save_poll(j, r))
            return;
        struct pollfd p = {j->fd, POLLIN, 0};
        poll(&p, 1, -1);
    }
}

void save_sweep(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d)
        return;
    time_t limit = time(NULL) - TMP_MAX_AGE;
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t l = strlen(e->d_name);
        struct stat st;
        if (strncmp(e->d_name, ".dcnotes-", 9) || l < 13 || strcmp(e->d_name + l - 4, ".tmp"))
            continue;
        if (fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(st.st_mode) &&
            st.st_mtime < limit)
            unlinkat(dirfd(d), e->d_name, 0);
    }
    closedir(d);
}
