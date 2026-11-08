/* sink.h - a small output abstraction used by the clipboard code */
#ifndef DN_SINK_H
#define DN_SINK_H

#include <stddef.h>
#include <stdint.h>

typedef struct sink {
    void (*put)(struct sink *s, const char *p, size_t n); /* NULL: count only */
    uint64_t total;
    void    *ctx;
} sink_t;

static inline void sink_put(sink_t *s, const char *p, size_t n)
{
    s->total += n;
    if (s->put)
        s->put(s, p, n);
}

/* buffered sink on a file descriptor; fd_sink_flush returns 0 or -1 */
typedef struct {
    sink_t s;
    int    fd, err;
    size_t len;
    char   buf[65536];
} fdsink_t;

void fd_sink_init(fdsink_t *f, int fd);
int  fd_sink_flush(fdsink_t *f);

#endif
