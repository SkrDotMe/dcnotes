/* doc.c - the life of one open note.
 *
 * The rule that matters: a text is written only when it differs from what
 * was loaded or last saved, and never over a file that changed under us. */
#include "doc.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "util.h"

#define SAVE_DELAY_NS  NS_PER_SEC
#define RETRY_NS       (5 * NS_PER_SEC)
#define CHECK_DELAY_NS (50 * NS_PER_MS)
#define MAX_NOTE       (32u << 20)   /* larger notes open read-only */
#define MAX_FILE       (1024u << 20) /* larger files are refused    */
#define WORDS_MAX      (2u << 20)

static void note(doc_t *d, int alert, const char *fmt, const char *arg)
{
    snprintf(d->note, sizeof d->note, fmt, arg);
    d->note_alert = alert;
}

/* read the whole file and its identity; a file that changes meanwhile is
 * read again */
static int read_file(const char *path, char **out, size_t *len, fid_t *f, int *big)
{
    for (int tries = 0; tries < 5; tries++) {
        int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0)
            return -1;
        struct stat a, c;
        if (fstat(fd, &a) != 0 || !S_ISREG(a.st_mode) || (uint64_t)a.st_size > MAX_FILE) {
            int e = S_ISREG(a.st_mode) ? EFBIG : EINVAL;
            close(fd);
            errno = e;
            return -1;
        }
        size_t cap = (size_t)a.st_size + 1, n = 0;
        char *p = malloc(cap);
        if (!p) {
            close(fd);
            errno = ENOMEM;
            return -1;
        }
        for (;;) {
            if (n == cap) {
                char *q = realloc(p, cap * 2);
                if (!q) {
                    free(p);
                    close(fd);
                    errno = ENOMEM;
                    return -1;
                }
                p = q;
                cap *= 2;
            }
            ssize_t r = read(fd, p + n, cap - n);
            if (r < 0 && errno == EINTR)
                continue;
            if (r < 0) {
                int e = errno;
                free(p);
                close(fd);
                errno = e;
                return -1;
            }
            if (!r)
                break;
            n += (size_t)r;
        }
        int same = fstat(fd, &c) == 0 && a.st_mtim.tv_nsec == c.st_mtim.tv_nsec &&
                   a.st_mtim.tv_sec == c.st_mtim.tv_sec && a.st_size == c.st_size;
        close(fd);
        if (!same && tries < 4) {
            free(p);
            continue;
        }
        if (save_stat(path, f) != 0) {
            free(p);
            return -1;
        }
        f->hash = save_hash(SAVE_HASH_INIT, p, n);
        *out = p;
        *len = n;
        *big = n > MAX_NOTE;
        return 0;
    }
    errno = EAGAIN;
    return -1;
}

void doc_dir(const char *path, char *dir, size_t cap)
{
    char real[PATH_MAX];
    const char *src = realpath(path, real) ? real : path;
    const char *sl = strrchr(src, '/');
    if (!sl)
        snprintf(dir, cap, ".");
    else
        snprintf(dir, cap, "%.*s", sl == src ? 1 : (int)(sl - src), src);
}

int doc_open(doc_t *d, const char *path, const char *backup_root, char *err, size_t cap)
{
    memset(d, 0, sizeof *d);
    d->words = -1;
    if ((size_t)snprintf(d->path, sizeof d->path, "%s", path) >= sizeof d->path) {
        snprintf(err, cap, "polku on liian pitkä");
        return -1;
    }
    snprintf(d->backup_root, sizeof d->backup_root, "%s", backup_root);

    char *data = NULL;
    size_t n = 0;
    int big = 0;
    struct stat st;
    if (stat(path, &st) == 0) {
        if (!S_ISREG(st.st_mode)) {
            snprintf(err, cap, "%.200s ei ole tavallinen tiedosto", path);
            return -1;
        }
        if (read_file(path, &data, &n, &d->disk, &big) != 0) {
            snprintf(err, cap, "ei voi lukea %.200s: %s", path, strerror(errno));
            return -1;
        }
        d->mode = st.st_mode & 07777;
    } else if (errno != ENOENT) {
        snprintf(err, cap, "%.200s: %s", path, strerror(errno));
        return -1;
    }
    if (ed_load(&d->ed, data ? data : "", n) != 0) {
        free(data);
        snprintf(err, cap, "muisti loppui");
        return -1;
    }
    free(data);
    d->saved_rev = d->ed.b.rev;
    d->too_big = big;
    d->ed.readonly = big || (d->disk.exists && access(path, W_OK) != 0);
    char dir[PATH_MAX];
    doc_dir(path, dir, sizeof dir);
    save_sweep(dir);
    return 0;
}

void doc_close(doc_t *d) { ed_free(&d->ed); }

void doc_changed(doc_t *d, uint64_t now)
{
    if (!doc_dirty(d))
        d->dirty_since = 0;
    else if (!d->dirty_since)
        d->dirty_since = now ? now : 1;
}

