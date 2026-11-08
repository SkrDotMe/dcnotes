/* vault.c - walking the vault in slices, and inotify.
 *
 * The walk never follows a symbolic link and never leaves the root.  Hidden
 * files and folders (.obsidian, .trash, our temporary files) do not exist
 * for it.  inotify watches folders, so an editor replacing a file by rename
 * is seen like any other change. */
#include "vault.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/openat2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "save.h"

#define MAX_INDEXED (32u << 20)

int vault_openat(int rootfd, const char *rel, int flags)
{
    struct open_how how;
    memset(&how, 0, sizeof how);
    how.flags = (uint64_t)flags | O_CLOEXEC;
    how.resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS;
    if (flags & O_CREAT)
        how.mode = 0666;
    int fd = (int)syscall(SYS_openat2, rootfd, rel[0] ? rel : ".", &how, sizeof how);
    if (fd >= 0 || errno != ENOSYS)
        return fd;
    /* older kernels: our paths have no ".." but a link could be in the middle */
    return openat(rootfd, rel[0] ? rel : ".", flags | O_CLOEXEC | O_NOFOLLOW, 0666);
}

static int is_md(const char *s)
{
    size_t n = strlen(s);
    return n >= 3 && s[n - 3] == '.' && (s[n - 2] == 'm' || s[n - 2] == 'M') && (s[n - 1] == 'd' || s[n - 1] == 'D');
}

int vault_read(vault_t *v, const char *rel)
{
    int fd = vault_openat(v->rootfd, rel, O_RDONLY | O_NONBLOCK);
    if (fd < 0)
        return -1;
    v->rb.len = 0;
    char buf[65536];
    for (;;) {
        ssize_t r = read(fd, buf, sizeof buf);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0 || (r && sb_put(&v->rb, buf, (size_t)r) != 0)) {
            int e = errno;
            close(fd);
            errno = e;
            return -1;
        }
        if (!r)
            break;
    }
    close(fd);
    return 0;
}

static void look_at_file(vault_t *v, const char *rel, const struct stat *st, int *changed)
{
    index_t *ix = &v->ix;
    uint32_t id = idx_find(ix, rel);
    int md = is_md(rel);
    if (id == IDX_NONE) {
        id = idx_add(ix, rel, !md);
        if (id == IDX_NONE)
            return;
        *changed = 1;
    }
    note_t *N = &ix->notes[id];
    N->seen = v->scan_gen;
    uint64_t m = (uint64_t)st->st_mtim.tv_sec * NS_PER_SEC + (uint64_t)st->st_mtim.tv_nsec;
    if ((N->flags & NOTE_INDEXED) && N->mtime_ns == m && N->size == (uint64_t)st->st_size)
        return;
    if (!md || (uint64_t)st->st_size > MAX_INDEXED) {
        N->flags |= NOTE_INDEXED;
    } else if (vault_read(v, rel) == 0) {
        if (idx_index_text(ix, id, v->rb.p ? v->rb.p : "", v->rb.len, 1) == 0)
            *changed = 1;
        N = &ix->notes[id];
    }
    N->mtime_ns = m;
    N->size = (uint64_t)st->st_size;
}

