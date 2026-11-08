/* utf8.h - UTF-8 decoding and terminal cell width */
#ifndef DN_UTF8_H
#define DN_UTF8_H

#include <stddef.h>
#include <stdint.h>

/* Decode one code point from s[0..n) (n >= 1).  Returns its length 1..4,
 * or 0 for an invalid or truncated sequence (overlong forms, surrogates
 * and values above U+10FFFF are invalid). */
int    utf8_decode(const unsigned char *s, size_t n, uint32_t *cp);

/* Cells the code point takes: 0 (combining), 1 or 2 (East Asian wide,
 * emoji), or -1 when it must not be sent to a terminal (C0 / C1 controls,
 * DEL, bidirectional overrides).  Locale-independent. */
int    utf8_width(uint32_t cp);

size_t utf8_encode(uint32_t cp, char *out); /* 1..4 bytes */

/* Length in bytes of the grapheme cluster at s[0..n) (n >= 1): a code point
 * with its combining marks, ZWJ sequences and regional-indicator pairs.
 * *cells is its width on screen.  *printable is 0 when the bytes must not be
 * sent to a terminal (invalid UTF-8, controls, a mark with no base): such a
 * cluster takes one cell and is drawn as a replacement character. */
size_t utf8_cluster(const unsigned char *s, size_t n, int *cells, int *printable);

/* Normal form for comparing names: case folded and with common Latin
 * combining sequences composed, so "Ä", "ä" and "a" + U+0308 are the same.
 * out must hold n bytes; the result is never longer.  Returns its length. */
size_t utf8_norm(const char *s, size_t n, char *out);

/* Find q in s[from..n) without regard to case or composition.  1 and the
 * match in s[*a..*b), or 0. */
int utf8_find(const char *s, size_t n, size_t from, const char *q, size_t qn, size_t *a, size_t *b);

#endif