void doc_save_soon(doc_t *d)
{
    if (doc_dirty(d)) {
        d->dirty_since = 1;
        d->retry_at = 0;
    }
}

static void make_copy_name(doc_t *d)
{
    char stamp[32], extra[16] = "";
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(stamp, sizeof stamp, "%Y-%m-%d %H%M", &tm);
    if (d->copy_n)
        snprintf(extra, sizeof extra, " %d", d->copy_n + 1);
    const char *sl = strrchr(d->path, '/');
    const char *dot = strrchr(sl ? sl + 1 : d->path, '.');
    int stem = (int)(dot && dot != (sl ? sl + 1 : d->path) ? dot - d->path : (long)strlen(d->path));
    snprintf(d->copy_path, sizeof d->copy_path, "%.*s (ristiriita %s%s)%s", stem, d->path, stamp, extra,
             d->path[stem] ? d->path + stem : "");
}

static void start(doc_t *d, int kind, uint64_t now)
{
    if (d->job_on || d->ed.readonly)
        return;
    const char *p = d->path;
    fid_t ex = d->disk;
    int flags = 0;
    if (kind == JOB_FORCE)
        flags |= SAVE_FORCE;
    if (kind == JOB_RECREATE || kind == JOB_COPY)
        memset(&ex, 0, sizeof ex);
    if (kind == JOB_COPY) {
        make_copy_name(d);
        p = d->copy_path;
    } else if (!d->backed_up && d->backup_root[0]) {
        flags |= SAVE_BACKUP;
    }
    if (save_start(&d->job, &d->ed.b, p, &ex, flags, d->backup_root, d->mode) != 0) {
        d->save_err = errno;
        d->retry_at = now + RETRY_NS;
        note(d, 1, "tallennus ei käynnisty: %s", strerror(errno));
        return;
    }
    d->job_on = 1;
    d->job_kind = kind;
    d->job_rev = d->ed.b.rev;
    d->job_t0 = now;
}

static void finish(doc_t *d, const save_res_t *r, uint64_t now)
{
    d->job_on = 0;
    switch (r->status) {
    case SAVE_OK:
        d->disk = r->fid;
        d->saved_rev = d->job_rev;
        d->save_err = 0;
        d->retry_at = 0;
        d->conflict = CONFLICT_NONE;
        if (!r->backup_err && d->job_kind != JOB_COPY)
            d->backed_up = 1;
        if (r->backup_err && !d->backup_warned) {
            d->backup_warned = 1;
            note(d, 1, "varmuuskopio epäonnistui: %s", strerror(r->backup_err));
        }
        if (d->job_kind == JOB_COPY) {
            memcpy(d->path, d->copy_path, sizeof d->path);
            d->copy_n = 0;
            note(d, 0, "jatkat kopiossa %.200s", d->path);
        }
        d->dirty_since = doc_dirty(d) ? (d->job_t0 ? d->job_t0 : 1) : 0;
        break;
    case SAVE_CONFLICT:
        if (d->job_kind == JOB_COPY && d->copy_n < 99) { /* the name was taken */
            d->copy_n++;
            start(d, JOB_COPY, now);
        } else {
            d->conflict = CONFLICT_CHANGED;
        }
        break;
    case SAVE_GONE:
        d->conflict = CONFLICT_GONE;
        break;
    default:
        d->save_err = r->status == SAVE_CRASHED ? -1 : (r->err ? r->err : EIO);
        d->retry_at = now + RETRY_NS;
        if (r->status == SAVE_CRASHED)
            note(d, 1, "tallennus kaatui, yritetään uudelleen%s", "");
        else
            note(d, 1, "tallennus epäonnistui: %s", strerror(d->save_err));
        break;
    }
    if (!d->job_on && d->check_pending) {
        d->check_pending = 0;
        doc_check(d, now);
    }
}

void doc_tick(doc_t *d, uint64_t now)
{
    if (d->check_at && now >= d->check_at) {
        d->check_at = 0;
        doc_check(d, now);
    }
    if (d->job_on || d->conflict || d->ed.readonly || !doc_dirty(d) || !d->dirty_since)
        return;
    if (d->retry_at && now < d->retry_at)
        return;
    if (d->dirty_since == 1 || now - d->dirty_since >= SAVE_DELAY_NS)
        start(d, JOB_NORMAL, now);
}

int doc_timeout_ms(const doc_t *d, uint64_t now)
{
    uint64_t at = 0;
    if (!d->job_on && !d->conflict && !d->ed.readonly && doc_dirty(d) && d->dirty_since) {
        at = d->dirty_since == 1 ? now : d->dirty_since + SAVE_DELAY_NS;
        if (d->retry_at > at)
            at = d->retry_at;
    }
    if (d->check_at && (!at || d->check_at < at))
        at = d->check_at;
    if (!at)
        return -1;
    return at <= now ? 0 : (int)((at - now) / NS_PER_MS) + 1;
}

int doc_job_fd(const doc_t *d) { return d->job_on ? d->job.fd : -1; }

