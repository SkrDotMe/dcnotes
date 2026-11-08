/* md.c - a line-oriented Markdown parser.
 *
 * A practical subset of CommonMark plus the Obsidian extensions.  Every
 * line is parsed on its own from a one-byte block state.  The output is one
 * attribute per source byte, which the view turns into display text, and a
 * list of events (links, tags, headings) for the index.
 *
 * The parser takes text from anywhere, so its running time must not depend
 * on how the text is crafted.  Each scan that can fail either stops at the
 * next opening character or uses a cached "next closer" position, and the
 * delimiter stack has a fixed size. */
#include "md.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define NONE         ((size_t)-1)
#define MAX_WIKI     1000u
#define MAX_DELIMS   128
#define MAX_BACKTICK 32

typedef struct {
    size_t pos, len;
    char   ch;
    int    can_open, can_close;
} delim_t;

typedef struct {
    const char *s;
    size_t      n, limit;
    md_line_t  *m;
    size_t      next_wiki_close, next_rb;
    size_t      link_rb, link_end; /* inside [text](...): jump from rb to end */
    uint8_t     no_close[MAX_BACKTICK + 1];
    delim_t     d[MAX_DELIMS];
    int         nd, table;
    size_t      cm_close;  /* the %% that ends the comment we are in */
    uint8_t     state;
} ctx_t;

static int is_space(char c) { return c == ' ' || c == '\t'; }

static int is_ascii_punct(unsigned char c)
{
    return (c >= 33 && c <= 47) || (c >= 58 && c <= 64) || (c >= 91 && c <= 96) || (c >= 123 && c <= 126);
}

