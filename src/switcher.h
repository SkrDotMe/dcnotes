/* switcher.h - fuzzy matching of note names */
#ifndef DN_SWITCHER_H
#define DN_SWITCHER_H

#include <stddef.h>
#include <stdint.h>

#include "index.h"

#define SW_MAX 48

typedef struct {
    uint32_t note;
    int      alias;  /* index of the matching alias, or -1 */
    int      score;
} sw_item_t;

enum { SW_OFF, SW_OPEN, SW_NEW, SW_RENAME };

typedef struct {
    int       mode;
    char      q[512];
    size_t    qn;
    sw_item_t it[SW_MAX];
    int       n, sel;
} sw_t;

/* -1 = no match; bigger is better.  Both strings are normalised. */
int fuzzy_score(const char *q, size_t qn, const char *t, size_t tn);

/* The best notes for a query (raw text).  Notes in boost[] rank first in
 * that order when the query is empty.  Returns how many are in out. */
int sw_search(index_t *ix, const char *q, size_t qn, const uint32_t *boost, int nboost, sw_item_t *out, int max);

#endif