void doc_job_poll(doc_t *d, uint64_t now)
{
    save_res_t r;
    if (d->job_on && save_poll(&d->job, &r))
        finish(d, &r, now);
}

int doc_read_disk(const doc_t *d, char **p, size_t *n)
{
    fid_t f;
    int big;
    return read_file(d->path, p, n, &f, &big);
}

void doc_check_soon(doc_t *d, uint64_t now) { d->check_at = now + CHECK_DELAY_NS; }

static void replace_text(doc_t *d, const char *p, size_t n, const fid_t *f)
{
    ed_t *e = &d->ed;
    size_t l = buf_line_of(&e->b, e->cur), rel = e->cur - buf_line_start(&e->b, l);
    if (buf_edit(&e->b, 0, buf_len(&e->b), p, n, e->cur, 0, 0) != 0) {
        note(d, 1, "muisti loppui%s", "");
        return;
    }
    if (l >= e->b.nl)
        l = e->b.nl - 1;
    e->cur = 0;
    e->sel = 0;
    /* the same place in the line, but never inside a character */
    ed_fetch(e, l);
    size_t at = 0;
    int col = 0;
    while (at < e->sn) {
        int cells, pr;
        size_t k = layout_step(e->s, e->sn, at, col, e->tab ? e->tab : 4, &cells, &pr);
        if (at + k > rel)
            break;
        at += k;
        col += cells;
    }
    e->cur = buf_line_start(&e->b, l) + at;
    e->want = -1;
    if (e->top >= e->b.nl) {
        e->top = e->b.nl - 1;
        e->top_row = 0;
    }
    d->disk = *f;
    d->saved_rev = e->b.rev;
    d->dirty_since = 0;
    d->conflict = CONFLICT_NONE;
}

void doc_reload(doc_t *d, uint64_t now)
{
    (void)now;
    if (d->job_on) {
        d->check_pending = 1;
        return;
    }
    char *p;
    size_t n;
    int big;
    fid_t f;
    if (read_file(d->path, &p, &n, &f, &big) != 0) {
        note(d, 1, "lataus epäonnistui: %s", strerror(errno));
        return;
    }
    replace_text(d, p, n, &f);
    free(p);
    if (!d->note_alert || !d->note[0])
        note(d, 0, "ladattu levyltä%s", "");
}

void doc_check(doc_t *d, uint64_t now)
{
    if (d->job_on) {
        d->check_pending = 1;
        return;
    }
    fid_t f;
    if (save_stat(d->path, &f) != 0)
        return;
    if (!f.exists) {
        if (d->disk.exists && d->conflict != CONFLICT_GONE) {
            d->conflict = CONFLICT_GONE;
            note(d, 1, "tiedosto on poistettu levyltä%s", "");
        }
        return;
    }
    if (f.exists && d->disk.exists && fid_same(&f, &d->disk)) {
        d->conflict = CONFLICT_NONE;
        return;
    }
    uint64_t h;
    if (d->disk.exists && save_hash_file(d->path, &h) == 0 && h == d->disk.hash) {
        f.hash = h;
        d->disk = f; /* touched, or replaced by the same text */
        d->conflict = CONFLICT_NONE;
        return;
    }
    if (doc_dirty(d)) {
        d->conflict = CONFLICT_CHANGED;
        return;
    }
    doc_reload(d, now);
}

void doc_keep_mine(doc_t *d, uint64_t now)
{
    d->conflict = CONFLICT_NONE;
    start(d, JOB_FORCE, now);
}

void doc_save_copy(doc_t *d, uint64_t now)
{
    d->copy_n = 0;
    start(d, JOB_COPY, now);
}

void doc_recreate(doc_t *d, uint64_t now)
{
    d->conflict = CONFLICT_NONE;
    start(d, JOB_RECREATE, now);
}

int doc_flush(doc_t *d, uint64_t now, int copy_on_conflict)
{
    for (int tries = 0; tries < 8; tries++) {
        if (d->job_on) {
            save_res_t r;
            save_wait(&d->job, &r);
            finish(d, &r, now);
            continue;
        }
        if (!doc_dirty(d) || d->ed.readonly)
            return 0;
        if (d->conflict) {
            if (!copy_on_conflict)
                return -1;
            doc_save_copy(d, now);
        } else if (tries > 0 && d->save_err) {
            return -1;
        } else {
            start(d, JOB_NORMAL, now);
        }
        if (!d->job_on)
            return -1;
    }
    return doc_dirty(d) && !d->ed.readonly ? -1 : 0;
}

long doc_words(doc_t *d)
{
    const buf_t *b = &d->ed.b;
    if (d->words_rev == b->rev)
        return d->words;
    d->words_rev = b->rev;
    d->words = -1;
    size_t n = buf_len(b);
    if (n > WORDS_MAX)
        return -1;
    long w = 0;
    int in = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = buf_at(b, i);
        int sp = c == ' ' || c == '\t' || c == '\n' || c == '\r';
        if (!sp && !in)
            w++;
        in = !sp;
    }
    d->words = w;
    return w;
}