static int is_alnum(unsigned char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static void or_range(md_line_t *m, size_t a, size_t b, unsigned attr)
{
    for (size_t i = a; i < b; i++)
        m->a[i] |= (uint16_t)attr;
}

static void glyph(md_line_t *m, size_t off, int id)
{
    if (m->ng < MD_MAX_GLYPH) {
        m->g[m->ng].off = (uint32_t)off;
        m->g[m->ng++].id = (uint8_t)id;
    }
}

static md_ev_t *event(md_line_t *m, int kind, size_t off, size_t len)
{
    if (m->nev == m->evcap) {
        size_t nc = m->evcap ? m->evcap * 2 : 16;
        md_ev_t *e = realloc(m->ev, nc * sizeof *e);
        if (!e)
            return NULL; /* the attributes are still right; the event is dropped */
        m->ev = e;
        m->evcap = nc;
    }
    md_ev_t *e = &m->ev[m->nev++];
    memset(e, 0, sizeof *e);
    e->kind = (uint8_t)kind;
    e->off = (uint32_t)off;
    e->len = (uint32_t)len;
    return e;
}

static void event_target(md_line_t *m, int kind, size_t off, size_t len, size_t t, size_t tl)
{
    md_ev_t *e = event(m, kind, off, len);
    if (e) {
        e->target = (uint32_t)t;
        e->target_len = (uint32_t)tl;
    }
}

/* ---- block structure -------------------------------------------------- */

static size_t skip_ws(const char *s, size_t n, size_t i)
{
    while (i < n && is_space(s[i]))
        i++;
    return i;
}

static int only_ws(const char *s, size_t n, size_t i) { return skip_ws(s, n, i) == n; }

static int is_front_mark(const char *s, size_t n)
{
    return n >= 3 && s[0] == '-' && s[1] == '-' && s[2] == '-' && only_ws(s, n, 3);
}

static int fence_open(const char *s, size_t n, uint8_t *state)
{
    size_t i = skip_ws(s, n, 0), r = i;
    if (i >= n || (s[i] != '`' && s[i] != '~'))
        return 0;
    char c = s[i];
    while (r < n && s[r] == c)
        r++;
    if (r - i < 3)
        return 0;
    if (c == '`' && r < n && memchr(s + r, '`', n - r)) /* ```a``` is inline code */
        return 0;
    size_t k = r - i > 63 ? 63 : r - i;
    *state = (uint8_t)((c == '`' ? BS_FENCE : BS_TILDE) | k);
    return 1;
}

static int fence_close(const char *s, size_t n, uint8_t state)
{
    char c = (state & BS_TILDE) ? '~' : '`';
    size_t want = state & 0x3f, i = skip_ws(s, n, 0), r = i;
    while (r < n && s[r] == c)
        r++;
    return r - i >= want && only_ws(s, n, r);
}

static int in_fence(uint8_t state) { return state != BS_UNKNOWN && (state & (BS_FENCE | BS_TILDE)); }

static int is_front_state(uint8_t state)
{
    return state == BS_FRONT || state == BS_FRONT_TAGS || state == BS_FRONT_ALIASES;
}

/* ---- frontmatter ------------------------------------------------------ */

static void front_item(md_line_t *m, const char *s, size_t a, size_t b, int aliases)
{
    while (a < b && is_space(s[a]))
        a++;
    while (b > a && is_space(s[b - 1]))
        b--;
    if (b - a >= 2 && (s[a] == '"' || s[a] == '\'') && s[b - 1] == s[a]) {
        a++;
        b--;
    }
    if (aliases) {
        if (a < b)
            event_target(m, MD_EV_FM_ALIAS, a, b - a, a, b - a);
        return;
    }
    /* one value is one tag: with a space or a comma in it, it is not a tag */
    if (a < b && s[a] == '#')
        a++;
    for (size_t i = a; i < b; i++)
        if (is_space(s[i]) || s[i] == ',')
            return;
    if (a < b)
        event_target(m, MD_EV_FM_TAG, a, b - a, a, b - a);
}

/* [[links]] in the values of properties */
static void front_links(md_line_t *m, const char *s, size_t n)
{
    size_t i = 0;
    while (n - i >= 5) {
        const char *q = memmem(s + i, n - i, "[[", 2);
        if (!q)
            return;
        size_t a = (size_t)(q - s) + 2;
        const char *c = a < n ? memmem(s + a, n - a, "]]", 2) : NULL;
        if (!c)
            return;
        size_t e = (size_t)(c - s), t = a;
        while (t < e && s[t] != '|' && s[t] != '#')
            t++;
        if (t > a)
            event_target(m, MD_EV_WIKI, a - 2, e + 2 - a + 2, a, t - a);
        i = e + 2;
    }
}

static uint8_t front_line(md_line_t *m, const char *s, size_t n, uint8_t state)
{
    size_t i = skip_ws(s, n, 0);
    front_links(m, s, n);
    if (state != BS_FRONT && i + 1 < n && s[i] == '-' && is_space(s[i + 1])) {
        front_item(m, s, i + 2, n, state == BS_FRONT_ALIASES);
        return state;
    }
    if (i)
        return state != BS_FRONT && i == n ? state : BS_FRONT;
    const char *c = n ? memchr(s, ':', n) : NULL;
    if (!c)
        return BS_FRONT;
    size_t kl = (size_t)(c - s);
    int tags = kl == 4 && !strncasecmp(s, "tags", 4);
    int aliases = kl == 7 && !strncasecmp(s, "aliases", 7);
    if (!tags && !aliases)
        return BS_FRONT;
    size_t v = skip_ws(s, n, kl + 1), e = n;
    while (e > v && is_space(s[e - 1]))
        e--;
    if (v == e)
        return tags ? BS_FRONT_TAGS : BS_FRONT_ALIASES;
    if (s[v] == '[' && s[e - 1] == ']') {
        v++;
        e--;
        size_t st = v;
        for (size_t k = v; k <= e; k++)
            if (k == e || s[k] == ',') {
                front_item(m, s, st, k, aliases);
                st = k + 1;
            }
    } else {
        front_item(m, s, v, e, aliases);
    }
    return BS_FRONT;
}

/* ---- inline ----------------------------------------------------------- */

static void conceal(md_line_t *m, size_t a, size_t b) { or_range(m, a, b, MD_MARK | MD_CONCEAL); }

/* `code`; returns the position after it, or NONE */
static size_t code_span(ctx_t *c, size_t i)
{
    const char *s = c->s;
    size_t r = i;
    while (r < c->limit && s[r] == '`')
        r++;
    size_t len = r - i;
    if (len > MAX_BACKTICK || c->no_close[len])
        return NONE;
    size_t p = r;
    while (p < c->limit) {
        const char *q = memchr(s + p, '`', c->limit - p);
        if (!q)
            break;
        size_t a = (size_t)(q - s), b = a;
        while (b < c->limit && s[b] == '`')
            b++;
        if (b - a == len) {
            conceal(c->m, i, r);
            or_range(c->m, r, a, MD_CODE);
            conceal(c->m, a, b);
            return b;
        }
        p = b;
    }
    c->no_close[len] = 1;
    return NONE;
}

static size_t wiki_close(ctx_t *c, size_t from)
{
    if (c->next_wiki_close == NONE)
        return NONE;
    if (c->next_wiki_close >= from && c->next_wiki_close != NONE - 1)
        return c->next_wiki_close;
    const char *q = from + 1 < c->limit ? memmem(c->s + from, c->limit - from, "]]", 2) : NULL;
    c->next_wiki_close = q ? (size_t)(q - c->s) : NONE;
    return c->next_wiki_close;
}

/* [[target#sub|alias]] at i (or ![[...]] with embed); returns the end or NONE */
static size_t wikilink(ctx_t *c, size_t i, int embed)
{
    const char *s = c->s;
    md_line_t *m = c->m;
    size_t open = i + (embed ? 1 : 0), start = open + 2, close = wiki_close(c, start);
    if (close == NONE || close == start || close - start > MAX_WIKI)
        return NONE;
    size_t bar = NONE, hash = NONE, tend;
    for (size_t k = start; k < close; k++) {
        if (s[k] == '[' && s[k + 1] == '[') /* single brackets are part of a name */
            return NONE;
        if (s[k] == '|' && bar == NONE && k > start)
            bar = k;
        if (s[k] == '#' && hash == NONE && bar == NONE)
            hash = k;
    }
    tend = bar != NONE ? bar : close;
    if (bar != NONE && bar > start && s[bar - 1] == '\\') /* \| inside a table */
        tend = bar - 1;
    size_t tg_start = start, tg_end = hash != NONE ? hash : tend;
    while (tg_start < tg_end && is_space(s[tg_start]))
        tg_start++;
    while (tg_end > tg_start && is_space(s[tg_end - 1]))
        tg_end--;
    md_ev_t *e = event(m, embed ? MD_EV_EMBED : MD_EV_WIKI, i, close + 2 - i);
    if (e) {
        e->target = (uint32_t)tg_start;
        e->target_len = (uint32_t)(tg_end - tg_start);
        if (hash != NONE) {
            e->sub = (uint32_t)(hash + 1);
            e->sub_len = (uint32_t)(tend - hash - 1);
        }
        if (bar != NONE) {
            e->text = (uint32_t)(bar + 1);
            e->text_len = (uint32_t)(close - bar - 1);
        }
    }
    if (embed)
        glyph(m, i, GL_EMBED);
    conceal(m, i, start);
    if (bar != NONE && close > bar + 1) {
        conceal(m, start, bar + 1);
        or_range(m, bar + 1, close, MD_LINK);
    } else {
        or_range(m, start, close, MD_LINK);
    }
    conceal(m, close, close + 2);
    return close + 2;
}

static size_t next_rb(ctx_t *c, size_t from)
{
    if (c->next_rb == NONE)
        return NONE;
    if (c->next_rb >= from && c->next_rb != NONE - 1)
        return c->next_rb;
    const char *q = from < c->limit ? memchr(c->s + from, ']', c->limit - from) : NULL;
    c->next_rb = q ? (size_t)(q - c->s) : NONE;
    return c->next_rb;
}

/* [text](dest) at i (or ![text](dest)).  Inline markup goes on inside text:
 * the parser continues after '[' and jumps over "](dest)" at the end. */
static size_t md_link(ctx_t *c, size_t i, int image)
{
    const char *s = c->s;
    md_line_t *m = c->m;
    size_t open = i + (image ? 1 : 0), rb = next_rb(c, open + 1);
    if (rb == NONE || rb + 1 >= c->limit || s[rb + 1] != '(')
        return NONE;
    if (rb > open + 1 && memchr(s + open + 1, '[', rb - open - 1))
        return NONE;
    size_t j = rb + 2, ds, de;
    if (j < c->limit && s[j] == '<') {
        ds = ++j;
        while (j < c->limit && s[j] != '>')
            j++;
        if (j >= c->limit)
            return NONE;
        de = j++;
    } else {
        int depth = 0;
        ds = j;
        for (; j < c->limit; j++) {
            if (is_space(s[j]))
                break;
            if (s[j] == ']' && j + 1 < c->limit && s[j + 1] == '(') /* keeps failed scans disjoint */
                return NONE;
            if (s[j] == '(') {
                depth++;
            } else if (s[j] == ')') {
                if (!depth)
                    break;
                depth--;
            }
        }
        de = j;
    }
    j = skip_ws(s, c->limit, j);
    if (j < c->limit && (s[j] == '"' || s[j] == '\'')) {
        const char *q = memchr(s + j + 1, s[j], c->limit - j - 1);
        if (!q)
            return NONE;
        j = skip_ws(s, c->limit, (size_t)(q - s) + 1);
    }
    if (j >= c->limit || s[j] != ')')
        return NONE;
    size_t end = j + 1;
    md_ev_t *e = event(m, image ? MD_EV_IMAGE : MD_EV_LINK, i, end - i);
    if (e) {
        e->target = (uint32_t)ds;
        e->target_len = (uint32_t)(de - ds);
        e->text = (uint32_t)(open + 1);
        e->text_len = (uint32_t)(rb - open - 1);
    }
    if (image)
        glyph(m, i, GL_EMBED);
    conceal(m, i, open + 1);
    or_range(m, open + 1, rb, MD_LINK);
    conceal(m, rb, end);
    c->link_rb = rb;
    c->link_end = end;
    return open + 1;
}

static size_t bare_url(ctx_t *c, size_t i)
{
    const char *s = c->s;
    size_t left = c->limit - i;
    if (i && is_alnum((unsigned char)s[i - 1]))
        return NONE;
    size_t pl = left >= 8 && !memcmp(s + i, "https://", 8) ? 8 : left >= 7 && !memcmp(s + i, "http://", 7) ? 7 : 0;
    if (!pl)
        return NONE;
    size_t e = i + pl;
    while (e < c->limit && !is_space(s[e]) && s[e] != '<' && s[e] != '>')
        e++;
    while (e > i + pl && strchr(".,;:!?)'\"]*_~", s[e - 1]))
        e--;
    if (e == i + pl)
        return NONE;
    or_range(c->m, i, e, MD_URL);
    event_target(c->m, MD_EV_URL, i, e - i, i, e - i);
    return e;
}

static size_t tag(ctx_t *c, size_t i)
{
    const char *s = c->s;
    if (i && !is_space(s[i - 1]) && s[i - 1] != '[' && s[i - 1] != '%')
        return NONE;
    size_t e = i + 1;
    int letter = 0;
    while (e < c->limit) {
        unsigned char ch = (unsigned char)s[e];
        if (!(is_alnum(ch) || ch >= 0x80 || ch == '_' || ch == '-' || ch == '/'))
            break;
        letter |= !(ch >= '0' && ch <= '9');
        e++;
    }
    while (e > i + 1 && s[e - 1] == '/') /* a trailing slash is not part of it */
        e--;
    if (e == i + 1 || !letter)
        return NONE;
    or_range(c->m, i, e, MD_TAG);
    event_target(c->m, MD_EV_TAG, i, e - i, i + 1, e - i - 1);
    return e;
}

static void add_delim(ctx_t *c, size_t i, size_t len, char ch)
{
    if (c->nd >= MAX_DELIMS)
        return;
    const char *s = c->s;
    /* what is around the run: a line edge counts as white space */
    unsigned char pv = i ? (unsigned char)s[i - 1] : ' ';
    unsigned char nx = i + len < c->limit ? (unsigned char)s[i + len] : ' ';
    int ps = is_space((char)pv), ns = is_space((char)nx);
    int pp = is_ascii_punct(pv), np = is_ascii_punct(nx);
    int left = !ns && (!np || ps || pp), right = !ps && (!pp || ns || np);
    delim_t *d = &c->d[c->nd++];
    d->pos = i;
    d->len = len;
    d->ch = ch;
    if (ch == '_') {
        d->can_open = left && (!right || pp);
        d->can_close = right && (!left || np);
    } else if (ch == '*') {
        d->can_open = left;
        d->can_close = right;
    } else { /* ~~ and == */
        d->can_open = !ns;
        d->can_close = !ps;
    }
}

static void emphasis(ctx_t *c)
{
    md_line_t *m = c->m;
    for (int k = 0; k < c->nd; k++) {
        delim_t *cl = &c->d[k];
        while (cl->len && cl->can_close) {
            int o = k - 1, found = 0;
            for (; o >= 0; o--) {
                delim_t *op = &c->d[o];
                if (!op->len || op->ch != cl->ch || !op->can_open)
                    continue;
                if ((cl->ch == '*' || cl->ch == '_') && (op->can_close || cl->can_open) &&
                    (op->len + cl->len) % 3 == 0 && (op->len % 3 || cl->len % 3))
                    continue;
                found = 1;
                break;
            }
            if (!found)
                break;
            delim_t *op = &c->d[o];
            size_t use = (cl->ch == '*' || cl->ch == '_') ? (op->len >= 2 && cl->len >= 2 ? 2 : 1) : 2;
            size_t a = op->pos + op->len - use, b = cl->pos;
            unsigned attr = cl->ch == '~' ? MD_STRIKE : cl->ch == '=' ? MD_HIGHLIGHT : use == 2 ? MD_BOLD : MD_ITALIC;
            conceal(m, a, a + use);
            conceal(m, b, b + use);
            or_range(m, a + use, b, attr);
            for (int x = o + 1; x < k; x++)
                c->d[x].len = 0; /* delimiters inside are plain text */
            op->len -= use;
            cl->pos += use;
            cl->len -= use;
        }
    }
}

static void inline_parse(ctx_t *c, size_t i)
{
    const char *s = c->s;
    md_line_t *m = c->m;
    while (i < c->limit) {
        if (i == c->link_rb) {
            i = c->link_end;
            c->link_rb = NONE;
            continue;
        }
        char ch = s[i];
        size_t e = NONE;
        switch (ch) {
        case '\\':
            if (i + 1 < c->limit && is_ascii_punct((unsigned char)s[i + 1])) {
                conceal(m, i, i + 1);
                i += 2;
                continue;
            }
            break;
        case '`':
            e = code_span(c, i);
            if (e == NONE) {
                while (i + 1 < c->limit && s[i + 1] == '`')
                    i++;
            }
            break;
        case '%':
            if (i == c->cm_close) {
                c->cm_close = NONE;
                i += 2;
                continue;
            }
            if (i + 1 < c->limit && s[i + 1] == '%') {
                const char *q = i + 2 < c->limit ? memmem(s + i + 2, c->limit - i - 2, "%%", 2) : NULL;
                size_t end = q ? (size_t)(q - s) + 2 : c->limit;
                or_range(m, i, end, MD_COMMENT | MD_CONCEAL);
                if (q)
                    c->cm_close = (size_t)(q - s);
                else
                    c->state = BS_COMMENT;
                i += 2;
                continue;
            }
            break;
        case '<':
            if (c->limit - i >= 4 && !memcmp(s + i, "<!--", 4)) { /* an HTML comment holds nothing */
                const char *q = memmem(s + i + 4, c->limit - i - 4, "-->", 3);
                if (q) {
                    e = (size_t)(q - s) + 3;
                    or_range(m, i, e, MD_COMMENT);
                } else {
                    or_range(m, i, c->limit, MD_COMMENT);
                    c->state = only_ws(s, i, 0) ? BS_HTML : BS_HTML_P;
                    e = c->limit;
                }
            }
            break;
        case '!':
            if (i + 2 < c->limit && s[i + 1] == '[') {
                if (s[i + 2] == '[')
                    e = wikilink(c, i, 1);
                if (e == NONE)
                    e = md_link(c, i, 1);
            }
            break;
        case '[':
            if (i + 1 < c->limit && s[i + 1] == '[')
                e = wikilink(c, i, 0);
            if (e == NONE)
                e = md_link(c, i, 0);
            break;
        case '#':
            e = tag(c, i);
            break;
        case 'h':
            e = bare_url(c, i);
            break;
        case '|':
            if (c->table)
                or_range(m, i, i + 1, MD_MARK);
            break;
        case '*':
        case '_':
        case '~':
        case '=': {
            size_t r = i;
            while (r < c->limit && s[r] == ch)
                r++;
            if (ch == '*' || ch == '_' || r - i == 2)
                add_delim(c, i, r - i, ch);
            i = r;
            continue;
        }
        default:
            break;
        }
        if (e != NONE)
            i = e;
        else
            i++;
    }
    emphasis(c);
}

/* ---- a line ----------------------------------------------------------- */

static int is_rule(const char *s, size_t n, size_t i)
{
    char c = i < n ? s[i] : 0;
    if (c != '-' && c != '*' && c != '_')
        return 0;
    int k = 0;
    for (; i < n; i++) {
        if (s[i] == c)
            k++;
        else if (!is_space(s[i]))
            return 0;
    }
    return k >= 3;
}

static int is_indented(const char *s, size_t n)
{
    int col = 0;
    for (size_t i = 0; i < n && col < 4; i++) {
        if (s[i] == '\t')
            return 1;
        if (s[i] != ' ')
            return 0;
        col++;
    }
    return col >= 4;
}

static int is_list_line(const char *s, size_t n)
{
    size_t in = skip_ws(s, n, 0);
    if (in >= n || (in <= 3 && is_rule(s, n, in)))
        return 0;
    if (in + 1 < n && (s[in] == '-' || s[in] == '*' || s[in] == '+') && s[in + 1] == ' ')
        return 1;
    size_t d = in;
    while (d < n && s[d] >= '0' && s[d] <= '9' && d - in < 9)
        d++;
    return d > in && d + 1 < n && (s[d] == '.' || s[d] == ')') && s[d + 1] == ' ';
}

/* is this line indented code?  Only after a blank line, outside a list */
static int is_icode(const char *s, size_t n, uint8_t state, int first)
{
    return (first || state == BS_BLANK || state == BS_ICODE) && !only_ws(s, n, 0) && is_indented(s, n);
}

/* the next state after a line of ordinary text */
static uint8_t text_next(const char *s, size_t n, uint8_t state)
{
    if (only_ws(s, n, 0))
        return state == BS_LIST ? BS_LIST : BS_BLANK;
    if (is_list_line(s, n) || (state == BS_LIST && is_indented(s, n)))
        return BS_LIST;
    return BS_NORMAL;
}

/* a ^block-id at the end of the line: returns where it starts, or n */
static size_t block_id(const char *s, size_t n)
{
    size_t e = n;
    while (e && is_space(s[e - 1]))
        e--;
    size_t p = e;
    while (p && (is_alnum((unsigned char)s[p - 1]) || s[p - 1] == '-'))
        p--;
    if (p == e || !p || s[p - 1] != '^')
        return n;
    p--;
    if (p && !is_space(s[p - 1]))
        return n;
    return p;
}

static void block_line(ctx_t *c, size_t i)
{
    const char *s = c->s;
    size_t n = c->n;
    md_line_t *m = c->m;

    /* block quotes and callouts */
    unsigned quote = 0;
    for (int depth = 0; depth < 8; depth++) {
        size_t j = i;
        while (j < n && s[j] == ' ' && j - i < 3)
            j++;
        if (j >= n || s[j] != '>')
            break;
        glyph(m, j, GL_QUOTE);
        conceal(m, i, j + 1);
        quote = MD_QUOTE;
        i = j + 1;
        if (i < n && s[i] == ' ') {
            conceal(m, i, i + 1); /* the glyph has its own space */
            i++;
        }
    }
    if (quote) {
        or_range(m, i, n, MD_QUOTE);
        if (i + 2 < n && s[i] == '[' && s[i + 1] == '!') {
            const char *q = memchr(s + i, ']', n - i);
            if (q) {
                or_range(m, i, n, MD_CALLOUT);
                or_range(m, i, (size_t)(q - s) + 1, MD_MARK);
                i = (size_t)(q - s) + 1;
            }
        }
    }

    size_t in = skip_ws(s, n, i);
    if (in - i <= 3 && is_rule(s, n, in)) {
        glyph(m, in, GL_RULE);
        or_range(m, in, n, MD_MARK | MD_CONCEAL);
        return;
    }
    if (in - i <= 3 && in < n && s[in] == '#') {
        size_t h = in;
        while (h < n && s[h] == '#')
            h++;
        if (h - in <= 6 && (h == n || is_space(s[h]))) {
            size_t t = skip_ws(s, n, h), e = n;
            m->heading = (int)(h - in);
            conceal(m, in, t);
            or_range(m, t, n, MD_HEADING);
            while (e > t && is_space(s[e - 1]))
                e--;
            md_ev_t *ev = event(m, MD_EV_HEADING, in, n - in);
            if (ev) {
                ev->level = (uint8_t)m->heading;
                ev->target = (uint32_t)t;
                ev->target_len = (uint32_t)(e - t);
            }
            i = t;
            goto text;
        }
    }
    if (in + 1 < n && (s[in] == '-' || s[in] == '*' || s[in] == '+') && s[in + 1] == ' ') {
        size_t b = in + 2;
        if (b + 3 <= n && s[b] == '[' && s[b + 2] == ']' && (b + 3 == n || s[b + 3] == ' ') &&
            (s[b + 1] == ' ' || s[b + 1] == 'x' || s[b + 1] == 'X')) {
            int done = s[b + 1] != ' ';
            glyph(m, in, done ? GL_CHECKED : GL_TODO);
            conceal(m, in, b + 3);
            md_ev_t *ev = event(m, MD_EV_TASK, in, n - in);
            if (ev)
                ev->level = (uint8_t)done;
            if (done)
                or_range(m, b + 3, n, MD_DONE);
            i = b + 3;
        } else {
            glyph(m, in, GL_BULLET);
            conceal(m, in, in + 1);
            i = b;
        }
    } else if (in < n && s[in] >= '0' && s[in] <= '9') {
        size_t d = in;
        while (d < n && s[d] >= '0' && s[d] <= '9' && d - in < 9)
            d++;
        if (d + 1 < n && (s[d] == '.' || s[d] == ')') && s[d + 1] == ' ') {
            or_range(m, in, d + 1, MD_MARK);
            i = d + 2;
        }
    } else if (in < n && s[in] == '|') {
        c->table = 1;
    }

text: {
    size_t id = block_id(s, n);
    if (id < n) {
        size_t p = id + 1, e = n;
        while (e > p && is_space(s[e - 1]))
            e--;
        conceal(m, id, n);
        event_target(m, MD_EV_BLOCKID, id, n - id, p, e - p);
        c->limit = id;
    }
    inline_parse(c, i);
}
}

uint8_t md_parse(const char *s, size_t n, uint8_t state, int first, md_line_t *m)
{
    m->n = 0;
    m->ng = 0;
    m->nev = 0;
    m->heading = 0;
    m->oom = 0;
    if (n + 1 > m->cap) {
        size_t nc = m->cap ? m->cap : 256;
        while (nc < n + 1)
            nc *= 2;
        uint16_t *a = realloc(m->a, nc * sizeof *a);
        if (!a) {
            m->oom = 1;
            return n > MD_MAX_LINE ? state : BS_NORMAL;
        }
        m->a = a;
        m->cap = nc;
    }
    m->n = n;
    if (n)
        memset(m->a, 0, n * sizeof *m->a);

    if (is_front_state(state)) {
        or_range(m, 0, n, MD_COMMENT);
        if (n <= MD_MAX_LINE) {
            if (is_front_mark(s, n))
                return BS_NORMAL;
            return front_line(m, s, n, state);
        }
        return state;
    }
    if (in_fence(state)) {
        or_range(m, 0, n, MD_CODE);
        if (n <= MD_MAX_LINE && fence_close(s, n, state)) {
            or_range(m, 0, n, MD_MARK);
            return BS_NORMAL;
        }
        return state;
    }
    if (n > MD_MAX_LINE) {
        if (state == BS_COMMENT)
            or_range(m, 0, n, MD_COMMENT | MD_CONCEAL);
        return state;
    }

    size_t start = 0, in_comment = 0;
    if (state == BS_HTML || state == BS_HTML_P) {
        if (state == BS_HTML_P && only_ws(s, n, 0))
            return BS_BLANK;
        const char *q = n >= 3 ? memmem(s, n, "-->", 3) : NULL;
        or_range(m, 0, q ? (size_t)(q - s) + 3 : n, MD_COMMENT);
        if (!q)
            return state;
        start = (size_t)(q - s) + 3;
    } else if (state == BS_COMMENT) {
        const char *q = n >= 2 ? memmem(s, n, "%%", 2) : NULL;
        in_comment = q ? (size_t)(q - s) : n;
        or_range(m, 0, q ? in_comment + 2 : n, MD_COMMENT | MD_CONCEAL);
        start = q ? in_comment + 2 : n;
    } else {
        if (first && is_front_mark(s, n)) {
            or_range(m, 0, n, MD_COMMENT);
            return BS_FRONT;
        }
        if (is_icode(s, n, state, first)) {
            or_range(m, 0, n, MD_CODE);
            return BS_ICODE;
        }
        uint8_t fs;
        if (fence_open(s, n, &fs)) {
            or_range(m, 0, n, MD_CODE | MD_MARK);
            return fs;
        }
    }

    ctx_t c;
    c.s = s;
    c.n = n;
    c.limit = n;
    c.m = m;
    c.next_wiki_close = NONE - 1;
    c.next_rb = NONE - 1;
    c.link_rb = NONE;
    c.link_end = 0;
    memset(c.no_close, 0, sizeof c.no_close);
    c.nd = 0;
    c.table = 0;
    c.state = BS_NORMAL;
    c.cm_close = NONE;
    if (state == BS_COMMENT) { /* links in a comment count; the rest of the line goes on */
        c.limit = in_comment;
        inline_parse(&c, 0);
        if (start >= n && in_comment == n)
            return BS_COMMENT;
        c.limit = n;
        c.nd = 0;
        c.next_wiki_close = NONE - 1;
        c.next_rb = NONE - 1;
        memset(c.no_close, 0, sizeof c.no_close);
    }
    if (start)
        inline_parse(&c, start);
    else
        block_line(&c, 0);
    if (c.state != BS_NORMAL || start)
        return c.state;
    return text_next(s, n, state);
}

uint8_t md_next_state(const char *s, size_t n, uint8_t state, int first, md_line_t *m)
{
    if (n > MD_MAX_LINE)
        return state;
    int mark = n >= 2 && ((memchr(s, '%', n) && memmem(s, n, "%%", 2)) || (memchr(s, '<', n) && n >= 4 && memmem(s, n, "<!--", 4)));
    if (state == BS_COMMENT && !mark && !memchr(s, '%', n))
        return BS_COMMENT;
    if (md_state_text(state) || state == BS_ICODE) {
        size_t i = skip_ws(s, n, 0);
        if (!mark && !(first && n >= 3 && s[0] == '-') && (i >= n || (s[i] != '`' && s[i] != '~')))
            return is_icode(s, n, state, first) ? BS_ICODE : text_next(s, n, state);
    }
    return md_parse(s, n, state, first, m);
}

void md_free(md_line_t *m)
{
    free(m->a);
    free(m->ev);
    memset(m, 0, sizeof *m);
}