int vault_update(vault_t *v, const char *rel)
{
    struct stat st;
    int changed = 0;
    if (fstatat(v->rootfd, rel, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(st.st_mode)) {
        uint32_t id = idx_find(&v->ix, rel);
        if (id != IDX_NONE) {
            idx_remove(&v->ix, id);
            changed = 1;
        }
        return changed;
    }
    look_at_file(v, rel, &st, &changed);
    return changed;
}

static void push_dir(vault_t *v, const char *rel)
{
    if (v->nstack == v->stack_cap) {
        size_t nc = v->stack_cap ? v->stack_cap * 2 : 64;
        char **p = realloc(v->stack, nc * sizeof *p);
        if (!p)
            return;
        v->stack = p;
        v->stack_cap = nc;
    }
    char *d = strdup(rel);
    if (d)
        v->stack[v->nstack++] = d;
}

static void close_dir(vault_t *v)
{
    if (v->dir)
        closedir(v->dir);
    v->dir = NULL;
    free(v->dir_rel);
    v->dir_rel = NULL;
}

void vault_rescan(vault_t *v)
{
    if (v->scanning) {
        v->rescan_wanted = 1;
        return;
    }
    v->scan_gen++;
    v->scanning = 1;
    push_dir(v, "");
}

static void finish_scan(vault_t *v)
{
    index_t *ix = &v->ix;
    for (uint32_t i = 0; i < ix->nnotes; i++)
        if ((ix->notes[i].flags & NOTE_LIVE) && ix->notes[i].seen != v->scan_gen)
            idx_remove(ix, i);
    ix->ready = 1;
    v->scanning = 0;
    if (v->rescan_wanted) {
        v->rescan_wanted = 0;
        vault_rescan(v);
    }
}

static int open_next(vault_t *v)
{
    while (v->nstack) {
        char *rel = v->stack[--v->nstack];
        int fd = vault_openat(v->rootfd, rel, O_RDONLY | O_DIRECTORY);
        DIR *d = fd >= 0 ? fdopendir(fd) : NULL;
        if (!d) {
            if (fd >= 0)
                close(fd);
            free(rel);
            continue;
        }
        v->dir = d;
        v->dir_rel = rel;
        if (v->w.fd >= 0) {
            char full[PATH_MAX + 1];
            if ((size_t)snprintf(full, sizeof full, "%s/%s", v->root, rel) < sizeof full)
                watch_add(&v->w, full, rel);
        }
        return 1;
    }
    return 0;
}

int vault_step(vault_t *v, uint64_t budget_ns)
{
    if (!v->scanning)
        return 0;
    uint64_t t0 = mono_ns();
    for (;;) {
        if (!v->dir && !open_next(v)) {
            finish_scan(v);
            return v->scanning;
        }
        struct dirent *e = readdir(v->dir);
        if (!e) {
            close_dir(v);
            continue;
        }
        if (e->d_name[0] == '.')
            continue;
        char rel[PATH_MAX];
        if ((size_t)snprintf(rel, sizeof rel, "%s%s%s", v->dir_rel, v->dir_rel[0] ? "/" : "", e->d_name) >= sizeof rel)
            continue;
        struct stat st;
        if (fstatat(v->rootfd, rel, &st, AT_SYMLINK_NOFOLLOW) != 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            push_dir(v, rel);
        } else if (S_ISREG(st.st_mode)) {
            int ch = 0;
            look_at_file(v, rel, &st, &ch);
            if (mono_ns() - t0 >= budget_ns)
                return 1;
        }
    }
}

int vault_open(vault_t *v, const char *root, int watch)
{
    memset(v, 0, sizeof *v);
    v->rootfd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (v->rootfd < 0)
        return -1;
    snprintf(v->root, sizeof v->root, "%s", root);
    idx_init(&v->ix);
    v->w.fd = -1;
    if (watch)
        watch_init(&v->w);
    vault_rescan(v);
    return 0;
}

void vault_close(vault_t *v)
{
    close_dir(v);
    while (v->nstack)
        free(v->stack[--v->nstack]);
    free(v->stack);
    sb_free(&v->rb);
    watch_free(&v->w);
    idx_free(&v->ix);
    if (v->rootfd >= 0)
        close(v->rootfd);
    v->rootfd = -1;
}

/* ---- inotify ---------------------------------------------------------- */

int watch_init(watch_t *w)
{
    w->rel = NULL;
    w->cap = 0;
    w->limited = 0;
    w->fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    return w->fd;
}

void watch_free(watch_t *w)
{
    for (int i = 0; i < w->cap; i++)
        free(w->rel[i]);
    free(w->rel);
    w->rel = NULL;
    w->cap = 0;
    if (w->fd >= 0)
        close(w->fd);
    w->fd = -1;
}

int watch_add(watch_t *w, const char *full, const char *rel)
{
    if (w->fd < 0)
        return -1;
    int wd = inotify_add_watch(w->fd, full,
                               IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE | IN_ONLYDIR | IN_DONT_FOLLOW);
    if (wd < 0) {
        if (errno == ENOSPC)
            w->limited = 1;
        return -1;
    }
    if (wd >= w->cap) {
        int nc = w->cap ? w->cap : 64;
        while (nc <= wd)
            nc *= 2;
        char **p = realloc(w->rel, (size_t)nc * sizeof *p);
        if (!p)
            return -1;
        memset(p + w->cap, 0, (size_t)(nc - w->cap) * sizeof *p);
        w->rel = p;
        w->cap = nc;
    }
    char *d = strdup(rel);
    if (!d)
        return -1;
    free(w->rel[wd]); /* the same folder again, perhaps under a new name */
    w->rel[wd] = d;
    return 0;
}

int watch_read(watch_t *w, watch_fn fn, void *ctx)
{
    char buf[65536] __attribute__((aligned(__alignof__(struct inotify_event))));
    int rescan = 0;
    ssize_t n = read(w->fd, buf, sizeof buf);
    for (char *p = buf; n > 0 && p < buf + n;) {
        const struct inotify_event *e = (const struct inotify_event *)p;
        p += sizeof *e + e->len;
        if (e->mask & IN_Q_OVERFLOW) {
            rescan = 1;
            continue;
        }
        if (e->mask & IN_IGNORED) {
            if (e->wd >= 0 && e->wd < w->cap) {
                free(w->rel[e->wd]);
                w->rel[e->wd] = NULL;
            }
            continue;
        }
        if (e->wd < 0 || e->wd >= w->cap || !w->rel[e->wd] || !e->len || e->name[0] == '.')
            continue;
        if (e->mask & IN_ISDIR) { /* new, moved or gone folders: walk again */
            rescan = 1;
            continue;
        }
        char rel[PATH_MAX];
        const char *d = w->rel[e->wd];
        if ((size_t)snprintf(rel, sizeof rel, "%s%s%s", d, d[0] ? "/" : "", e->name) >= sizeof rel)
            continue;
        fn(ctx, e->mask & (IN_DELETE | IN_MOVED_FROM) ? WE_REMOVED : WE_CHANGED, rel);
    }
    return rescan;
}
