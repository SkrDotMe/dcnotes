/* sink.c - buffered output to a file descriptor */
#include "sink.h"

#include <string.h>

#include "util.h"

static void fd_put(sink_t *s, const char *p, size_t n)
{
    fdsink_t *f = s->ctx;
    if (n > sizeof f->buf - f->len) {
        if (fd_sink_flush(f) != 0)
            return;
        if (n > sizeof f->buf) {
            if (write_all(f->fd, p, n) != 0)
                f->err = 1;
            return;
        }
    }
    memcpy(f->buf + f->len, p, n);
    f->len += n;
}

void fd_sink_init(fdsink_t *f, int fd)
{
    f->s.put = fd_put;
    f->s.total = 0;
    f->s.ctx = f;
    f->fd = fd;
    f->err = 0;
    f->len = 0;
}

int fd_sink_flush(fdsink_t *f)
{
    if (f->len && !f->err && write_all(f->fd, f->buf, f->len) != 0)
        f->err = 1;
    f->len = 0;
    return f->err ? -1 : 0;
}
