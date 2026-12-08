#pragma once

#include <stdarg.h>
#include <stdio.h>
#include <stddef.h>

/* Where a command's output goes: the USB console or a TCP client. */
struct out {
    void (*write)(void *ctx, const char *s, size_t n);
    void *ctx;
};

/* printf one line; "\r\n" is added. */
static inline void outf(const struct out *o, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
static inline void outf(const struct out *o, const char *fmt, ...)
{
    char buf[400];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf - 2, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if (n > (int)sizeof buf - 3) {
        n = sizeof buf - 3;
    }
    buf[n++] = '\r';
    buf[n++] = '\n';
    o->write(o->ctx, buf, n);
}
