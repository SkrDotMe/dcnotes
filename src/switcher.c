/* switcher.c - fuzzy matching: an exact name beats a prefix, which beats a
 * substring, which beats scattered letters at word starts. */
#include "switcher.h"

#include <string.h>

#include "utf8.h"

static int boundary(const char *t, size_t i)
{
    return i == 0 || t[i - 1] == '/' || t[i - 1] == ' ' || t[i - 1] == '-' || t[i - 1] == '_' || t[i - 1] == '.';
}

int fuzzy_score(const char *q, size_t qn, const char *t, size_t tn)
{
    if (!qn)
        return 0;
    if (qn > tn)
        return -1;
    if (qn == tn && !memcmp(q, t, qn))
        return 4000;
    if (!memcmp(q, t, qn))
        return 3000 - (int)(tn > 500 ? 500 : tn);
    const char *hit = memmem(t, tn, q, qn);
    if (hit) {
        size_t at = (size_t)(hit - t);
        return (boundary(t, at) ? 2000 : 1000) - (int)(at > 500 ? 500 : at);
    }
    int score = 0;
    size_t i = 0, last = (size_t)-2;
    for (size_t j = 0; j < tn && i < qn; j++) {
        if (t[j] != q[i])
            continue;
        score += last + 1 == j ? 6 : -1;
        if (boundary(t, j))
            score += 10;
        last = j;
        i++;
    }
    return i == qn ? 100 + score : -1;
}

static void insert(sw_item_t *out, int *n, int max, const index_t *ix, sw_item_t it)
{
    int p = *n;
    uint32_t len = ix->notes[it.note].path_len;
    while (p > 0 && (out[p - 1].score < it.score ||
                     (out[p - 1].score == it.score && ix->notes[out[p - 1].note].path_len > len)))
        p--;
    if (p >= max)
        return;
    int last = *n < max ? *n : max - 1;
    memmove(out + p + 1, out + p, (size_t)(last - p) * sizeof *out);
    out[p] = it;
    if (*n < max)
        ++*n;
}

int sw_search(index_t *ix, const char *q, size_t qn, const uint32_t *boost, int nboost, sw_item_t *out, int max)
{
    char nq[1024];
    if (qn >= sizeof nq)
        return 0;
    size_t k = utf8_norm(q, qn, nq);
    int n = 0;
    for (uint32_t id = 0; id < ix->nnotes; id++) {
        const note_t *N = &ix->notes[id];
        if (!(N->flags & NOTE_LIVE) || (N->flags & NOTE_ATTACH))
            continue;
        sw_item_t it = {id, -1, -1};
        if (!k) {
            it.score = 0;
            for (int b = 0; b < nboost; b++)
                if (boost[b] == id)
                    it.score = 10000 - b;
        } else {
            const sym_t *ns = &ix->sym[N->name_sym], *ps = &ix->sym[N->path_sym];
            int a = fuzzy_score(nq, k, ix->str + ns->off, ns->len);
            int b = fuzzy_score(nq, k, ix->str + ps->off, ps->len);
            it.score = a >= 0 ? a + 200 : b;
            for (uint32_t al = 0; al < N->naliases; al++) {
                const sym_t *y = &ix->sym[N->aliases[al * 3 + 2]];
                int s = fuzzy_score(nq, k, ix->str + y->off, y->len);
                if (s > it.score) {
                    it.score = s;
                    it.alias = (int)al;
                }
            }
        }
        if (it.score >= 0)
            insert(out, &n, max, ix, it);
    }
    return n;
}
