/* test.c - dcnotes tests.  Build with -DDN_TEST.
 *
 * What matters most here: a note on disk is never damaged.  A save killed
 * at any stage leaves the complete old or the complete new text, an
 * unedited note is never written, and a foreign change is never silently
 * overwritten. */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "buffer.h"
#include "doc.h"
#include "edit.h"
#include "input.h"
#include "layout.h"
#include "nav.h"
#include "ops.h"
#include "read.h"
#include "guide.h"
#include "cli.h"
#include "index.h"
#include "save.h"
#include "switcher.h"
#include "utf8.h"
#include "util.h"
#include "vault.h"

static int g_fail, g_checks;
static char g_dir[1024];
static const char *g_bin;

#define CHECK(c)                                                    \
    do {                                                            \
        g_checks++;                                                 \
        if (!(c)) {                                                 \
            g_fail++;                                               \
            printf("FAIL %s:%d: %s\n", __func__, __LINE__, #c);     \
        }                                                           \
    } while (0)

static unsigned g_seed = 12345;
static unsigned rnd(unsigned n)
{
    g_seed = g_seed * 1103515245u + 12345u;
    return ((g_seed >> 16) & 0x7fff) % n;
}

static const char *tp(const char *name)
{
    static char b[32][PATH_MAX];
    static int k;
    k = (k + 1) % 32;
    snprintf(b[k], sizeof b[k], "%s/%s", g_dir, name);
    return b[k];
}

static void put_file(const char *p, const char *s, size_t n)
{
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || write_all(fd, s, n) != 0) {
        perror(p);
        exit(2);
    }
    close(fd);
}

static void put_text(const char *p, const char *s) { put_file(p, s, strlen(s)); }

static char *get_file(const char *p, size_t *n)
{
    int fd = open(p, O_RDONLY);
    if (fd < 0)
        return NULL;
    struct stat st;
    fstat(fd, &st);
    char *b = malloc((size_t)st.st_size + 1);
    ssize_t r = read(fd, b, (size_t)st.st_size);
    close(fd);
    *n = r < 0 ? 0 : (size_t)r;
    b[*n] = '\0';
    return b;
}

static int file_is(const char *p, const char *s, size_t n)
{
    size_t m;
    char *b = get_file(p, &m);
    int ok = b && m == n && !memcmp(b, s, n);
    free(b);
    return ok;
}

static int file_is_s(const char *p, const char *s) { return file_is(p, s, strlen(s)); }

/* leftover temporary files in the test directory */
static int tmp_count(void)
{
    char cmd[PATH_MAX + 64];
    snprintf(cmd, sizeof cmd, "ls -A '%s' | grep -c '^.dcnotes-' >/dev/null", g_dir);
    return system(cmd) == 0;
}

/* ---- buffer against a naive model ------------------------------------- */

static char *buf_text(const buf_t *b, size_t *n)
{
    *n = buf_len(b);
    char *t = malloc(*n + 1);
    buf_copy(b, 0, *n, t);
    return t;
}

static void check_lines(const buf_t *b, const char *m, size_t n)
{
    size_t k = 1;
    int ok = b->ls[0] == 0;
    for (size_t i = 0; i < n; i++)
        if (m[i] == '\n') {
            ok = ok && k < b->nl && b->ls[k] == i + 1;
            k++;
        }
    CHECK(ok && k == b->nl);
    for (unsigned t = 0; t < 8 && n; t++) {
        size_t off = rnd((unsigned)n + 1), l = 0;
        for (size_t i = 0; i < off; i++)
            l += m[i] == '\n';
        CHECK(buf_line_of(b, off) == l);
    }
}

static void test_buffer_model(void)
{
    buf_t b;
    memset(&b, 0, sizeof b);
    CHECK(buf_load(&b, "", 0) == 0);
    size_t cap = 1 << 16, n = 0;
    char *m = malloc(cap);
    /* the text after each op, for checking undo */
    char *hist[400];
    size_t hn[400];
    int nh = 0;
    hist[nh] = malloc(1);
    hn[nh++] = 0;
    static const char AL[] = "ab\n\ncd\r\n äö";
    for (int step = 0; step < 399; step++) {
        size_t off = rnd((unsigned)n + 1), nd = rnd(3) ? rnd(8) : 0;
        if (nd > n - off)
            nd = n - off;
        char ins[64];
        size_t ni = rnd(40);
        for (size_t i = 0; i < ni; i++)
            ins[i] = AL[rnd(sizeof AL - 1)];
        if (!nd && !ni)
            ni = 1, ins[0] = 'x';
        CHECK(buf_edit(&b, off, nd, ins, ni, 0, 0, 0) == 0);
        memmove(m + off + ni, m + off + nd, n - off - nd);
        memcpy(m + off, ins, ni);
        n = n - nd + ni;
        size_t tn;
        char *t = buf_text(&b, &tn);
        CHECK(tn == n && !memcmp(t, m, n));
        free(t);
        check_lines(&b, m, n);
        hist[nh] = malloc(n + 1);
        memcpy(hist[nh], m, n);
        hn[nh++] = n;
    }
    /* undo all the way, compare every state; then redo all the way */
    size_t cur;
    for (int i = nh - 2; i >= 0; i--) {
        CHECK(buf_undo(&b, &cur) == 1);
        size_t tn;
        char *t = buf_text(&b, &tn);
        CHECK(tn == hn[i] && !memcmp(t, hist[i], tn));
        check_lines(&b, t, tn);
        free(t);
    }
    CHECK(buf_undo(&b, &cur) == 0);
    for (int i = 1; i < nh; i++) {
        CHECK(buf_redo(&b, &cur) == 1);
        size_t tn;
        char *t = buf_text(&b, &tn);
        CHECK(tn == hn[i] && !memcmp(t, hist[i], tn));
        free(t);
    }
    CHECK(buf_redo(&b, &cur) == 0);
    for (int i = 0; i < nh; i++)
        free(hist[i]);
    free(m);
    buf_free(&b);
}

static void test_buffer_rev(void)
{
    buf_t b;
    memset(&b, 0, sizeof b);
    buf_load(&b, "abc", 3);
    uint64_t r0 = b.rev;
    size_t cur;
    buf_edit(&b, 3, 0, "d", 1, 3, 4, 0);
    uint64_t r1 = b.rev;
    CHECK(r1 != r0);
    buf_undo(&b, &cur);
    CHECK(b.rev == r0 && cur == 3);
    buf_redo(&b, &cur);
    CHECK(b.rev == r1 && cur == 4);
    /* a new edit after undo gets a new identity and drops the redo */
    buf_undo(&b, &cur);
    buf_edit(&b, 3, 0, "e", 1, 3, 4, 0);
    CHECK(b.rev != r1 && b.rev != r0);
    CHECK(buf_redo(&b, &cur) == 0);

    /* typing merges; a pause splits */
    buf_edit(&b, 4, 0, "f", 1, 4, 5, 1);
    buf_edit(&b, 5, 0, "g", 1, 5, 6, 1);
    size_t before = b.nu;
    buf_edit(&b, 6, 0, "h", 1, 6, 7, 1);
    CHECK(b.nu == before);
    b.u[b.nu - 1].t_ns -= 2 * NS_PER_SEC;
    buf_edit(&b, 7, 0, "i", 1, 7, 8, 1);
    CHECK(b.nu == before + 1);

    /* a group is one step */
    size_t len = buf_len(&b);
    buf_group_begin(&b);
    buf_edit(&b, 0, 0, "1", 1, 0, 0, 0);
    buf_edit(&b, 0, 0, "2", 1, 0, 0, 0);
    buf_group_end(&b);
    CHECK(buf_len(&b) == len + 2);
    buf_undo(&b, &cur);
    CHECK(buf_len(&b) == len);
    /* bad ranges are refused */
    CHECK(buf_edit(&b, len + 1, 0, "x", 1, 0, 0, 0) == -1);
    CHECK(buf_edit(&b, 0, len + 1, "", 0, 0, 0, 0) == -1);
    buf_free(&b);
}

/* ---- UTF-8 and layout ------------------------------------------------- */

static void test_cluster(void)
{
    int c, p;
    /* a + combining ring */
    CHECK(utf8_cluster((const unsigned char *)"a\xcc\x8a" "b", 4, &c, &p) == 3 && c == 1 && p);
    /* woman + ZWJ + computer */
    const char *z = "\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x92\xbb";
    CHECK(utf8_cluster((const unsigned char *)z, strlen(z), &c, &p) == strlen(z) && c == 2 && p);
    /* a flag is two regional indicators; three split as 2 + 1 */
    const char *f = "\xf0\x9f\x87\xab\xf0\x9f\x87\xae\xf0\x9f\x87\xab";
    CHECK(utf8_cluster((const unsigned char *)f, 12, &c, &p) == 8 && c == 2);
    /* invalid byte and control are one unprintable cell */
    CHECK(utf8_cluster((const unsigned char *)"\xff" "a", 2, &c, &p) == 1 && c == 1 && !p);
    CHECK(utf8_cluster((const unsigned char *)"\x1b" "a", 2, &c, &p) == 1 && c == 1 && !p);
    /* a bidi override must not reach the terminal */
    CHECK(utf8_cluster((const unsigned char *)"\xe2\x80\xae", 3, &c, &p) == 3 && !p);
    /* endless marks are cut */
    char zalgo[600] = "a";
    for (int i = 0; i < 250; i++)
        memcpy(zalgo + 1 + 2 * i, "\xcc\x8a", 2);
    CHECK(utf8_cluster((const unsigned char *)zalgo, 501, &c, &p) <= 64);
}

static void test_wrap(void)
{
    wrap_t w = {0};
    const char *s = "aaa bbb ccc";
    CHECK(layout_wrap(s, 11, 7, 4, &w) == 0);
    CHECK(w.n == 2 && w.row[1] == 8); /* the blank at the edge hangs */
    CHECK(layout_wrap(s, 11, 6, 4, &w) == 0 && w.n == 3 && w.row[1] == 4 && w.row[2] == 8);
    CHECK(layout_wrap(s, 11, 100, 4, &w) == 0 && w.n == 1);
    /* a long word is cut */
    CHECK(layout_wrap("abcdefghij", 10, 4, 4, &w) == 0 && w.n == 3 && w.row[1] == 4 && w.row[2] == 8);
    /* width 1 and wide characters never loop */
    CHECK(layout_wrap("\xe6\x97\xa5\xe6\x9c\xac", 6, 1, 4, &w) == 0 && w.n == 2);
    /* random text: rows cover the text, rows are on cluster boundaries */
    static const char AL[] = "ab \t\xc3\xa4\xe6\x97\xa5";
    for (int t = 0; t < 400; t++) {
        char b[200];
        size_t n = rnd(sizeof b);
        for (size_t i = 0; i < n; i++)
            b[i] = AL[rnd(sizeof AL - 1)];
        int W = 1 + (int)rnd(30);
        CHECK(layout_wrap(b, n, W, 4, &w) == 0);
        int ok = w.row[0] == 0;
        for (size_t r = 1; r < w.n; r++)
            ok = ok && w.row[r] > w.row[r - 1] && w.row[r] <= n;
        CHECK(ok);
        for (size_t r = 0; r < w.n; r++) {
            size_t e = r + 1 < w.n ? w.row[r + 1] : n;
            while (e > w.row[r] && (b[e - 1] == ' ' || b[e - 1] == '\t'))
                e--; /* hanging blanks do not count */
            int col = layout_col(b, &w, n, r, e, 4);
            /* one overflowing cluster is possible only alone on its row */
            CHECK(col <= W || e - w.row[r] <= 4);
        }
    }
    layout_free(&w);
}

/* ---- editing ---------------------------------------------------------- */

static void ed_setup(ed_t *e, const char *s)
{
    memset(e, 0, sizeof *e);
    e->width = 40;
    e->tab = 4;
    ed_load(e, s, strlen(s));
}

static int ed_is(ed_t *e, const char *s)
{
    size_t n;
    char *t = buf_text(&e->b, &n);
    int ok = n == strlen(s) && !memcmp(t, s, n);
    if (!ok)
        printf("  text is: '%.*s'\n", (int)n, t);
    free(t);
    return ok;
}

static void type_str(ed_t *e, const char *s)
{
    size_t n = strlen(s), i = 0;
    while (i < n) {
        uint32_t cp;
        i += (size_t)utf8_decode((const unsigned char *)s + i, n - i, &cp);
        ed_type(e, cp);
    }
}

static void test_edit(void)
{
    ed_t e;
    /* lists continue, an empty item ends the list */
    ed_setup(&e, "- a");
    ed_doc_end(&e, 0);
    ed_newline(&e);
    CHECK(ed_is(&e, "- a\n- "));
    ed_newline(&e);
    CHECK(ed_is(&e, "- a\n"));
    ed_free(&e);

    ed_setup(&e, "9. x");
    ed_doc_end(&e, 0);
    ed_newline(&e);
    CHECK(ed_is(&e, "9. x\n10. "));
    ed_free(&e);

    ed_setup(&e, "  - [x] done");
    ed_doc_end(&e, 0);
    ed_newline(&e);
    CHECK(ed_is(&e, "  - [x] done\n  - [ ] "));
    ed_free(&e);

    /* tasks */
    ed_setup(&e, "- [ ] a");
    ed_toggle_task(&e);
    CHECK(ed_is(&e, "- [x] a"));
    ed_toggle_task(&e);
    CHECK(ed_is(&e, "- [ ] a"));
    ed_free(&e);
    ed_setup(&e, "- a");
    ed_toggle_task(&e);
    CHECK(ed_is(&e, "- [ ] a"));
    ed_free(&e);
    ed_setup(&e, "a");
    ed_toggle_task(&e);
    CHECK(ed_is(&e, "- [ ] a"));
    ed_free(&e);

    /* CR LF is kept and is one step */
    ed_setup(&e, "ab\r\ncd\r\n");
    ed_doc_end(&e, 0);
    ed_left(&e, 0);
    CHECK(e.cur == 6);
    ed_right(&e, 0);
    CHECK(e.cur == 8);
    ed_backspace(&e);
    CHECK(ed_is(&e, "ab\r\ncd"));
    ed_newline(&e);
    CHECK(ed_is(&e, "ab\r\ncd\r\n"));
    ed_set_cursor(&e, 3, 0); /* between CR and LF */
    CHECK(e.cur == 2);
    ed_delete(&e);
    CHECK(ed_is(&e, "abcd\r\n"));
    ed_free(&e);

    /* clusters: one step, one backspace */
    ed_setup(&e, "a\xcc\x8a" "b\xc3\xa4");
    ed_right(&e, 0);
    CHECK(e.cur == 3);
    ed_doc_end(&e, 0);
    ed_backspace(&e);
    CHECK(ed_is(&e, "a\xcc\x8a" "b"));
    ed_left(&e, 0);
    ed_backspace(&e);
    CHECK(ed_is(&e, "b"));
    ed_free(&e);

    /* invalid bytes are stepped over and survive */
    ed_setup(&e, "\xff\xfe" "a");
    ed_right(&e, 0);
    CHECK(e.cur == 1);
    ed_doc_end(&e, 0);
    type_str(&e, "b");
    CHECK(ed_is(&e, "\xff\xfe" "ab"));
    ed_free(&e);

    /* pairs */
    ed_setup(&e, "");
    type_str(&e, "[[x");
    CHECK(ed_is(&e, "[[x]]"));
    type_str(&e, "]]");
    CHECK(ed_is(&e, "[[x]]") && e.cur == 5);
    ed_free(&e);
    ed_setup(&e, "[]");
    ed_right(&e, 0);
    ed_backspace(&e);
    CHECK(ed_is(&e, ""));
    ed_free(&e);

    /* selection replaced by typing; wrap by a bracket */
    ed_setup(&e, "hello");
    ed_select_all(&e);
    type_str(&e, "x");
    CHECK(ed_is(&e, "x"));
    ed_free(&e);
    ed_setup(&e, "hello");
    ed_select_all(&e);
    type_str(&e, "[");
    CHECK(ed_is(&e, "[hello]"));
    ed_free(&e);

    /* format and unformat */
    ed_setup(&e, "word");
    ed_select_all(&e);
    ed_format(&e, "**");
    CHECK(ed_is(&e, "**word**"));
    ed_format(&e, "**");
    CHECK(ed_is(&e, "word"));
    ed_format(&e, "*");
    CHECK(ed_is(&e, "*word*"));
    ed_undo(&e);
    CHECK(ed_is(&e, "word"));
    ed_free(&e);

    /* indent: several lines, one undo */
    ed_setup(&e, "a\nb\nc");
    ed_select_all(&e);
    ed_tab(&e);
    CHECK(ed_is(&e, "\ta\n\tb\n\tc"));
    ed_outdent(&e);
    CHECK(ed_is(&e, "a\nb\nc"));
    ed_undo(&e);
    ed_undo(&e);
    CHECK(ed_is(&e, "a\nb\nc"));
    ed_free(&e);

    /* read-only refuses everything */
    ed_setup(&e, "x");
    e.readonly = 1;
    type_str(&e, "y");
    ed_backspace(&e);
    ed_newline(&e);
    ed_toggle_task(&e);
    ed_format(&e, "*");
    ed_tab(&e);
    ed_undo(&e);
    CHECK(ed_is(&e, "x") && e.denied);
    ed_free(&e);

    /* vertical motion keeps the column, also through short lines */
    ed_setup(&e, "abcdef\nx\nabcdef");
    ed_set_cursor(&e, 4, 0);
    ed_vertical(&e, 1, 0);
    CHECK(e.cur == 8);
    ed_vertical(&e, 1, 0);
    CHECK(e.cur == 13);
    ed_free(&e);

    /* following: the cursor stays inside the screen, with wrapped lines */
    ed_setup(&e, "");
    for (int i = 0; i < 60; i++)
        type_str(&e, "word word word word word word word word word word "), ed_insert(&e, "\n", 1);
    for (int i = 0; i < 300; i++) {
        ed_vertical(&e, rnd(3) ? 1 : -1, 0);
        ed_follow(&e, 10);
        size_t l, r, tl = e.top, tr = e.top_row;
        int c, k = 0;
        ed_pos(&e, &l, &r, &c);
        while ((tl < l || tr < r) && k < 20) {
            ed_fetch(&e, tl);
            if (tl < l) {
                k += (int)(e.wr.n - tr);
                tl++;
                tr = 0;
            } else {
                k += (int)(r - tr);
                tr = r;
            }
        }
        CHECK(k < 10);
    }
    ed_free(&e);

    /* random commands never break the cursor invariant */
    ed_setup(&e, "start\xc3\xa4\r\nline\n");
    for (int i = 0; i < 4000; i++) {
        switch (rnd(14)) {
        case 0: ed_left(&e, (int)rnd(2)); break;
        case 1: ed_right(&e, (int)rnd(2)); break;
        case 2: ed_vertical(&e, rnd(2) ? 1 : -1, (int)rnd(2)); break;
        case 3: ed_home(&e, 0); break;
        case 4: ed_end(&e, 0); break;
        case 5: ed_backspace(&e); break;
        case 6: ed_delete(&e); break;
        case 7: ed_newline(&e); break;
        case 8: ed_type(&e, "a[]( )\xe4"[rnd(7)] & 0x7f); break;
        case 9: ed_type(&e, 0xe4); break;
        case 10: ed_undo(&e); break;
        case 11: ed_redo(&e); break;
        case 12: ed_tab(&e); break;
        default: ed_word_left(&e, 0); break;
        }
        size_t len = buf_len(&e.b);
        CHECK(e.cur <= len);
        size_t l = buf_line_of(&e.b, e.cur);
        CHECK(e.cur <= buf_line_end(&e.b, l));
        CHECK(!(e.cur < len && (buf_at(&e.b, e.cur) & 0xc0) == 0x80));
    }
    ed_free(&e);
}

/* ---- Markdown --------------------------------------------------------- */

static md_line_t g_ml;
static view_t g_v;

/* the line as live preview shows it */
static const char *shown(const char *s, uint8_t state)
{
    static char out[512];
    md_parse(s, strlen(s), state, 0, &g_ml);
    view_build(s, strlen(s), &g_ml, 1, 4, 0, &g_v);
    snprintf(out, sizeof out, "%.*s", (int)g_v.n, g_v.t);
    return out;
}

#define SHOWN(in, want)                                              \
    do {                                                             \
        const char *got_ = shown(in, BS_NORMAL);                     \
        g_checks++;                                                  \
        if (strcmp(got_, want)) {                                    \
            g_fail++;                                                \
            printf("FAIL line %d: '%s' shows '%s', wanted '%s'\n", __LINE__, in, got_, want); \
        }                                                            \
    } while (0)

static unsigned attr_at(const char *s, const char *needle)
{
    md_parse(s, strlen(s), BS_NORMAL, 0, &g_ml);
    return g_ml.a[strstr(s, needle) - s];
}

static const md_ev_t *ev_of(int kind)
{
    for (size_t i = 0; i < g_ml.nev; i++)
        if (g_ml.ev[i].kind == kind)
            return &g_ml.ev[i];
    return NULL;
}

static int ev_is(const char *s, uint32_t off, uint32_t len, const char *want)
{
    return len == strlen(want) && !memcmp(s + off, want, len);
}

static void test_md_inline(void)
{
    SHOWN("plain text", "plain text");
    SHOWN("**a** b", "a b");
    SHOWN("*a* _b_", "a b");
    SHOWN("***a***", "a");
    SHOWN("~~a~~ ==b==", "a b");
    SHOWN("`c` d", "c d");
    SHOWN("`` a`b ``", " a`b ");
    /* things that are not markup */
    SHOWN("a * b * c", "a * b * c");
    SHOWN("snake_case_word", "snake_case_word");
    SHOWN("2*3*4 ok", "234 ok"); /* CommonMark allows intraword stars */
    SHOWN("a == b", "a == b");
    SHOWN("~one~", "~one~");
    SHOWN("**open", "**open");
    SHOWN("`open", "`open");
    SHOWN("\\*a\\* \\[[x]]", "*a* [[x]]");
    /* links */
    SHOWN("[[note]]", "note");
    SHOWN("[[note|alias]]", "alias");
    SHOWN("[[note#head]]", "note#head");
    SHOWN("[a](b.md)", "a");
    SHOWN("[a](b.md \"title\")", "a");
    SHOWN("[a](<b c.md>)", "a");
    SHOWN("[a](b(c)d)", "a");
    SHOWN("[**b**](x)", "b");
    SHOWN("![[pic.png]]", "\xe2\x96\xb8pic.png");
    SHOWN("![alt](p.png)", "\xe2\x96\xb8" "alt");
    SHOWN("[[]]", "[[]]");
    SHOWN("[[ a ]]", " a ");
    SHOWN("[[a", "[[a");
    SHOWN("[a] b", "[a] b");
    SHOWN("[a](b", "[a](b");
    /* comments and block ids */
    SHOWN("a %%c%% b", "a  b");
    SHOWN("text ^id-1", "text ");
    SHOWN("x^2", "x^2");
    /* code hides everything else */
    SHOWN("`[[x]] **b**`", "[[x]] **b**");
    md_parse("`[[x]] #t`", 10, BS_NORMAL, 0, &g_ml);
    CHECK(g_ml.nev == 0);

    /* attributes */
    CHECK(attr_at("**bold**", "bold") & MD_BOLD);
    CHECK(attr_at("*it*", "it") & MD_ITALIC);
    unsigned bi = attr_at("***a***", "a");
    CHECK((bi & MD_BOLD) && (bi & MD_ITALIC));
    CHECK(attr_at("~~s~~", "s") & MD_STRIKE);
    CHECK(attr_at("==h==", "h") & MD_HIGHLIGHT);
    CHECK(attr_at("`c`", "c") & MD_CODE);
    CHECK(attr_at("[[n]]", "n") & MD_LINK);
    CHECK(attr_at("a #tag", "tag") & MD_TAG);
    CHECK(attr_at("see https://a.fi/b.", "a.fi") & MD_URL);
    CHECK(!(attr_at("see https://a.fi/b.", ".") & 0) );
    CHECK(attr_at("[[n]]", "[[") & MD_CONCEAL);

    /* events */
    const char *s = "x [[a/b#c|d]] y";
    md_parse(s, strlen(s), BS_NORMAL, 0, &g_ml);
    const md_ev_t *e = ev_of(MD_EV_WIKI);
    CHECK(e && ev_is(s, e->target, e->target_len, "a/b"));
    CHECK(e && ev_is(s, e->sub, e->sub_len, "c"));
    CHECK(e && ev_is(s, e->text, e->text_len, "d"));
    CHECK(e && ev_is(s, e->off, e->len, "[[a/b#c|d]]"));
    s = "| [[a\\|b]] |";
    md_parse(s, strlen(s), BS_NORMAL, 0, &g_ml);
    e = ev_of(MD_EV_WIKI);
    CHECK(e && ev_is(s, e->target, e->target_len, "a") && ev_is(s, e->text, e->text_len, "b"));
    s = "![[p.png|100]]";
    md_parse(s, strlen(s), BS_NORMAL, 0, &g_ml);
    e = ev_of(MD_EV_EMBED);
    CHECK(e && ev_is(s, e->target, e->target_len, "p.png"));
    s = "[t](d.md)";
    md_parse(s, strlen(s), BS_NORMAL, 0, &g_ml);
    e = ev_of(MD_EV_LINK);
    CHECK(e && ev_is(s, e->target, e->target_len, "d.md") && ev_is(s, e->text, e->text_len, "t"));
    /* tags */
    s = "a #t/ali-1 #123 b#c #1a #p\xc3\xa4iv\xc3\xa4";
    md_parse(s, strlen(s), BS_NORMAL, 0, &g_ml);
    int tags = 0;
    for (size_t i = 0; i < g_ml.nev; i++)
        tags += g_ml.ev[i].kind == MD_EV_TAG;
    CHECK(tags == 3);
    e = ev_of(MD_EV_TAG);
    CHECK(e && ev_is(s, e->target, e->target_len, "t/ali-1"));
    s = "#trail/ [#in]";
    md_parse(s, strlen(s), BS_NORMAL, 0, &g_ml);
    e = ev_of(MD_EV_TAG);
    CHECK(e && ev_is(s, e->target, e->target_len, "trail"));
    CHECK(g_ml.nev == 2);
    s = "[[ a b ]] [[x]y]] [[|c]] [[#h]]";
    md_parse(s, strlen(s), BS_NORMAL, 0, &g_ml);
    CHECK(g_ml.nev == 4);
    CHECK(ev_is(s, g_ml.ev[0].target, g_ml.ev[0].target_len, "a b"));
    CHECK(ev_is(s, g_ml.ev[1].target, g_ml.ev[1].target_len, "x]y"));
    CHECK(ev_is(s, g_ml.ev[2].target, g_ml.ev[2].target_len, "|c"));
    CHECK(g_ml.ev[3].target_len == 0 && ev_is(s, g_ml.ev[3].sub, g_ml.ev[3].sub_len, "h"));
    s = "para ^abc";
    md_parse(s, strlen(s), BS_NORMAL, 0, &g_ml);
    e = ev_of(MD_EV_BLOCKID);
    CHECK(e && ev_is(s, e->target, e->target_len, "abc"));
}

static void test_md_blocks(void)
{
    SHOWN("# H", "H");
    SHOWN("### H3 **b**", "H3 b");
    SHOWN("#nospace", "#nospace");
    SHOWN("####### seven", "####### seven");
    SHOWN("- a", "\xe2\x80\xa2 a");
    SHOWN("  * a", "  \xe2\x80\xa2 a");
    SHOWN("- [ ] a", "\xe2\x98\x90 a");
    SHOWN("- [x] a", "\xe2\x98\x91 a");
    SHOWN("1. a", "1. a");
    SHOWN("> q", "\xe2\x94\x82 q");
    SHOWN("> > q", "\xe2\x94\x82 \xe2\x94\x82 q");
    SHOWN("> - a", "\xe2\x94\x82 \xe2\x80\xa2 a");
    SHOWN("***", "\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80");
    SHOWN("- - -", "\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80");
    SHOWN("--", "--");
    SHOWN("-a", "-a");

    md_parse("## Otsikko  ", 12, BS_NORMAL, 0, &g_ml);
    CHECK(g_ml.heading == 2);
    const md_ev_t *e = ev_of(MD_EV_HEADING);
    CHECK(e && e->level == 2 && ev_is("## Otsikko  ", e->target, e->target_len, "Otsikko"));
    CHECK(attr_at("- [x] done", "done") & MD_DONE);
    CHECK(attr_at("> [!note] Title", "Title") & MD_CALLOUT);
    CHECK(attr_at("> quote", "quote") & MD_QUOTE);
    CHECK(attr_at("| a | b |", "|") & MD_MARK);

    /* states */
    md_line_t *m = &g_ml;
    CHECK(md_parse("```c", 4, BS_NORMAL, 0, m) == (BS_FENCE | 3));
    CHECK(md_parse("``` a ```", 9, BS_NORMAL, 0, m) == BS_NORMAL);
    CHECK(md_parse("~~~~", 4, BS_NORMAL, 0, m) == (BS_TILDE | 4));
    CHECK(md_parse("``", 2, BS_NORMAL, 0, m) == BS_NORMAL);
    CHECK(md_parse("[[x]]", 5, BS_FENCE | 3, 0, m) == (BS_FENCE | 3));
    CHECK(m->nev == 0 && (m->a[0] & MD_CODE));
    CHECK(md_parse("```", 3, BS_FENCE | 3, 0, m) == BS_NORMAL);
    CHECK(md_parse("``", 2, BS_FENCE | 3, 0, m) == (BS_FENCE | 3));
    CHECK(md_parse("~~~", 3, BS_FENCE | 3, 0, m) == (BS_FENCE | 3));
    CHECK(md_parse("````x", 5, BS_FENCE | 3, 0, m) == (BS_FENCE | 3));
    CHECK(md_parse("```", 3, BS_TILDE | 3, 0, m) == (BS_TILDE | 3));
    CHECK(md_parse("a %% b", 6, BS_NORMAL, 0, m) == BS_COMMENT);
    CHECK(md_parse("a %%b%% c", 9, BS_NORMAL, 0, m) == BS_NORMAL);
    CHECK(md_parse("still", 5, BS_COMMENT, 0, m) == BS_COMMENT);
    CHECK(md_parse("x%% **b**", 9, BS_COMMENT, 0, m) == BS_NORMAL);
    CHECK(m->a[6] & MD_BOLD);
    CHECK(md_parse("`%%`", 4, BS_NORMAL, 0, m) == BS_NORMAL);
    CHECK(md_parse("---", 3, BS_NORMAL, 1, m) == BS_FRONT);
    CHECK(md_parse("---", 3, BS_NORMAL, 0, m) == BS_NORMAL);
    CHECK(md_parse("---", 3, BS_FRONT, 0, m) == BS_NORMAL);

    /* indented code: only after a blank line and outside a list */
    CHECK(md_parse("    [[x]]", 9, BS_BLANK, 0, m) == BS_ICODE && m->nev == 0);
    CHECK(md_parse("    [[x]]", 9, BS_NORMAL, 0, m) == BS_NORMAL && m->nev == 1);
    CHECK(md_parse("    [[x]]", 9, BS_LIST, 0, m) == BS_LIST && m->nev == 1);
    CHECK(md_parse("\t[[x]]", 6, BS_BLANK, 0, m) == BS_ICODE && m->nev == 0);
    CHECK(md_parse("    x", 5, BS_NORMAL, 1, m) == BS_ICODE);
    CHECK(md_parse("- a", 3, BS_NORMAL, 0, m) == BS_LIST);
    CHECK(md_parse("", 0, BS_LIST, 0, m) == BS_LIST);
    CHECK(md_parse("", 0, BS_NORMAL, 0, m) == BS_BLANK);
    CHECK(md_parse("text", 4, BS_LIST, 0, m) == BS_NORMAL);
    /* HTML comments hold nothing; %% comments hide text but links in them count */
    CHECK(md_parse("a <!-- [[x]] --> b", 18, BS_NORMAL, 0, m) == BS_NORMAL && m->nev == 0);
    CHECK(md_parse("<!-- a", 6, BS_NORMAL, 0, m) == BS_HTML);
    CHECK(md_parse("", 0, BS_HTML, 0, m) == BS_HTML);
    CHECK(md_parse("t <!-- a", 8, BS_NORMAL, 0, m) == BS_HTML_P);
    CHECK(md_parse("", 0, BS_HTML_P, 0, m) == BS_BLANK);
    CHECK(md_parse("[[x]] -->", 9, BS_HTML, 0, m) == BS_NORMAL && m->nev == 0);
    CHECK(md_parse("%%[[x]] #t%%", 12, BS_NORMAL, 0, m) == BS_NORMAL && m->nev == 2);
    CHECK(md_parse("[[x]]", 5, BS_COMMENT, 0, m) == BS_COMMENT && m->nev == 1 && (m->a[2] & MD_CONCEAL));

    /* frontmatter */
    const char *s;
#define FM(line, state, wantstate, kind_, n_, first_)                  \
    do {                                                               \
        s = line;                                                      \
        CHECK(md_parse(s, strlen(s), state, 0, m) == (wantstate));     \
        CHECK(m->nev == (n_));                                         \
        if (n_) {                                                      \
            CHECK(m->ev[0].kind == (kind_));                           \
            CHECK(ev_is(s, m->ev[0].target, m->ev[0].target_len, first_)); \
        }                                                              \
    } while (0)
    FM("title: x", BS_FRONT, BS_FRONT, 0, 0, "");
    FM("tags: a", BS_FRONT, BS_FRONT, MD_EV_FM_TAG, 1, "a");
    FM("tags: #x", BS_FRONT, BS_FRONT, MD_EV_FM_TAG, 1, "x");
    FM("Tags: a", BS_FRONT, BS_FRONT, MD_EV_FM_TAG, 1, "a"); /* the key in any case */
    FM("tags: a, b", BS_FRONT, BS_FRONT, 0, 0, "");          /* no longer a form Obsidian reads */
    FM("tags: a b", BS_FRONT, BS_FRONT, 0, 0, "");
    FM("tag: x", BS_FRONT, BS_FRONT, 0, 0, "");
    FM("tags: [a, \"b c\"]", BS_FRONT, BS_FRONT, MD_EV_FM_TAG, 1, "a");
    FM("tags: [a, b]", BS_FRONT, BS_FRONT, MD_EV_FM_TAG, 2, "a");
    FM("up: \"[[Note#x|y]]\"", BS_FRONT, BS_FRONT, MD_EV_WIKI, 1, "Note");
    FM("tags:", BS_FRONT, BS_FRONT_TAGS, 0, 0, "");
    FM("  - t1", BS_FRONT_TAGS, BS_FRONT_TAGS, MD_EV_FM_TAG, 1, "t1");
    FM("- 't2'", BS_FRONT_TAGS, BS_FRONT_TAGS, MD_EV_FM_TAG, 1, "t2");
    FM("aliases: one two", BS_FRONT, BS_FRONT, MD_EV_FM_ALIAS, 1, "one two");
    FM("aliases: [one two, three]", BS_FRONT, BS_FRONT, MD_EV_FM_ALIAS, 2, "one two");
    FM("aliases:", BS_FRONT, BS_FRONT_ALIASES, 0, 0, "");
    FM("  - al", BS_FRONT_ALIASES, BS_FRONT_ALIASES, MD_EV_FM_ALIAS, 1, "al");
    FM("next: 1", BS_FRONT_TAGS, BS_FRONT, 0, 0, "");
#undef FM
}

/* incremental line states against a full recomputation */
static void test_md_states(void)
{
    static const char *const P[] = {"```\n", "~~~\n", "%%", "a\n", "\n", "---\n", "`", "- x\n", "text ", "```c\n"};
    ed_t e;
    memset(&e, 0, sizeof e);
    e.width = 40;
    e.tab = 4;
    ed_load(&e, "---\ntags: a\n---\n", 16);
    md_line_t m = {0};
    for (int step = 0; step < 3000; step++) {
        size_t len = buf_len(&e.b), off = rnd((unsigned)len + 1);
        if (rnd(3) == 0 && len) {
            size_t k = rnd(12);
            if (k > len - off)
                k = len - off;
            buf_edit(&e.b, off, k, "", 0, 0, 0, 0);
        } else if (rnd(8) == 0) {
            size_t c;
            if (rnd(2))
                buf_undo(&e.b, &c);
            else
                buf_redo(&e.b, &c);
        } else {
            const char *t = P[rnd(ARRAY_LEN(P))];
            buf_edit(&e.b, off, 0, t, strlen(t), 0, 0, 0);
        }
        /* several edits may pile up before anyone looks */
        if (rnd(3))
            continue;
        ed_sync_states(&e);
        uint8_t st = BS_NORMAL;
        int ok = e.b.bs[0] == BS_NORMAL;
        for (size_t l = 0; l < e.b.nl; l++) {
            size_t a = buf_line_start(&e.b, l), n = buf_line_end(&e.b, l) - a;
            char *t = malloc(n + 1);
            buf_copy(&e.b, a, n, t);
            ok = ok && e.b.bs[l] == st;
            uint8_t quick = md_next_state(t, n, st, l == 0, &m);
            st = md_parse(t, n, st, l == 0, &m);
            ok = ok && quick == st;
            free(t);
        }
        CHECK(ok);
    }
    md_free(&m);
    ed_free(&e);
}

static void test_preview_view(void)
{
    ed_t e;
    memset(&e, 0, sizeof e);
    e.width = 40;
    e.tab = 4;
    e.preview = 1;
    const char *t = "**a**\n**b**\n[[x|y]] z\n```\n**c**\n```\n";
    ed_load(&e, t, strlen(t));

    /* the cursor's line is raw, the others hidden */
    ed_view(&e, 0);
    CHECK(e.v.n == 5 && !memcmp(e.v.t, "**a**", 5));
    ed_view(&e, 1);
    CHECK(e.v.n == 1 && e.v.t[0] == 'b');
    ed_set_cursor(&e, 6, 0);
    ed_view(&e, 0);
    CHECK(e.v.n == 1 && e.v.t[0] == 'a');
    ed_view(&e, 1);
    CHECK(e.v.n == 5);

    /* a fence: the state comes from the line table */
    ed_view(&e, 4);
    CHECK(e.v.n == 5 && !memcmp(e.v.t, "**c**", 5) && (e.v.a[0] & MD_CODE));

    /* every line touched by the selection is raw */
    ed_set_cursor(&e, 0, 0);
    ed_set_cursor(&e, 14, 1);
    ed_view(&e, 1);
    CHECK(e.v.n == 5);

    /* preview off */
    ed_set_cursor(&e, 0, 0);
    e.preview = 0;
    ed_view(&e, 1);
    CHECK(e.v.n == 5 && (e.v.a[0] & MD_MARK));
    e.preview = 1;

    /* a click on hidden markup: display -> source */
    ed_follow(&e, 10);
    size_t off;
    CHECK(ed_offset_at(&e, 2, 0, 10, &off) == 0);
    CHECK(off == 12 + 4); /* the "y" of [[x|y]] */
    CHECK(ed_offset_at(&e, 2, 100, 10, &off) == 0);
    CHECK(off == 12 + 9); /* end of the line */
    ed_free(&e);

    /* rows follow the display text */
    memset(&e, 0, sizeof e);
    e.width = 10;
    e.tab = 4;
    e.preview = 1;
    t = "x\n[[target-with-a-long-name|short]]\n";
    ed_load(&e, t, strlen(t));
    ed_view(&e, 1);
    CHECK(e.wr.n == 1 && e.v.n == 5);
    ed_set_cursor(&e, 3, 0);
    ed_view(&e, 1);
    CHECK(e.wr.n > 1);
    /* moving onto the line and off it keeps the view sane */
    for (int i = 0; i < 20; i++) {
        ed_vertical(&e, i % 3 ? 1 : -1, 0);
        ed_follow(&e, 2);
    }
    /* lists do not continue inside code */
    ed_free(&e);
    memset(&e, 0, sizeof e);
    e.width = 40;
    e.tab = 4;
    t = "```\n  - a";
    ed_load(&e, t, strlen(t));
    ed_doc_end(&e, 0);
    ed_newline(&e);
    CHECK(ed_is(&e, "```\n  - a\n  "));
    ed_free(&e);
}

/* ---- names and the index ---------------------------------------------- */

static int norm_is(const char *s, const char *want)
{
    char o[256];
    size_t k = utf8_norm(s, strlen(s), o);
    return k <= strlen(s) && k == strlen(want) && !memcmp(o, want, k);
}

static void test_norm(void)
{
    CHECK(norm_is("ABC", "abc"));
    CHECK(norm_is("\xc3\x84\xc3\x96\xc3\x85", "\xc3\xa4\xc3\xb6\xc3\xa5")); /* ÄÖÅ */
    CHECK(norm_is("a\xcc\x88", "\xc3\xa4"));                                /* NFD ä */
    CHECK(norm_is("A\xcc\x88", "\xc3\xa4"));
    CHECK(norm_is("\xd0\x96", "\xd0\xb6"));                                 /* Ж */
    CHECK(norm_is("\xce\xa3\xcf\x82", "\xcf\x83\xcf\x83"));                 /* sigmas */
    CHECK(norm_is("\xc5\xa0", "\xc5\xa1"));                                 /* Š */
    CHECK(norm_is("\xff" "A", "\xff" "a"));                                 /* invalid bytes survive */
    CHECK(norm_is("x\xcc\x88", "x\xcc\x88"));                               /* no such letter */
}

static int find_is(const char *h, const char *q, size_t wa, size_t wb)
{
    size_t a, b;
    return utf8_find(h, strlen(h), 0, q, strlen(q), &a, &b) && a == wa && b == wb;
}

static void test_find(void)
{
    CHECK(find_is("hello World", "world", 6, 11));
    CHECK(find_is("hello World", "WORLD", 6, 11));
    CHECK(find_is("P\xc3\x84IV\xc3\x84", "p\xc3\xa4iv\xc3\xa4", 0, 7));
    CHECK(find_is("x pa\xcc\x88iva", "p\xc3\xa4iv", 2, 8));       /* decomposed text */
    CHECK(find_is("x p\xc3\xa4iva", "pa\xcc\x88iv", 2, 7));       /* decomposed query */
    CHECK(find_is("\xc3\x84x", "\xc3\xa4", 0, 2));
    size_t a, b;
    CHECK(!utf8_find("abc", 3, 0, "d", 1, &a, &b));
    CHECK(!utf8_find("abc", 3, 0, "", 0, &a, &b));
    CHECK(!utf8_find("a\xcc\x88", 3, 0, "a", 1, &a, &b));           /* the a of an \xc3\xa4 is not an a */
    CHECK(utf8_find("aXaX", 4, 1, "a", 1, &a, &b) && a == 2);
    CHECK(utf8_find("\xff" "a", 2, 0, "A", 1, &a, &b) && a == 1);    /* invalid bytes are stepped over */
    /* against a naive search on ASCII */
    for (int t = 0; t < 400; t++) {
        char h[64], q[4];
        size_t hn = rnd(sizeof h), qn = 1 + rnd(3);
        for (size_t i = 0; i < hn; i++)
            h[i] = "abAB"[rnd(4)];
        for (size_t i = 0; i < qn; i++)
            q[i] = "ab"[rnd(2)];
        size_t naive = (size_t)-1;
        for (size_t i = 0; i + qn <= hn && naive == (size_t)-1; i++)
            if (!strncasecmp(h + i, q, qn))
                naive = i;
        int got = utf8_find(h, hn, 0, q, qn, &a, &b);
        CHECK(got == (naive != (size_t)-1) && (!got || a == naive));
    }
}

static void test_templates(void)
{
    sbuf_t o = {0};
    const char *t = "# {{title}} {{ TITLE }} {{unknown}} {{";
    tmpl_expand(t, strlen(t), "Nimi", &o);
    CHECK(o.len && !strcmp(o.p, "# Nimi Nimi {{unknown}} {{"));
    o.len = 0;
    t = "{{date:YYYY}}/{{date:MM}}|{{date}}";
    tmpl_expand(t, strlen(t), "x", &o);
    CHECK(o.len == 4 + 1 + 2 + 1 + 10);
    CHECK(o.p[4] == '/' && o.p[7] == '|' && o.p[12] == '-');
    sb_free(&o);
}

static void test_fuzzy(void)
{
    CHECK(fuzzy_score("abc", 3, "abc", 3) > fuzzy_score("abc", 3, "abcd", 4));
    CHECK(fuzzy_score("abc", 3, "abcd", 4) > fuzzy_score("abc", 3, "x abc", 5));
    CHECK(fuzzy_score("abc", 3, "x abc", 5) > fuzzy_score("abc", 3, "xabc", 4));
    CHECK(fuzzy_score("abc", 3, "xabc", 4) > fuzzy_score("abc", 3, "a-b-c", 5));
    CHECK(fuzzy_score("abc", 3, "acb", 3) == -1);
    CHECK(fuzzy_score("", 0, "a", 1) == 0);
}

static int target_is(const char *src, const char *s, const char *want)
{
    char o[256];
    int k = idx_link_target(src, s, strlen(s), o, sizeof o);
    if (!want)
        return k == -1;
    return k > 0 && (size_t)k == strlen(want) && !memcmp(o, want, (size_t)k);
}

static int res_is(index_t *ix, const char *t, const char *want)
{
    uint32_t id = idx_resolve_text(ix, t, strlen(t), IDX_NONE);
    if (!want)
        return id == IDX_NONE;
    return id != IDX_NONE && !strcmp(idx_path(ix, &ix->notes[id]), want);
}

static void test_index(void)
{
    CHECK(target_is("a/n.md", "b.md", "b.md")); /* a plain path is a name, as in [[b]] */
    CHECK(target_is("a/n.md", "./b.md", "a/b.md"));
    CHECK(target_is("a/n.md", "../b.md", "b.md"));
    CHECK(target_is("a/n.md", "./c/./d.md", "a/c/d.md"));
    CHECK(target_is("n.md", "b%20c.md#x", "b c.md"));
    CHECK(target_is("a/n.md", "/r.md", "/r.md"));
    CHECK(target_is("n.md", "../../etc/passwd", "../../etc/passwd")); /* a name that resolves to nothing */
    CHECK(target_is("a/n.md", "../../x", "../../x"));
    CHECK(target_is("n.md", "https://a.fi", NULL));
    CHECK(target_is("n.md", "mailto:a@b", NULL));
    CHECK(target_is("n.md", "#only", NULL));

    index_t ix;
    idx_init(&ix);
    uint32_t a = idx_add(&ix, "a/Note.md", 0), b = idx_add(&ix, "b/deep/Note.md", 0);
    (void)a;
    (void)b;
    CHECK(res_is(&ix, "Note", "a/Note.md"));           /* the shortest path */
    CHECK(res_is(&ix, "note.md", "a/Note.md"));
    CHECK(res_is(&ix, "deep/Note", "b/deep/Note.md")); /* the tail of a path */
    CHECK(res_is(&ix, "b/deep/Note", "b/deep/Note.md"));
    CHECK(res_is(&ix, "eep/Note", NULL));              /* only whole components */
    CHECK(res_is(&ix, "Missing", NULL));
    uint32_t r = idx_add(&ix, "Note.md", 0);
    CHECK(res_is(&ix, "Note", "Note.md"));             /* a root note is shorter */
    idx_remove(&ix, r);
    CHECK(res_is(&ix, "Note", "a/Note.md"));
    CHECK(idx_find(&ix, "Note.md") == IDX_NONE && idx_find(&ix, "a/Note.md") != IDX_NONE);
    CHECK(idx_find(&ix, "a/note.md") == IDX_NONE); /* an exact path is exact */

    /* the source decides between notes of the same name */
    idx_add(&ix, "p/Same.md", 0);
    idx_add(&ix, "q/Same.md", 0);
    idx_add(&ix, "q/deep/er/Long.md", 0);
    idx_add(&ix, "z/Long.md", 0);
    uint32_t inq = idx_add(&ix, "q/Src.md", 0), inr = idx_add(&ix, "r/Src.md", 0), far = idx_add(&ix, "Far.md", 0);
    uint32_t ff = idx_add(&ix, "h/i/Far.md", 0), inh = idx_add(&ix, "h/i/Src2.md", 0);
    CHECK(!strcmp(idx_path(&ix, &ix.notes[idx_resolve_text(&ix, "Same", 4, inq)]), "q/Same.md"));
    CHECK(!strcmp(idx_path(&ix, &ix.notes[idx_resolve_text(&ix, "Same", 4, inr)]), "p/Same.md"));
    CHECK(!strcmp(idx_path(&ix, &ix.notes[idx_resolve_text(&ix, "Long", 4, inq)]), "q/deep/er/Long.md"));
    CHECK(!strcmp(idx_path(&ix, &ix.notes[idx_resolve_text(&ix, "Long", 4, inr)]), "z/Long.md"));
    CHECK(idx_resolve_text(&ix, "Far", 3, inh) == far); /* an exact path beats the nearest */
    (void)ff;
    size_t sn;
    const char *sm = idx_link_name(&ix, idx_find(&ix, "q/Same.md"), inq, &sn);
    CHECK(sn == 4 && !memcmp(sm, "Same", 4));
    sm = idx_link_name(&ix, idx_find(&ix, "q/Same.md"), inr, &sn);
    CHECK(sn == 6 && !memcmp(sm, "q/Same", 6));
    /* self links */
    uint32_t selfn = idx_add(&ix, "Selfie.md", 0);
    CHECK(idx_index_text(&ix, selfn, "[[#h]] [[ ]]", 12, 1) == 0 && ix.notes[selfn].nlinks == 2);
    CHECK(idx_resolve(&ix, ix.notes[selfn].links[0].target, selfn) == selfn);

    /* Finnish names, in any case, in composed or decomposed form */
    idx_add(&ix, "P\xc3\xa4iv\xc3\xa4.md", 0);
    CHECK(res_is(&ix, "P\xc3\x84IV\xc3\x84", "P\xc3\xa4iv\xc3\xa4.md"));
    CHECK(res_is(&ix, "pa\xcc\x88iva\xcc\x88", "P\xc3\xa4iv\xc3\xa4.md"));

    /* attachments keep their extension */
    idx_add(&ix, "kuva.png", 1);
    CHECK(res_is(&ix, "kuva.png", "kuva.png"));
    CHECK(res_is(&ix, "kuva", NULL));

    /* the shortest name that still reaches a note */
    size_t n;
    const char *nm = idx_link_name(&ix, idx_find(&ix, "a/Note.md"), IDX_NONE, &n);
    CHECK(n == 4 && !memcmp(nm, "Note", 4));
    nm = idx_link_name(&ix, idx_find(&ix, "b/deep/Note.md"), IDX_NONE, &n);
    CHECK(n == 11 && !memcmp(nm, "b/deep/Note", 11));

    /* a link waits for its note: nothing is rewritten */
    uint32_t src = idx_add(&ix, "src.md", 0);
    const char *t = "---\naliases: [Toinen nimi]\ntags: [yl\xc3\xa4]\n---\n[[Later]] #t\n```\n[[NotALink]]\n```\n![[kuva.png]] [x](a/Note.md)\n";
    CHECK(idx_index_text(&ix, src, t, strlen(t), 1) == 0);
    const note_t *N = &ix.notes[src];
    CHECK(N->nlinks == 3 && N->ntags == 2 && N->naliases == 1);
    CHECK(N->links[0].line == 4);
    CHECK(!memcmp(t + N->links[0].off, "[[Later]]", 9) && N->links[0].len == 9);
    CHECK(idx_resolve(&ix, N->links[0].target, src) == IDX_NONE);
    uint32_t later = idx_add(&ix, "Later.md", 0);
    N = &ix.notes[src];
    CHECK(idx_resolve(&ix, N->links[0].target, src) == later);
    idx_remove(&ix, later);
    N = &ix.notes[src];
    CHECK(idx_resolve(&ix, N->links[0].target, src) == IDX_NONE);
    CHECK(idx_resolve(&ix, N->links[1].target, src) == idx_find(&ix, "kuva.png"));
    CHECK(idx_resolve(&ix, N->links[2].target, src) == idx_find(&ix, "a/Note.md"));

    /* aliases are found by the switcher, not by links */
    CHECK(res_is(&ix, "Toinen nimi", NULL));
    sw_item_t it[4];
    CHECK(sw_search(&ix, "toinen", 6, NULL, 0, it, 4) == 1 && it[0].note == src && it[0].alias == 0);

    /* what counts as a change */
    uint32_t g = ix.links_gen;
    CHECK(idx_index_text(&ix, src, t, strlen(t), 1) == 0 && ix.links_gen == g); /* same text */
    const char *t2 = "---\n---\nx [[Later]] [[kuva.png]] [x](a/Note.md)\n";
    CHECK(idx_index_text(&ix, src, t2, strlen(t2), 0) == 0 && ix.links_gen == g); /* same targets */
    CHECK(ix.notes[src].nlinks == 3);
    const char *t3 = "[[Other]]";
    CHECK(idx_index_text(&ix, src, t3, strlen(t3), 0) == 0 && ix.links_gen != g);
    CHECK(idx_index_text(&ix, src, "", 0, 0) == 0 && ix.notes[src].nlinks == 0);

    /* many notes: slots are reused, the table grows */
    char name[32];
    for (int i = 0; i < 3000; i++) {
        snprintf(name, sizeof name, "m/n%d.md", i);
        CHECK(idx_add(&ix, name, 0) != IDX_NONE);
    }
    for (int i = 0; i < 3000; i += 2) {
        snprintf(name, sizeof name, "m/n%d.md", i);
        idx_remove(&ix, idx_find(&ix, name));
    }
    int ok = 1;
    for (int i = 0; i < 3000; i++) {
        snprintf(name, sizeof name, "n%d", i);
        ok = ok && res_is(&ix, name, i % 2 ? (snprintf(name + 16, 16, "m/n%d.md", i), name + 16) : NULL);
    }
    CHECK(ok);
    idx_free(&ix);
}

static void run_scan(vault_t *v)
{
    while (vault_step(v, NS_PER_SEC)) {
    }
}

static void test_vault(void)
{
    char cmd[PATH_MAX * 6];
    char root[PATH_MAX];
    snprintf(root, sizeof root, "%s", tp("vault"));
    snprintf(cmd, sizeof cmd, "mkdir -p '%s/.obsidian' '%s/.trash' '%s/sub/in' && ln -s /etc/passwd '%s/link.md' && ln -s /etc '%s/out'", root, root, root, root, root);
    CHECK(system(cmd) == 0);
#define VP(name) (snprintf(cmd, sizeof cmd, "%s/%s", root, name), cmd)
    put_file(VP("A.md"), "[[B]]", 5);
    put_file(VP("sub/B.md"), "# B\n", 4);
    put_file(VP("sub/in/C.MD"), "x", 1);
    put_file(VP("pic.png"), "\x89PNG", 4);
    put_file(VP(".hidden.md"), "x", 1);
    put_file(VP(".trash/old.md"), "x", 1);
    put_file(VP(".obsidian/app.md"), "x", 1);

    vault_t v;
    CHECK(vault_open(&v, root, 0) == 0);
    run_scan(&v);
    index_t *ix = &v.ix;
    CHECK(ix->ready && ix->live == 4);
    CHECK(idx_find(ix, "A.md") != IDX_NONE && idx_find(ix, "sub/B.md") != IDX_NONE);
    CHECK(idx_find(ix, "sub/in/C.MD") != IDX_NONE);
    CHECK(idx_find(ix, "pic.png") != IDX_NONE && (ix->notes[idx_find(ix, "pic.png")].flags & NOTE_ATTACH));
    CHECK(idx_find(ix, "link.md") == IDX_NONE);
    CHECK(idx_find(ix, ".hidden.md") == IDX_NONE && idx_find(ix, ".trash/old.md") == IDX_NONE);
    uint32_t a = idx_find(ix, "A.md");
    CHECK(ix->notes[a].nlinks == 1 && idx_resolve(ix, ix->notes[a].links[0].target, a) == idx_find(ix, "sub/B.md"));

    /* single changes */
    usleep(20000);
    put_file(VP("A.md"), "[[B]] [[pic.png]]", 17);
    CHECK(vault_update(&v, "A.md") == 1);
    CHECK(ix->notes[a].nlinks == 2);
    CHECK(vault_update(&v, "A.md") == 0); /* nothing new */
    put_file(VP("New.md"), "n", 1);
    CHECK(vault_update(&v, "New.md") == 1 && idx_find(ix, "New.md") != IDX_NONE);
    unlink(VP("New.md"));
    CHECK(vault_update(&v, "New.md") == 1 && idx_find(ix, "New.md") == IDX_NONE);
    CHECK(vault_update(&v, "New.md") == 0);

    /* a rescan notices what happened behind its back */
    put_file(VP("Later.md"), "n", 1);
    unlink(VP("sub/B.md"));
    vault_rescan(&v);
    run_scan(&v);
    CHECK(idx_find(ix, "Later.md") != IDX_NONE && idx_find(ix, "sub/B.md") == IDX_NONE);
    CHECK(idx_resolve(ix, ix->notes[a].links[0].target, a) == IDX_NONE);

    /* paths never leave the root */
    errno = 0;
    CHECK(vault_openat(v.rootfd, "../x", O_RDONLY) < 0);
    CHECK(vault_openat(v.rootfd, "out/passwd", O_RDONLY) < 0);
    CHECK(vault_openat(v.rootfd, "link.md", O_RDONLY) < 0);
    vault_close(&v);
#undef VP
}

static char *vault_path(const char *root, const char *name);

/* ---- renaming and deleting -------------------------------------------- */

static void ops_app(app_t *a, const char *root)
{
    memset(a, 0, sizeof *a);
    a->v = malloc(sizeof *a->v);
    CHECK(vault_open(a->v, root, 0) == 0);
    run_scan(a->v);
    a->cols = 80;
    a->rows = 24;
    a->utf8 = 1;
    a->solo.fd = -1;
    a->comp.dismissed = (size_t)-1;
    a->cfg.text_width = 100;
    a->cfg.tab_width = 4;
}

static void ops_done(app_t *a)
{
    nav_free(a);
    views_free(a);
    panels_free(a);
    vault_close(a->v);
    free(a->v);
}

static void make_vault_dir(char *root, size_t cap, const char *name)
{
    char cmd[PATH_MAX * 3];
    snprintf(root, cap, "%s", tp(name));
    snprintf(cmd, sizeof cmd, "rm -rf '%s' && mkdir -p '%s/sub' '%s/deep/er'", root, root, root);
    CHECK(system(cmd) == 0);
}

#define R(n) vault_path(root, n)

static void test_rename(void)
{
    char root[PATH_MAX];
    make_vault_dir(root, sizeof root, "ren");
    /* what real Obsidian wrote for this same text (tests/compat) */
    put_text(R("Old.md"), "# H\n\n[[Old#H]] [[#H]]\n");
    put_text(R("Older.md"), "x");
    put_text(R("L.md"),
             "[[Old]] [[Old|a]] [[Old#H]] [[Old#H|a]] ![[Old]] [[old]] [[Old.md]]\n"
             "[m](Old.md) [m](Old.md#H) [m](<Old.md>) [m](Old.md \"t\") [m](./Old.md)\n"
             "`[[Old]]`\n\n```\n[[Old]]\n```\n\n    [[Old]]\n\n[[Older]] [[Oldest]]\n");
    put_text(R("Crlf.md"), "[[Old]]\r\nend\r\n");
    put_text(R("Fm.md"), "---\nup: \"[[Old]]\"\n---\nb\n");
    app_t *a = calloc(1, sizeof *a);
    ops_app(a, root);
    sbuf_t failed = {0};
    char err[300], nw[PATH_MAX];
    CHECK(ops_new_path(a, "Old.md", "New/Place/Fresh", 15, nw, sizeof nw) == 0 && !strcmp(nw, "New/Place/Fresh.md"));
    CHECK(ops_new_path(a, "kuva.png", "m/p.png", 7, nw, sizeof nw) == 0 && !strcmp(nw, "m/p.png"));
    static const char *const BAD[] = {"", "/x", "../x", "a/../b", ".hid", "a/.b", "a|b", "a#b", "a[b", "a^b", "a:b", "a\\b", "a//b", "a/"};
    for (size_t i = 0; i < ARRAY_LEN(BAD); i++)
        CHECK(ops_new_path(a, "Old.md", BAD[i], strlen(BAD[i]), nw, sizeof nw) == -1);

    ops_plan_t pl;
    CHECK(ops_plan(a, "Old.md", &pl) == 0);
    CHECK(pl.sources == 4 && pl.links == 1 + 12 + 1 + 1);

    /* a name that is taken: nothing happens */
    CHECK(ops_rename(a, "Old.md", "Older.md", &failed, err, sizeof err) == -1);
    CHECK(file_is_s(R("Old.md"), "# H\n\n[[Old#H]] [[#H]]\n"));

    CHECK(ops_rename(a, "Old.md", "New/Place/Fresh.md", &failed, err, sizeof err) == 0);
    CHECK(!failed.len);
    run_scan(a->v);
    CHECK(access(R("Old.md"), F_OK) != 0);
    CHECK(file_is_s(R("New/Place/Fresh.md"), "# H\n\n[[Fresh#H]] [[#H]]\n"));
    CHECK(file_is_s(R("L.md"),
                    "[[Fresh]] [[Fresh|a]] [[Fresh#H]] [[Fresh#H|a]] ![[Fresh]] [[Fresh]] [[Fresh]]\n"
                    "[m](Fresh.md) [m](Fresh.md#H) [m](<Fresh.md>) [m](Fresh.md \"t\") [m](Fresh.md)\n"
                    "`[[Old]]`\n\n```\n[[Old]]\n```\n\n    [[Old]]\n\n[[Older]] [[Oldest]]\n"));
    CHECK(file_is_s(R("Crlf.md"), "[[Fresh]]\r\nend\r\n"));
    CHECK(file_is_s(R("Fm.md"), "---\nup: \"[[Fresh]]\"\n---\nb\n"));
    index_t *ix = &a->v->ix;
    CHECK(idx_find(ix, "Old.md") == IDX_NONE && idx_find(ix, "New/Place/Fresh.md") != IDX_NONE);
    uint32_t L = idx_find(ix, "L.md");
    CHECK(idx_resolve(ix, ix->notes[L].links[0].target, L) == idx_find(ix, "New/Place/Fresh.md"));

    /* spaces are encoded, balanced parentheses are not */
    put_text(R("S.md"), "b");
    put_text(R("To.md"), "[[S]] [s](S.md) [s](<S.md>)\n");
    vault_rescan(a->v);
    run_scan(a->v);
    CHECK(ops_rename(a, "S.md", "W S (1).md", &failed, err, sizeof err) == 0);
    CHECK(file_is_s(R("To.md"), "[[W S (1)]] [s](W%20S%20(1).md) [s](<W S (1).md>)\n"));

    /* a moved note: its relative links become names */
    put_text(R("M.md"), "[a](./Older.md) [b](deep/er/N.md) [c](./deep/er/N.md)\n");
    put_text(R("deep/er/N.md"), "n");
    vault_rescan(a->v);
    run_scan(a->v);
    CHECK(ops_rename(a, "M.md", "deep/M.md", &failed, err, sizeof err) == 0);
    CHECK(file_is_s(R("deep/M.md"), "[a](Older.md) [b](deep/er/N.md) [c](N.md)\n"));

    /* two notes of the same name: the link must keep leading to the right one */
    put_text(R("deep/Twin.md"), "t");
    put_text(R("sub/Twin2.md"), "t");
    put_text(R("LT.md"), "[[Twin2]]\n");
    vault_rescan(a->v);
    run_scan(a->v);
    CHECK(ops_rename(a, "sub/Twin2.md", "longer/Twin.md", &failed, err, sizeof err) == 0);
    CHECK(file_is_s(R("LT.md"), "[[longer/Twin]]\n"));

    /* an open note: edited as one undo step, follows its file */
    put_text(R("P.md"), "body");
    put_text(R("Q.md"), "[[P]] and [[P]]\n");
    vault_rescan(a->v);
    run_scan(a->v);
    CHECK(nav_open_path(a, R("P.md"), (size_t)-1, 1) == 0);
    doc_t *dp = a->doc;
    ed_doc_end(&dp->ed, 0);
    ed_type(&dp->ed, '!');
    CHECK(nav_open_path(a, R("Q.md"), (size_t)-1, 1) == 0);
    CHECK(file_is_s(R("P.md"), "body!")); /* leaving saved it */
    doc_t *dq = a->doc;
    ed_doc_end(&dq->ed, 0);
    size_t qcur = dq->ed.cur;
    CHECK(ops_rename(a, "P.md", "Q2.md", &failed, err, sizeof err) == 0);
    CHECK(!strcmp(strrchr(dp->path, '/'), "/Q2.md"));
    CHECK(ed_is(&dq->ed, "[[Q2]] and [[Q2]]\n"));
    CHECK(dq->ed.cur == qcur + 2);
    CHECK(file_is_s(R("Q.md"), "[[Q2]] and [[Q2]]\n"));
    CHECK(!doc_dirty(dq) && !doc_dirty(dp));
    ed_undo(&dq->ed);
    CHECK(ed_is(&dq->ed, "[[P]] and [[P]]\n"));
    ed_redo(&dq->ed);
    doc_flush(dq, mono_ns(), 0);
    /* the renamed buffer still saves to the new place */
    ed_type(&dp->ed, '?');
    doc_changed(dp, mono_ns());
    CHECK(doc_flush(dp, mono_ns(), 0) == 0);
    CHECK(file_is_s(R("Q2.md"), "body!?"));
    CHECK(access(R("P.md"), F_OK) != 0);
    nav_free(a);
    a->doc = NULL;

    /* a source that cannot be written: reported, the others done, nothing damaged */
    put_text(R("X.md"), "x");
    put_text(R("Y1.md"), "[[X]]");
    put_text(R("Y2.md"), "[[X]]");
    vault_rescan(a->v);
    run_scan(a->v);
    if (geteuid() != 0) {
        chmod(R("Y1.md"), 0444);
        failed.len = 0;
        CHECK(ops_rename(a, "X.md", "X2.md", &failed, err, sizeof err) == 0);
        CHECK(failed.len && memmem(failed.p, failed.len, "Y1.md", 5));
        CHECK(file_is_s(R("Y1.md"), "[[X]]"));
        CHECK(file_is_s(R("Y2.md"), "[[X2]]"));
        CHECK(access(R("X2.md"), F_OK) == 0);
        chmod(R("Y1.md"), 0644);
    }
    run_scan(a->v);

    /* the save crashes or fails for every source: every file stays whole */
    for (int mode = 0; mode < 2; mode++) {
        put_text(R("Z.md"), "x");
        put_text(R("ZZ.md"), "[[Z]]");
        vault_rescan(a->v);
        run_scan(a->v);
        failed.len = 0;
        if (mode)
            g_save_die_at = ST_WRITE;
        else {
            g_save_fail_at = ST_WRITE;
            g_save_fail_errno = ENOSPC;
        }
        CHECK(ops_rename(a, "Z.md", mode ? "Z_b.md" : "Z_a.md", &failed, err, sizeof err) == 0);
        g_save_die_at = g_save_fail_at = -1;
        CHECK(failed.len);
        CHECK(file_is_s(R("ZZ.md"), "[[Z]]"));
        unlink(R(mode ? "Z_b.md" : "Z_a.md"));
        unlink(R("ZZ.md"));
        vault_rescan(a->v);
        run_scan(a->v);
    }

    /* the trash: nothing is lost, names do not collide */
    put_text(R("sub/T.md"), "one");
    vault_rescan(a->v);
    run_scan(a->v);
    CHECK(ops_delete(a, "sub/T.md", err, sizeof err) == 0);
    CHECK(file_is_s(R(".trash/T.md"), "one"));
    CHECK(idx_find(ix, "sub/T.md") == IDX_NONE);
    put_text(R("T.md"), "two");
    vault_rescan(a->v);
    run_scan(a->v);
    CHECK(ops_delete(a, "T.md", err, sizeof err) == 0);
    CHECK(file_is_s(R(".trash/T 1.md"), "two"));
    CHECK(file_is_s(R(".trash/T.md"), "one"));
    CHECK(ops_delete(a, "Puuttuu.md", err, sizeof err) == -1);

    sb_free(&failed);
    ops_done(a);
    free(a);
}

/* ---- reading mode ------------------------------------------------------ */

static const char *rrow(const app_t *a, size_t k)
{
    static char b[1024];
    const rrow_t *w = &a->read.rows[k];
    snprintf(b, sizeof b, "%.*s", (int)w->n, a->read.t + w->off);
    return b;
}

static void read_open(app_t *a, const char *root, const char *name, int width)
{
    char *p = vault_path(root, name);
    vault_rescan(a->v);
    run_scan(a->v);
    a->read.on = 0;
    CHECK(nav_open_path(a, p, (size_t)-1, 1) == 0);
    a->cols = width;
    app_geometry(a);
    read_toggle(a);
}

static int rows_are(app_t *a, const char *const *want, size_t n)
{
    int ok = a->read.nrows == n;
    for (size_t i = 0; i < n && i < a->read.nrows; i++)
        ok = ok && !strcmp(rrow(a, i), want[i]);
    if (!ok) {
        printf("  rows (%zu, wanted %zu):\n", a->read.nrows, n);
        for (size_t i = 0; i < a->read.nrows; i++)
            printf("    '%s'\n", rrow(a, i));
    }
    return ok;
}

#define ROWS(...)                                                           \
    do {                                                                    \
        static const char *const W_[] = {__VA_ARGS__};                      \
        CHECK(rows_are(a, W_, ARRAY_LEN(W_)));                              \
    } while (0)

#define V_ "\xe2\x94\x82"
#define H_ "\xe2\x94\x80"

static int row_cells(const app_t *a, size_t k)
{
    const rrow_t *w = &a->read.rows[k];
    int col = 0;
    for (size_t i = 0; i < w->n;) {
        int cells, pr;
        i += layout_step(a->read.t + w->off, w->n, i, col, 4, &cells, &pr);
        col += cells;
    }
    return col;
}

static void test_read(void)
{
    char root[PATH_MAX];
    make_vault_dir(root, sizeof root, "rd");
    app_t *a = calloc(1, sizeof *a);
    ops_app(a, root);

    /* what is hidden, what stays */
    put_text(R("A.md"), "---\ntags: [x]\n---\n# Otsikko\n\n**b** [[B]]\n\n```\n[[code]]\n```\n%%pii%%\n");
    put_text(R("B.md"), "# B\n");
    read_open(a, root, "A.md", 40);
    ROWS("Otsikko", "", "b B", "", "[[code]]");
    CHECK(a->read.rows[0].heading == 1);
    CHECK(a->read.nlinks == 1);
    /* following a link keeps reading */
    CHECK(read_key(a, '\t') == 1 && a->read.sel == 0);
    CHECK(read_key(a, KEY_ENTER) == 1);
    CHECK(strstr(a->doc->path, "B.md") && a->read.on);
    read_sync(a);
    ROWS("B");
    nav_back(a);
    read_sync(a);
    CHECK(strstr(a->doc->path, "A.md"));

    /* a table lines up */
    put_text(R("T.md"), "| a | bb |\n|---|:-:|\n| ccc | d |\n| x |\n\nsen j\xc3\xa4lkeen\n");
    read_open(a, root, "T.md", 40);
    ROWS("\xe2\x94\x8c" H_ H_ H_ H_ H_ "\xe2\x94\xac" H_ H_ H_ H_ "\xe2\x94\x90",
         V_ " a   " V_ " bb " V_,
         "\xe2\x94\x9c" H_ H_ H_ H_ H_ "\xe2\x94\xbc" H_ H_ H_ H_ "\xe2\x94\xa4",
         V_ " ccc " V_ " d  " V_,
         V_ " x   " V_ "    " V_,
         "\xe2\x94\x94" H_ H_ H_ H_ H_ "\xe2\x94\xb4" H_ H_ H_ H_ "\xe2\x94\x98",
         "", "sen j\xc3\xa4lkeen");
    CHECK(a->read.at[a->read.rows[1].off + strlen(V_) + 1] & MD_BOLD); /* the header */

    put_text(R("R.md"), "| a |\n|--:|\n| bbb |\n");
    read_open(a, root, "R.md", 40);
    CHECK(!strcmp(rrow(a, 1), V_ "   a " V_));

    /* formatting and links work inside cells; wide letters take two columns */
    put_text(R("W.md"), "| \xe6\x97\xa5\xe6\x9c\xac | **b** |\n|---|---|\n| x | [[B]] |\n");
    read_open(a, root, "W.md", 40);
    CHECK(!strcmp(rrow(a, 1), V_ " \xe6\x97\xa5\xe6\x9c\xac " V_ " b " V_));
    CHECK(!strcmp(rrow(a, 3), V_ " x    " V_ " B " V_));
    CHECK(a->read.nlinks == 1 && a->read.links[0].row == 3);
    const char *lt = a->read.t + a->read.links[0].a;
    CHECK(*lt == 'B' && a->read.links[0].b == a->read.links[0].a + 1);
    CHECK(row_cells(a, 1) == row_cells(a, 3));

    /* too wide: it is cut to fit, and still lines up */
    put_text(R("N.md"), "| aaaaaaaaaaaaaaaaaaaaaaaa | bbbbbbbbbbbbbbbbbb |\n|---|---|\n| c | d |\n");
    read_open(a, root, "N.md", 20);
    for (size_t i = 0; i < a->read.nrows; i++)
        CHECK(row_cells(a, i) == 20);
    CHECK(strstr(rrow(a, 1), "\xe2\x80\xa6"));

    /* not tables */
    put_text(R("No.md"), "a | b\nc | d\n\n```\n| a |\n|---|\n```\n");
    read_open(a, root, "No.md", 40);
    ROWS("a | b", "c | d", "", "| a |", "|---|");
    /* a | in code or escaped is no border */
    put_text(R("P.md"), "| `a|b` | c\\|d |\n|---|---|\n");
    read_open(a, root, "P.md", 40);
    CHECK(strstr(rrow(a, 1), "a|b") && strstr(rrow(a, 1), "c|d"));

    /* embeds */
    put_text(R("Sis.md"), "# S\nsis\xc3\xa4lt\xc3\xb6\n");
    put_text(R("E.md"), "alku\n![[Sis]]\nloppu\n");
    read_open(a, root, "E.md", 40);
    ROWS("alku", V_ " Sis", V_ " S", V_ " sis\xc3\xa4lt\xc3\xb6", "loppu");
    CHECK(a->read.rows[3].line == 1 && a->read.rows[4].line == 2); /* rows know where they came from */

    put_text(R("Sec.md"), "# One\n1\n## Two\n2\n### Three\n3\n# Four\n4 ^b\n");
    put_text(R("E2.md"), "![[Sec#Two]]\n");
    read_open(a, root, "E2.md", 40);
    ROWS(V_ " Sec", V_ " Two", V_ " 2", V_ " Three", V_ " 3");
    put_text(R("E3.md"), "![[Sec#^b]]\n");
    read_open(a, root, "E3.md", 40);
    ROWS(V_ " Sec", V_ " 4 ");

    /* in the middle of text, and missing: a mark, not an embed */
    put_text(R("E4.md"), "x ![[Sis]]\n![[Ei]]\n![[Sec#Ei]]\n");
    read_open(a, root, "E4.md", 40);
    ROWS("x \xe2\x96\xb8Sis", "\xe2\x96\xb8" "Ei", "\xe2\x96\xb8Sec#Ei");

    /* a cycle and a deep chain both end */
    put_text(R("C1.md"), "c1\n![[C2]]\n");
    put_text(R("C2.md"), "c2\n![[C1]]\n");
    read_open(a, root, "C1.md", 40);
    ROWS("c1", V_ " C2", V_ " c2", V_ " \xe2\x96\xb8" "C1");
    put_text(R("Self.md"), "![[Self]]\n");
    read_open(a, root, "Self.md", 40);
    ROWS("\xe2\x96\xb8Self");
    for (int i = 0; i < 8; i++) {
        char n[16], b[32];
        snprintf(n, sizeof n, "D%d.md", i);
        snprintf(b, sizeof b, "d%d\n![[D%d]]\n", i, i + 1);
        put_text(R(n), b);
    }
    read_open(a, root, "D0.md", 80);
    int bars = 0;
    for (size_t i = 0; i < a->read.nrows; i++) {
        int d = 0;
        for (const char *r = rrow(a, i); !strncmp(r, V_ " ", 4); r += 4)
            d++;
        if (d > bars)
            bars = d;
    }
    CHECK(bars == 4);

    /* what is unsaved is what is read, and an edit shows */
    read_open(a, root, "Sis.md", 40);
    read_toggle(a);
    ed_doc_end(&a->doc->ed, 0);
    ed_type(&a->doc->ed, 'z');
    read_toggle(a);
    CHECK(!strcmp(rrow(a, a->read.nrows - 1), "z"));
    ed_undo(&a->doc->ed);
    read_sync(a);
    CHECK(strcmp(rrow(a, a->read.nrows - 1), "z"));

    /* leaving puts the editor where the reader was */
    {
        sbuf_t o = {0};
        for (int i = 0; i < 100; i++)
            sb_str(&o, "rivi\n");
        put_text(R("Long.md"), o.p);
        sb_free(&o);
    }
    read_open(a, root, "Long.md", 40);
    CHECK(a->read.nrows == 100);
    read_scroll(a, 30);
    CHECK(a->read.top == 30);
    read_scroll(a, 1000);
    CHECK(a->read.top == 100 - (size_t)app_text_rows(a));
    read_scroll(a, -1000);
    read_scroll(a, 30);
    read_toggle(a);
    CHECK(buf_line_of(&a->doc->ed.b, a->doc->ed.cur) == 30);

    /* the guide: tables work, every key it promises exists, and the note comes back */
    read_open(a, root, "Long.md", 60);
    read_scroll(a, 12);
    size_t was_rows = a->read.nrows, was_top = a->read.top;
    uint64_t rev = a->doc->ed.b.rev;
    guide_toggle(a);
    CHECK(a->read.guide && a->read.nrows > 60 && a->read.top == 0);
    CHECK(!strcmp(rrow(a, 0), "dcnotes guide"));
    int tables = 0, cut = 0;
    for (size_t i = 0; i < a->read.nrows; i++) {
        tables += !strncmp(rrow(a, i), "\xe2\x94\x8c", 3);
        cut += strstr(rrow(a, i), "\xe2\x80\xa6") != NULL;
        /* a blank at the end of a wrapped row hangs past the edge, unseen */
        const rrow_t *rw = &a->read.rows[i];
        int hang = rw->n && a->read.t[rw->off + rw->n - 1] == ' ';
        CHECK(row_cells(a, i) - hang <= 60);
    }
    CHECK(tables >= 7);
    CHECK(cut == 0); /* at 60 columns nothing is cut off */
    static const char *const KEYS[] = {"Ctrl-O", "Ctrl-N", "Alt-d", "Ctrl-P", "Alt-h", "F1", "Ctrl-Q", "Alt-p", "Alt-x", "Alt-m", "Alt-i",
                                       "Ctrl-Z", "Ctrl-Y", "Ctrl-A", "Ctrl-C", "Ctrl-X", "Ctrl-V", "Ctrl-W", "Ctrl-S", "Ctrl-]", "Alt-Enter",
                                       "Alt-b", "Alt-t", "Alt-w", "Alt-g", "Alt-o", "Ctrl-F", "Alt-f", "Alt-e", "Alt-r"};
    for (size_t i = 0; i < ARRAY_LEN(KEYS); i++)
        CHECK(strstr(guide_text(), KEYS[i]) != NULL);
    guide_key(a, KEY_END);
    CHECK(a->read.top > 0);
    guide_key(a, 'x'); /* nothing happens */
    CHECK(a->read.guide);
    guide_key(a, KEY_ESC);
    CHECK(!a->read.guide && a->read.on);
    CHECK(a->read.nrows == was_rows && a->read.top == was_top);
    CHECK(a->doc->ed.b.rev == rev);
    /* from the editor it goes back to the editor */
    read_toggle(a);
    guide_toggle(a);
    CHECK(a->read.on && a->read.guide);
    guide_toggle(a);
    CHECK(!a->read.on && !a->read.guide);

    read_free(a);
    ops_done(a);
    free(a);

    /* the configuration file: one line changes, the rest stays */
    const char *cf = tp("cfg");
    char err[200];
    put_text(cf, "# oma\ntheme = nord\ntab-width = 2\n");
    CHECK(cli_config_save(cf, "theme", "mono", err, sizeof err) == 0);
    CHECK(file_is_s(cf, "# oma\ntheme = mono\ntab-width = 2\n"));
    CHECK(cli_config_save(cf, "preview", "off", err, sizeof err) == 0);
    CHECK(file_is_s(cf, "# oma\ntheme = mono\ntab-width = 2\npreview = off\n"));
}

static void test_panes(void)
{
    char root[PATH_MAX];
    make_vault_dir(root, sizeof root, "pa");
    put_text(R("A.md"), "a");
    app_t *a = calloc(1, sizeof *a);
    ops_app(a, root);
    a->cfg.no_config = 1;
    CHECK(nav_open_path(a, R("A.md"), (size_t)-1, 1) == 0);
    panels_t *p = &a->pn;
    p->left_open = 1;

#define GEO(c, l, r, t)                                                       \
    do {                                                                      \
        a->cols = (c);                                                        \
        app_geometry(a);                                                      \
        CHECK(a->lw == (l) && a->rw == (r) && a->tw == (t));                  \
    } while (0)
    /* a small window has no room for the lines */
    a->rows = 7;
    CHECK(!app_divided(a) && app_text_top(a) == 1 && app_text_rows(a) == 5);
    a->rows = 8;
    CHECK(app_divided(a) && app_text_top(a) == 2 && app_text_rows(a) == 4);
    a->rows = 24;
    CHECK(app_text_rows(a) == 20);
    GEO(130, 28, 0, 101);
    GEO(80, 28, 0, 51);
    GEO(60, 0, 0, 60);          /* the text gets a small window */
    p->focus = FOCUS_LEFT;
    GEO(60, 60, 0, 0);          /* until the list is in use */
    p->focus = FOCUS_TEXT;

    /* a panel that does not fit is not forgotten */
    p->right_open = 1;
    GEO(130, 28, 34, 67);
    GEO(100, 28, 0, 71);
    CHECK(p->right_open);
    p->focus = FOCUS_RIGHT;
    GEO(100, 0, 34, 66);
    CHECK(p->left_open);
    p->focus = FOCUS_TEXT;
    GEO(130, 28, 34, 67);

    /* the keys go round the panes that are open */
    panels_cycle(a);
    CHECK(p->focus == FOCUS_LEFT);
    panels_cycle(a);
    CHECK(p->focus == FOCUS_RIGHT);
    panels_cycle(a);
    CHECK(p->focus == FOCUS_TEXT);
    p->right_open = 0;
    panels_cycle(a);
    CHECK(p->focus == FOCUS_LEFT);
    panels_cycle(a);
    CHECK(p->focus == FOCUS_TEXT);
    p->left_open = 0;
    panels_cycle(a);
    CHECK(p->focus == FOCUS_TEXT);

    /* widths stop at their limits, and the text keeps room */
    p->left_open = 1;
    GEO(100, 28, 0, 71);
    for (int i = 0; i < 50; i++)
        panels_resize(a, 2);
    CHECK(a->lw == 59 && a->tw == 40);
    for (int i = 0; i < 50; i++)
        panels_resize(a, -2);
    CHECK(a->lw == 16 && a->tw == 83);
    /* saved widths that no longer fit do not take the text away */
    p->left_w = 500;
    GEO(100, 59, 0, 40);
#undef GEO
    ops_done(a);
    free(a);
}

/* run the program without a terminal; its output is returned */
static char *run_out(const char *args, int *status)
{
    char cmd[PATH_MAX * 3];
    snprintf(cmd, sizeof cmd, "XDG_STATE_HOME='%s' %s --no-config %s 2>&1", tp("state"), g_bin, args);
    FILE *f = popen(cmd, "r");
    sbuf_t o = {0};
    char b[4096];
    size_t n;
    while (f && (n = fread(b, 1, sizeof b, f)) > 0)
        sb_put(&o, b, n);
    int st = f ? pclose(f) : -1;
    *status = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    if (!o.p)
        sb_put(&o, "", 0);
    if (!o.p)
        o.p = calloc(1, 1);
    return o.p;
}

static void test_batch(void)
{
    if (!g_bin)
        return;
    char root[PATH_MAX], args[PATH_MAX * 2];
    make_vault_dir(root, sizeof root, "bat");
    put_text(R("A.md"), "ensin\nhakusana t\xc3\xa4ss\xc3\xa4 [[B]] [[Rikki]] #tagi\n");
    put_text(R("B.md"), "[[A]] #tagi #toinen\n");
    put_text(R("Orpo.md"), "x\n");
    put_text(R("sub/B.md"), "same name\n");
#define ARGS(fmt) (snprintf(args, sizeof args, "--vault '%s' " fmt, root), args)
#define ARGS1(fmt, x) (snprintf(args, sizeof args, "--vault '%s' " fmt, root, x), args)
    int st;
    char *o = run_out(ARGS("search HAKUSANA"), &st);
    CHECK(st == 0 && strstr(o, "A.md:2: hakusana"));
    free(o);
    o = run_out(ARGS("--json search hakusana"), &st);
    CHECK(st == 0 && strstr(o, "[{\"path\":\"A.md\",\"line\":2,\"text\":\"hakusana"));
    free(o);
    o = run_out(ARGS("backlinks B"), &st);
    CHECK(st == 0 && !strcmp(o, "A.md:2\n"));
    free(o);
    o = run_out(ARGS("backlinks Olematon"), &st);
    CHECK(st == 2);
    free(o);
    o = run_out(ARGS("tags"), &st);
    CHECK(st == 0 && strstr(o, "#tagi\t2\n") && strstr(o, "#toinen\t1\n"));
    free(o);
    o = run_out(ARGS("--json tags"), &st);
    CHECK(st == 0 && strstr(o, "{\"tag\":\"tagi\",\"count\":2}"));
    free(o);
    o = run_out(ARGS("orphans"), &st);
    CHECK(st == 0 && strstr(o, "Orpo.md\n") && !strstr(o, "A.md"));
    free(o);
    o = run_out(ARGS("broken"), &st);
    CHECK(st == 0 && strstr(o, "A.md:2: Rikki\n"));
    free(o);
    o = run_out(ARGS("graph --dot"), &st);
    CHECK(st == 0 && strstr(o, "digraph") && strstr(o, "\"A.md\" -> \"B.md\";"));
    free(o);
    o = run_out(ARGS("check"), &st);
    CHECK(st == 1 && strstr(o, "Rikki") && strstr(o, "same name:"));
    free(o);

    o = run_out(ARGS("new sub/Uusi"), &st);
    CHECK(st == 0 && !strcmp(o, "sub/Uusi.md\n") && file_is(R("sub/Uusi.md"), "", 0));
    free(o);
    o = run_out(ARGS("new sub/Uusi"), &st); /* never over an existing note */
    CHECK(st == 1);
    free(o);
    o = run_out(ARGS("new ../pako"), &st);
    CHECK(st == 2 && access(R("../pako.md"), F_OK) != 0);
    free(o);
    o = run_out(ARGS("daily"), &st);
    CHECK(st == 0 && strstr(o, ".md\n"));
    o[strlen(o) - 1] = '\0';
    CHECK(access(R(o), F_OK) == 0);
    free(o);
    o = run_out(ARGS("rename Orpo Renamed"), &st);
    CHECK(st == 0 && !strcmp(o, "Renamed.md\n") && access(R("Renamed.md"), F_OK) == 0);
    free(o);
    o = run_out(ARGS("search"), &st);
    CHECK(st == 2);
    free(o);

    /* a hostile name cannot reach the terminal, or break JSON */
    put_text(R("h\x1b]0;X\x07.md"), "hakusana\n");
    o = run_out(ARGS("search hakusana"), &st);
    CHECK(st == 0 && !strchr(o, 0x1b) && !strchr(o, 0x07));
    free(o);
    o = run_out(ARGS("--json search hakusana"), &st);
    CHECK(st == 0 && !strchr(o, 0x1b) && strstr(o, "\\u001b"));
    free(o);

    /* a file named like a command is a file */
    char cmd[PATH_MAX * 2];
    snprintf(cmd, sizeof cmd, "cd '%s' && touch tags && XDG_STATE_HOME='%s' %s --no-config tags </dev/null 2>&1 | grep -q 'a terminal is required'", root, tp("state"), g_bin);
    CHECK(system(cmd) == 0);
#undef ARGS
#undef ARGS1
}

/* ---- saving ----------------------------------------------------------- */

static void buf_of(buf_t *b, const char *s, size_t n)
{
    memset(b, 0, sizeof *b);
    buf_load(b, s, n);
}

static void id_of(const char *p, fid_t *f)
{
    size_t n;
    save_stat(p, f);
    if (f->exists) {
        char *t = get_file(p, &n);
        f->hash = save_hash(SAVE_HASH_INIT, t, n);
        free(t);
    }
}

static save_res_t run_save(const buf_t *b, const char *p, const fid_t *ex, int flags, const char *root)
{
    save_job_t j;
    save_res_t r;
    memset(&r, 0, sizeof r);
    if (save_start(&j, b, p, ex, flags, root, 0) != 0) {
        r.status = -1;
        return r;
    }
    save_wait(&j, &r);
    return r;
}

static void test_save_basic(void)
{
    const char *p = tp("a.md");
    buf_t b;
    fid_t f;
    put_file(p, "old", 3);
    chmod(p, 0640);
    id_of(p, &f);
    buf_of(&b, "new text", 8);
    save_res_t r = run_save(&b, p, &f, 0, "");
    CHECK(r.status == SAVE_OK && !r.in_place);
    CHECK(file_is_s(p, "new text"));
    struct stat st;
    stat(p, &st);
    CHECK((st.st_mode & 07777) == 0640);
    fid_t now;
    save_stat(p, &now);
    CHECK(fid_same(&r.fid, &now));
    CHECK(!tmp_count());
    buf_free(&b);
    unlink(p);

    /* extended attributes follow, if the file system has them */
    p = tp("x.md");
    put_file(p, "a", 1);
    if (setxattr(p, "user.test", "v", 1, 0) == 0) {
        id_of(p, &f);
        buf_of(&b, "b", 1);
        CHECK(run_save(&b, p, &f, 0, "").status == SAVE_OK);
        char v[8] = "";
        CHECK(getxattr(p, "user.test", v, sizeof v) == 1 && v[0] == 'v');
        buf_free(&b);
    }
    unlink(p);

    /* a symbolic link stays a link */
    const char *t = tp("target.md"), *l = tp("link.md");
    put_file(t, "t0", 2);
    symlink("target.md", l);
    id_of(l, &f);
    buf_of(&b, "t1", 2);
    CHECK(run_save(&b, l, &f, 0, "").status == SAVE_OK);
    struct stat ls;
    lstat(l, &ls);
    CHECK(S_ISLNK(ls.st_mode));
    CHECK(file_is_s(t, "t1"));
    buf_free(&b);
    unlink(l);
    unlink(t);

    /* a hard link stays a hard link: written in place, backup first */
    const char *h1 = tp("h1.md"), *h2 = tp("h2.md");
    put_file(h1, "orig", 4);
    link(h1, h2);
    id_of(h1, &f);
    buf_of(&b, "x", 1);
    CHECK(run_save(&b, h1, &f, SAVE_BACKUP, tp("backups")).status == SAVE_OK);
    CHECK(file_is_s(h2, "x"));
    /* without a working backup the in-place write must not happen */
    id_of(h1, &f);
    g_save_fail_at = ST_BACKUP;
    g_save_fail_errno = EIO;
    buf_free(&b);
    buf_of(&b, "y", 1);
    r = run_save(&b, h1, &f, SAVE_BACKUP, tp("backups"));
    g_save_fail_at = -1;
    CHECK(r.status == SAVE_ERROR);
    CHECK(file_is_s(h1, "x"));
    buf_free(&b);
    unlink(h1);
    unlink(h2);

    /* a backup holds the old text */
    p = tp("b.md");
    put_file(p, "before", 6);
    id_of(p, &f);
    buf_of(&b, "after", 5);
    r = run_save(&b, p, &f, SAVE_BACKUP, tp("backups2"));
    CHECK(r.status == SAVE_OK && r.backed_up);
    char cmd[PATH_MAX * 3];
    snprintf(cmd, sizeof cmd, "grep -rq before '%s'", tp("backups2"));
    CHECK(system(cmd) == 0);
    buf_free(&b);
    unlink(p);

    /* new file: never over an existing one */
    p = tp("n.md");
    memset(&f, 0, sizeof f);
    buf_of(&b, "n", 1);
    CHECK(run_save(&b, p, &f, 0, "").status == SAVE_OK);
    CHECK(file_is_s(p, "n"));
    buf_free(&b);
    buf_of(&b, "other", 5);
    CHECK(run_save(&b, p, &f, 0, "").status == SAVE_CONFLICT);
    CHECK(file_is_s(p, "n"));
    buf_free(&b);
    unlink(p);

    /* empty text, and a buffer whose gap is in the middle */
    p = tp("e.md");
    put_file(p, "x", 1);
    id_of(p, &f);
    buf_of(&b, "hello world", 11);
    buf_edit(&b, 5, 0, ",", 1, 0, 0, 0);
    CHECK(run_save(&b, p, &f, 0, "").status == SAVE_OK);
    CHECK(file_is_s(p, "hello, world"));
    id_of(p, &f);
    buf_edit(&b, 0, buf_len(&b), "", 0, 0, 0, 0);
    CHECK(run_save(&b, p, &f, 0, "").status == SAVE_OK);
    CHECK(file_is(p, "", 0));
    buf_free(&b);
    unlink(p);
}

static void test_save_conflict(void)
{
    const char *p = tp("c.md");
    buf_t b;
    fid_t f;
    buf_of(&b, "mine", 4);

    /* a foreign write stops the save */
    put_file(p, "base", 4);
    id_of(p, &f);
    put_file(p, "theirs", 6);
    CHECK(run_save(&b, p, &f, 0, "").status == SAVE_CONFLICT);
    CHECK(file_is_s(p, "theirs"));
    CHECK(!tmp_count());

    /* same length and an explicit force */
    put_file(p, "base", 4);
    id_of(p, &f);
    usleep(20000);
    put_file(p, "BASE", 4);
    CHECK(run_save(&b, p, &f, 0, "").status == SAVE_CONFLICT);
    CHECK(file_is_s(p, "BASE"));
    CHECK(run_save(&b, p, &f, SAVE_FORCE, "").status == SAVE_OK);
    CHECK(file_is_s(p, "mine"));

    /* touched only: same text, no conflict */
    put_file(p, "base", 4);
    id_of(p, &f);
    usleep(20000);
    put_file(p, "base", 4);
    CHECK(run_save(&b, p, &f, 0, "").status == SAVE_OK);
    CHECK(file_is_s(p, "mine"));

    /* the file already holds our text */
    put_file(p, "base", 4);
    id_of(p, &f);
    usleep(20000);
    put_file(p, "mine", 4);
    CHECK(run_save(&b, p, &f, 0, "").status == SAVE_OK);

    /* deleted */
    put_file(p, "base", 4);
    id_of(p, &f);
    unlink(p);
    CHECK(run_save(&b, p, &f, 0, "").status == SAVE_GONE);
    CHECK(access(p, F_OK) != 0);

    /* read-only file: rename could replace it, but must not */
    put_file(p, "ro", 2);
    chmod(p, 0444);
    id_of(p, &f);
    if (access(p, W_OK) != 0) { /* not when the tests run as root */
        CHECK(run_save(&b, p, &f, 0, "").status == SAVE_ERROR);
        CHECK(file_is_s(p, "ro"));
    }
    chmod(p, 0644);
    unlink(p);
    buf_free(&b);
}

static void test_save_chaos(void)
{
    const char *p = tp("k.md");
    size_t n = 1 << 20;
    char *oldt = malloc(n), *newt = malloc(n + 5);
    memset(oldt, 'o', n);
    memset(newt, 'n', n + 5);
    buf_t b;
    buf_of(&b, newt, n + 5);
    fid_t f;
    char kb[PATH_MAX];
    snprintf(kb, sizeof kb, "%s", tp("kb"));

    /* killed at each stage: complete old or complete new, never a mix */
    static const struct {
        int stage, is_new;
    } K[] = {{ST_BACKUP, 0}, {ST_TMP, 0}, {ST_WRITE, 0}, {ST_SYNC, 0}, {ST_PRERENAME, 0}, {ST_RENAME, 1}, {ST_DIRSYNC, 1}};
    for (size_t i = 0; i < ARRAY_LEN(K); i++) {
        put_file(p, oldt, n);
        id_of(p, &f);
        g_save_die_at = K[i].stage;
        save_res_t r = run_save(&b, p, &f, SAVE_BACKUP, kb);
        g_save_die_at = -1;
        CHECK(r.status == SAVE_CRASHED);
        if (K[i].is_new)
            CHECK(file_is(p, newt, n + 5));
        else
            CHECK(file_is(p, oldt, n));
    }

    /* each fault: reported, old text intact, nothing left behind */
    static const struct {
        int stage, err;
    } F[] = {{ST_TMP, ENOSPC}, {ST_TMP, EROFS}, {ST_WRITE, ENOSPC}, {ST_WRITE, EIO}, {ST_SYNC, EIO}, {ST_RENAME, EIO}};
    char cmd[PATH_MAX + 64];
    snprintf(cmd, sizeof cmd, "rm -f '%s'/.dcnotes-*", g_dir);
    (void)!system(cmd);
    for (size_t i = 0; i < ARRAY_LEN(F); i++) {
        put_file(p, oldt, n);
        id_of(p, &f);
        g_save_fail_at = F[i].stage;
        g_save_fail_errno = F[i].err;
        save_res_t r = run_save(&b, p, &f, 0, "");
        g_save_fail_at = -1;
        CHECK(r.status == SAVE_ERROR && r.err == F[i].err && r.stage == F[i].stage);
        CHECK(file_is(p, oldt, n));
        CHECK(!tmp_count());
    }

    /* a real SIGKILL at a random moment */
    int old_seen = 0, new_seen = 0;
    for (int round = 0; round < 150; round++) {
        put_file(p, oldt, n);
        id_of(p, &f);
        save_job_t j;
        save_res_t r;
        CHECK(save_start(&j, &b, p, &f, 0, "", 0) == 0);
        usleep(rnd(4000));
        kill(j.pid, SIGKILL);
        save_wait(&j, &r);
        size_t m;
        char *t = get_file(p, &m);
        int isold = m == n && !memcmp(t, oldt, n), isnew = m == n + 5 && !memcmp(t, newt, n + 5);
        CHECK(isold || isnew);
        old_seen += isold;
        new_seen += isnew;
        free(t);
    }
    printf("  random kill: %d old, %d new\n", old_seen, new_seen);
    (void)!system(cmd);

    /* stale temporary files are swept, fresh ones are left alone */
    const char *st = tp(".dcnotes-1-1.tmp"), *fr = tp(".dcnotes-2-2.tmp"), *oth = tp(".other.tmp");
    put_file(st, "x", 1);
    put_file(fr, "x", 1);
    put_file(oth, "x", 1);
    struct timespec ts[2] = {{1000, 0}, {1000, 0}};
    utimensat(AT_FDCWD, st, ts, 0);
    utimensat(AT_FDCWD, oth, ts, 0);
    save_sweep(g_dir);
    CHECK(access(st, F_OK) != 0);
    CHECK(access(fr, F_OK) == 0);
    CHECK(access(oth, F_OK) == 0);
    unlink(fr);
    unlink(oth);

    buf_free(&b);
    free(oldt);
    free(newt);
    unlink(p);
}

/* ---- the document ----------------------------------------------------- */

static void doc_wait(doc_t *d)
{
    while (d->job_on) {
        struct pollfd p = {d->job.fd, POLLIN, 0};
        poll(&p, 1, 5000);
        doc_job_poll(d, mono_ns());
    }
}

static void doc_setup(doc_t *d, const char *p)
{
    char err[256];
    CHECK(doc_open(d, p, tp("docb"), err, sizeof err) == 0);
    d->ed.width = 40;
    d->ed.tab = 4;
}

/* due at once, then wait for the child */
static void doc_autosave(doc_t *d)
{
    doc_changed(d, mono_ns());
    doc_save_soon(d);
    doc_tick(d, mono_ns());
    doc_wait(d);
}

static void test_doc(void)
{
    const char *p = tp("d.md");
    /* bytes a careless editor would change */
    static const char RAW[] = "a\r\nb\n\xff\xfe\r\n\ttrailing  \n---\nno newline at end";
    size_t RN = sizeof RAW - 1;
    doc_t d;
    put_file(p, RAW, RN);
    struct stat a, c;
    stat(p, &a);
    usleep(20000);

    /* open and close: not written */
    doc_setup(&d, p);
    CHECK(!doc_dirty(&d));
    doc_save_soon(&d);
    doc_tick(&d, mono_ns());
    CHECK(!d.job_on);
    CHECK(doc_flush(&d, mono_ns(), 0) == 0);
    doc_close(&d);
    stat(p, &c);
    CHECK(a.st_ino == c.st_ino && a.st_mtim.tv_nsec == c.st_mtim.tv_nsec && a.st_mtim.tv_sec == c.st_mtim.tv_sec);
    CHECK(file_is(p, RAW, RN));

    /* an edit and its undo: clean again, not written */
    doc_setup(&d, p);
    ed_doc_end(&d.ed, 0);
    ed_type(&d.ed, 'x');
    doc_changed(&d, mono_ns());
    CHECK(doc_dirty(&d) && d.dirty_since);
    ed_undo(&d.ed);
    doc_changed(&d, mono_ns());
    CHECK(!doc_dirty(&d) && !d.dirty_since);
    doc_close(&d);
    stat(p, &c);
    CHECK(a.st_ino == c.st_ino);

    /* an edit changes only its own bytes */
    doc_setup(&d, p);
    ed_doc_end(&d.ed, 0);
    ed_type(&d.ed, '!');
    doc_autosave(&d);
    CHECK(!doc_dirty(&d));
    char *want = malloc(RN + 2);
    memcpy(want, RAW, RN);
    want[RN] = '!';
    CHECK(file_is(p, want, RN + 1));
    free(want);

    /* save timing: not before a second has passed */
    uint64_t t = mono_ns();
    ed_type(&d.ed, 'y');
    doc_changed(&d, t);
    doc_tick(&d, t + NS_PER_SEC / 2);
    CHECK(!d.job_on);
    CHECK(doc_timeout_ms(&d, t + NS_PER_SEC / 2) > 0);
    doc_tick(&d, t + NS_PER_SEC + 1);
    CHECK(d.job_on);
    doc_wait(&d);
    CHECK(!doc_dirty(&d));

    /* an edit made while saving stays dirty and is saved next */
    ed_type(&d.ed, 'z');
    doc_autosave(&d);
    ed_type(&d.ed, '1');
    doc_changed(&d, mono_ns());
    doc_save_soon(&d);
    doc_tick(&d, mono_ns());
    CHECK(d.job_on);
    ed_type(&d.ed, '2');
    doc_wait(&d);
    CHECK(doc_dirty(&d));
    doc_autosave(&d);
    CHECK(!doc_dirty(&d));
    doc_close(&d);

    /* foreign change, clean note: reloads, can be undone */
    put_file(p, "first\nsecond", 12);
    doc_setup(&d, p);
    ed_doc_end(&d.ed, 0);
    usleep(20000);
    put_file(p, "first\nchanged line", 18);
    doc_check(&d, mono_ns());
    CHECK(ed_is(&d.ed, "first\nchanged line"));
    CHECK(!doc_dirty(&d) && !d.conflict);
    CHECK(d.ed.cur == 12); /* same line, same place */
    ed_undo(&d.ed);
    CHECK(ed_is(&d.ed, "first\nsecond"));
    CHECK(doc_dirty(&d));
    doc_close(&d);

    /* foreign change, dirty note: nothing is written */
    put_file(p, "base", 4);
    doc_setup(&d, p);
    ed_doc_end(&d.ed, 0);
    ed_type(&d.ed, 'M');
    usleep(20000);
    put_file(p, "theirs", 6);
    doc_check(&d, mono_ns());
    CHECK(d.conflict == CONFLICT_CHANGED);
    doc_changed(&d, mono_ns());
    doc_save_soon(&d);
    doc_tick(&d, mono_ns());
    CHECK(!d.job_on);
    CHECK(doc_flush(&d, mono_ns(), 0) == -1);
    CHECK(file_is_s(p, "theirs"));

    /* keep mine */
    doc_keep_mine(&d, mono_ns());
    doc_wait(&d);
    CHECK(!d.conflict && !doc_dirty(&d));
    CHECK(file_is_s(p, "baseM"));
    doc_close(&d);

    /* the conflict found only by the save itself; answer: reload */
    put_file(p, "base", 4);
    doc_setup(&d, p);
    ed_doc_end(&d.ed, 0);
    ed_type(&d.ed, 'M');
    usleep(20000);
    put_file(p, "theirs", 6);
    doc_autosave(&d);
    CHECK(d.conflict == CONFLICT_CHANGED);
    CHECK(file_is_s(p, "theirs"));
    doc_reload(&d, mono_ns());
    CHECK(ed_is(&d.ed, "theirs") && !d.conflict && !doc_dirty(&d));
    doc_close(&d);

    /* answer: a copy, and the work goes on there; the original stays */
    put_file(p, "base", 4);
    chmod(p, 0600);
    doc_setup(&d, p);
    ed_doc_end(&d.ed, 0);
    ed_type(&d.ed, 'M');
    usleep(20000);
    put_file(p, "theirs", 6);
    doc_check(&d, mono_ns());
    doc_save_copy(&d, mono_ns());
    doc_wait(&d);
    CHECK(!d.conflict && !doc_dirty(&d));
    CHECK(strstr(d.path, "(conflict ") && strstr(d.path, ").md"));
    CHECK(file_is_s(d.path, "baseM"));
    CHECK(file_is_s(p, "theirs"));
    struct stat cs;
    stat(d.path, &cs);
    CHECK((cs.st_mode & 07777) == 0600);
    /* a second conflict in the same minute gets another name */
    char first[PATH_MAX];
    snprintf(first, sizeof first, "%s", d.path);
    snprintf(d.path, sizeof d.path, "%s", p);
    d.disk.hash = 1;
    d.disk.exists = 1;
    d.conflict = CONFLICT_CHANGED;
    ed_type(&d.ed, 'N');
    doc_save_copy(&d, mono_ns());
    doc_wait(&d);
    CHECK(strcmp(first, d.path) && file_is_s(d.path, "baseMN"));
    unlink(first);
    unlink(d.path);
    doc_close(&d);
    chmod(p, 0644);

    /* deleted: buffer kept, not recreated without asking */
    put_file(p, "base", 4);
    doc_setup(&d, p);
    ed_type(&d.ed, 'M');
    unlink(p);
    doc_check(&d, mono_ns());
    CHECK(d.conflict == CONFLICT_GONE);
    doc_changed(&d, mono_ns());
    doc_save_soon(&d);
    doc_tick(&d, mono_ns());
    CHECK(!d.job_on && access(p, F_OK) != 0);
    /* comes back with the same text: conflict over */
    put_file(p, "base", 4);
    doc_check(&d, mono_ns());
    CHECK(!d.conflict);
    unlink(p);
    doc_check(&d, mono_ns());
    doc_recreate(&d, mono_ns());
    doc_wait(&d);
    CHECK(file_is_s(p, "Mbase"));
    doc_close(&d);
    unlink(p);

    /* failing saves: text kept, retried */
    put_file(p, "base", 4);
    doc_setup(&d, p);
    ed_type(&d.ed, 'M');
    g_save_fail_at = ST_WRITE;
    g_save_fail_errno = ENOSPC;
    doc_autosave(&d);
    CHECK(d.save_err == ENOSPC && doc_dirty(&d));
    CHECK(file_is_s(p, "base"));
    d.note[0] = '\0';
    doc_tick(&d, mono_ns());
    CHECK(!d.job_on); /* not at once */
    CHECK(doc_timeout_ms(&d, mono_ns()) > 1000);
    g_save_fail_at = -1;
    doc_tick(&d, mono_ns() + 6 * NS_PER_SEC);
    doc_wait(&d);
    CHECK(!d.save_err && !doc_dirty(&d));
    CHECK(file_is_s(p, "Mbase"));

    /* a crashed child is a failed save */
    ed_type(&d.ed, 'C');
    g_save_die_at = ST_WRITE;
    doc_autosave(&d);
    g_save_die_at = -1;
    CHECK(d.save_err == -1 && doc_dirty(&d));
    CHECK(file_is_s(p, "Mbase"));
    doc_close(&d);

    /* a new note: no file until the first edit, undo leaves none */
    const char *q = tp("new.md");
    doc_setup(&d, q);
    CHECK(!d.disk.exists);
    doc_save_soon(&d);
    doc_tick(&d, mono_ns());
    CHECK(!d.job_on && access(q, F_OK) != 0);
    ed_type(&d.ed, 'n');
    doc_autosave(&d);
    CHECK(file_is_s(q, "n") && d.disk.exists);
    doc_close(&d);
    unlink(q);

    /* read-only file */
    put_file(p, "ro", 2);
    chmod(p, 0444);
    if (access(p, W_OK) != 0) {
        doc_setup(&d, p);
        CHECK(d.ed.readonly);
        ed_type(&d.ed, 'x');
        CHECK(d.ed.denied && ed_is(&d.ed, "ro"));
        doc_close(&d);
    }
    chmod(p, 0644);
    unlink(p);

    /* not a regular file */
    char err[256];
    CHECK(doc_open(&d, g_dir, "", err, sizeof err) == -1);

    /* the cursor is not left inside a character by a reload */
    put_file(p, "\xc3\xa4\xc3\xa4\xc3\xa4", 6);
    doc_setup(&d, p);
    d.ed.cur = 3 - 1; /* after one ä */
    usleep(20000);
    put_file(p, "ab\xc3\xa4\xc3\xa4", 6);
    doc_check(&d, mono_ns());
    CHECK((buf_at(&d.ed.b, d.ed.cur) & 0xc0) != 0x80);
    doc_close(&d);
    unlink(p);
}

/* ---- the program through a pseudo-terminal ---------------------------- */

typedef struct {
    int    fd;
    pid_t  pid;
    sbuf_t out;
} pty_t;

/* file may be NULL; cwd is the folder to start in, or NULL */
static void pty_start_in(pty_t *t, const char *file, const char *cwd)
{
    memset(t, 0, sizeof *t);
    t->fd = posix_openpt(O_RDWR | O_NOCTTY);
    grantpt(t->fd);
    unlockpt(t->fd);
    struct winsize ws = {24, 80, 0, 0};
    ioctl(t->fd, TIOCSWINSZ, &ws);
    fcntl(t->fd, F_SETFL, O_NONBLOCK);
    t->pid = fork();
    if (t->pid == 0) {
        setsid();
        int s = open(ptsname(t->fd), O_RDWR);
        ioctl(s, TIOCSCTTY, 0);
        dup2(s, 0);
        dup2(s, 1);
        dup2(s, 2);
        close(s);
        close(t->fd);
        setenv("TERM", "xterm-256color", 1);
        setenv("XDG_STATE_HOME", tp("state"), 1);
        setenv("LANG", "C.UTF-8", 1);
        setenv("HOME", tp("home"), 1);
        unsetenv("XDG_DATA_HOME");
        unsetenv("DCNOTES_VAULT");
        if (cwd && chdir(cwd) != 0)
            _exit(126);
        execl(g_bin, g_bin, "--no-config", file, (char *)NULL);
        _exit(127);
    }
}

static void pty_start(pty_t *t, const char *file) { pty_start_in(t, file, NULL); }

static void pty_drain(pty_t *t, int ms)
{
    uint64_t end = mono_ns() + (uint64_t)ms * NS_PER_MS;
    for (;;) {
        char b[8192];
        ssize_t r = read(t->fd, b, sizeof b);
        if (r > 0) {
            sb_put(&t->out, b, (size_t)r);
            continue;
        }
        uint64_t now = mono_ns();
        if (now >= end)
            return;
        struct pollfd p = {t->fd, POLLIN, 0};
        poll(&p, 1, (int)((end - now) / NS_PER_MS) + 1);
        if (r == 0 || (r < 0 && errno != EAGAIN && errno != EINTR))
            usleep(1000);
    }
}

static void pty_keys(pty_t *t, const char *s)
{
    (void)!write(t->fd, s, strlen(s));
    pty_drain(t, 60);
}

/* Esc opens the menu, and another one goes back */
static void pty_back(pty_t *t)
{
    pty_keys(t, "\x1b");
    pty_keys(t, "\x1b");
}

static int pty_seen(pty_t *t, const char *s)
{
    return t->out.p && memmem(t->out.p, t->out.len, s, strlen(s));
}

static int pty_wait(pty_t *t, const char *s, int ms)
{
    for (int i = 0; i < ms / 20; i++) {
        if (pty_seen(t, s))
            return 1;
        pty_drain(t, 20);
    }
    return pty_seen(t, s) != 0;
}

static int pty_end(pty_t *t)
{
    int st = -1;
    for (int i = 0; i < 300; i++) {
        pty_drain(t, 10);
        if (waitpid(t->pid, &st, WNOHANG) == t->pid) {
            close(t->fd);
            sb_free(&t->out);
            return WIFEXITED(st) ? WEXITSTATUS(st) : 100 + WTERMSIG(st);
        }
    }
    kill(t->pid, SIGKILL);
    waitpid(t->pid, &st, 0);
    close(t->fd);
    sb_free(&t->out);
    return -1;
}

#define CTRL_Q "\x11"
#define CTRL_S "\x13"
#define CTRL_Z "\x1a"

static void pty_clear(pty_t *t);

static void test_e2e(void)
{
    if (!g_bin)
        return;
    const char *p = tp("e.md");
    pty_t t;
    static const char RAW[] = "x\r\ny\n\xff tail";
    struct stat a, c;

    /* look and leave: not written, exit status 0 */
    put_file(p, RAW, sizeof RAW - 1);
    stat(p, &a);
    pty_start(&t, p);
    CHECK(pty_wait(&t, "saved", 2000));
    pty_keys(&t, "\x1b[B\x1b[C");
    pty_keys(&t, CTRL_Q);
    CHECK(pty_end(&t) == 0);
    stat(p, &c);
    CHECK(a.st_ino == c.st_ino && file_is(p, RAW, sizeof RAW - 1));

    /* type, edit, quit: Ctrl-Q saves */
    put_file(p, "base", 4);
    pty_start(&t, p);
    pty_wait(&t, "saved", 2000);
    pty_keys(&t, "ab\xc3\xa4");
    pty_keys(&t, "\x7f");
    pty_keys(&t, CTRL_Q);
    CHECK(pty_end(&t) == 0);
    CHECK(file_is_s(p, "abbase"));

    /* type and undo: nothing to write */
    put_file(p, "base", 4);
    stat(p, &a);
    pty_start(&t, p);
    pty_wait(&t, "saved", 2000);
    pty_keys(&t, "x");
    pty_keys(&t, CTRL_Z);
    pty_keys(&t, CTRL_Q);
    CHECK(pty_end(&t) == 0);
    stat(p, &c);
    CHECK(a.st_ino == c.st_ino);

    /* autosave without any key: the file changes by itself */
    put_file(p, "base", 4);
    pty_start(&t, p);
    pty_wait(&t, "saved", 2000);
    pty_keys(&t, "q");
    int saved = 0;
    for (int i = 0; i < 150 && !saved; i++) {
        pty_drain(&t, 20);
        saved = file_is_s(p, "qbase");
    }
    CHECK(saved);
    pty_keys(&t, CTRL_Q);
    CHECK(pty_end(&t) == 0);

    /* a bracketed paste is one undo step; line ends are the note's own */
    put_file(p, "z\r\n", 3);
    pty_start(&t, p);
    pty_wait(&t, "saved", 2000);
    pty_keys(&t, "\x1b[200~one\r\ntwo\r\x1b[201~");
    pty_keys(&t, CTRL_S);
    pty_drain(&t, 200);
    CHECK(file_is_s(p, "one\r\ntwo\r\nz\r\n"));
    pty_keys(&t, CTRL_Z);
    pty_keys(&t, CTRL_Q);
    CHECK(pty_end(&t) == 0);
    CHECK(file_is_s(p, "z\r\n"));

    /* SIGTERM and SIGHUP: the text is saved */
    int sigs[] = {SIGTERM, SIGHUP};
    for (size_t i = 0; i < ARRAY_LEN(sigs); i++) {
        put_file(p, "base", 4);
        pty_start(&t, p);
        pty_wait(&t, "saved", 2000);
        pty_keys(&t, "s");
        kill(t.pid, sigs[i]);
        CHECK(pty_end(&t) == 0);
        CHECK(file_is_s(p, "sbase"));
    }

    /* a foreign write while editing: asks, then keeps both */
    put_file(p, "base", 4);
    pty_start(&t, p);
    pty_wait(&t, "saved", 2000);
    usleep(20000);
    put_file(p, "theirs", 6);
    (void)!write(t.fd, "m", 1);
    CHECK(pty_wait(&t, "changed on disk", 4000));
    pty_drain(&t, 1300);
    CHECK(file_is_s(p, "theirs"));
    pty_keys(&t, "c");
    pty_drain(&t, 300);
    CHECK(pty_seen(&t, "conflict"));
    pty_keys(&t, CTRL_Q);
    CHECK(pty_end(&t) == 0);
    CHECK(file_is_s(p, "theirs"));
    char cmd[PATH_MAX + 80];
    snprintf(cmd, sizeof cmd, "cat '%s'/*conflict* | grep -q mbase && rm '%s'/*conflict*", g_dir, g_dir);
    CHECK(system(cmd) == 0);

    /* Ctrl-Q in a conflict asks before losing anything */
    put_file(p, "base", 4);
    pty_start(&t, p);
    pty_wait(&t, "saved", 2000);
    usleep(20000);
    put_file(p, "theirs", 6);
    (void)!write(t.fd, "m", 1);
    pty_wait(&t, "changed on disk", 4000);
    pty_keys(&t, CTRL_Q);
    CHECK(pty_wait(&t, "again discards", 2000));
    pty_keys(&t, CTRL_Q);
    CHECK(pty_end(&t) == 0);
    CHECK(file_is_s(p, "theirs"));

    /* a full-width row keeps its last column: nothing erases after it */
    char wide[201];
    memset(wide, 'W', 200);
    put_file(p, wide, 200);
    pty_start(&t, p);
    pty_wait(&t, "saved", 2000);
    pty_drain(&t, 100);
    CHECK(pty_seen(&t, "WWWW"));
    CHECK(!pty_seen(&t, "W\x1b[0m\x1b[K"));
    pty_keys(&t, CTRL_Q);
    CHECK(pty_end(&t) == 0);

    /* a click lands on the row it is on, below the header and its line */
    put_text(p, "yksi\nkaksi\nkolme\nneljä\n");
    pty_start(&t, p);
    pty_wait(&t, "saved", 2000);
    pty_clear(&t);
    pty_keys(&t, "\x1b[<0;2;5M"); /* screen row 5: the third row of text */
    CHECK(pty_wait(&t, "line 3:", 2000));
    pty_clear(&t);
    pty_keys(&t, "\x1b[<0;2;1M"); /* the header does nothing */
    pty_keys(&t, "\x1b[<0;2;2M"); /* nor does the line under it */
    pty_keys(&t, "\x1b[<0;2;23M");
    pty_keys(&t, "\x1b[<0;2;24M");
    CHECK(!pty_seen(&t, "line 1:"));
    pty_keys(&t, CTRL_Q);
    CHECK(pty_end(&t) == 0);

    /* a hostile note and name cannot talk to the terminal */
    const char *h = tp("h\x1b]0;NAME\x07.md");
    static const char EVIL[] = "\x1b]0;PWNED\x07\n\x1b[31mRED\n\xc2\x9b" "31m\xe2\x80\xae" "bidi\n";
    put_file(h, EVIL, sizeof EVIL - 1);
    pty_start(&t, h);
    pty_wait(&t, "saved", 2000);
    pty_drain(&t, 100);
    CHECK(pty_seen(&t, "]0;PWNED")); /* shown as plain text ... */
    CHECK(!pty_seen(&t, "\x1b]0;PWNED")); /* ... never as a sequence */
    CHECK(!pty_seen(&t, "\x1b]0;NAME"));
    CHECK(!pty_seen(&t, "PWNED\x07"));
    CHECK(!pty_seen(&t, "\x1b[31mRED"));
    CHECK(!pty_seen(&t, "\xc2\x9b"));
    CHECK(!pty_seen(&t, "\xe2\x80\xae"));
    pty_keys(&t, CTRL_Q);
    CHECK(pty_end(&t) == 0);
    CHECK(file_is(h, EVIL, sizeof EVIL - 1));
    unlink(h);
    unlink(p);
}

static void pty_clear(pty_t *t)
{
    pty_drain(t, 30);
    t->out.len = 0;
}

static char *vault_path(const char *root, const char *name)
{
    static char b[8][PATH_MAX + 64];
    static int k;
    k = (k + 1) % 8;
    snprintf(b[k], sizeof b[k], "%s/%s", root, name);
    return b[k];
}

/* how many times the program woke up during ms milliseconds */
static long idle_wakeups(pty_t *t, int ms)
{
    char p[64], line[256];
    long v[2] = {0, 0};
    snprintf(p, sizeof p, "/proc/%ld/status", (long)t->pid);
    for (int i = 0; i < 2; i++) {
        FILE *f = fopen(p, "r");
        if (!f)
            return -1;
        while (fgets(line, sizeof line, f))
            if (sscanf(line, "voluntary_ctxt_switches: %ld", &v[i]) == 1)
                break;
        fclose(f);
        if (!i)
            usleep((useconds_t)ms * 1000);
    }
    return v[1] - v[0];
}

#define ALT_LEFT "\x1b[1;3D"
#define CTRL_O "\x0f"

static void test_e2e_vault(void)
{
    if (!g_bin)
        return;
    char root[PATH_MAX], cmd[PATH_MAX * 3];
    snprintf(root, sizeof root, "%s", tp("v2"));
    snprintf(cmd, sizeof cmd, "mkdir -p '%s/.obsidian' '%s/sub'", root, root);
    CHECK(system(cmd) == 0);
#define V(n) vault_path(root, n)
    put_file(V("A.md"), "[[B]] ja [[Puuttuu]]\n", 21);
    put_file(V("B.md"), "# B\n[[A]] viittaa\n", 18);
    put_file(V("sub/C.md"), "cee", 3);

    pty_t t;
    pty_start(&t, V("A.md"));
    CHECK(pty_wait(&t, "A.md", 2000));
    pty_drain(&t, 200);

    /* the screen is divided from the start: the list beside the note */
    CHECK(pty_seen(&t, "Notes"));
    CHECK(pty_seen(&t, "\xe2\x94\x82"));
    CHECK(pty_seen(&t, "\xe2\x94\xac")); /* the lines meet: top of the divider */
    CHECK(pty_seen(&t, "\xe2\x94\xb4")); /* and its foot */

    /* follow a link, come back */
    pty_clear(&t);
    pty_keys(&t, "\x1d");
    CHECK(pty_wait(&t, "B.md", 2000));
    pty_clear(&t);
    pty_keys(&t, ALT_LEFT);
    CHECK(pty_wait(&t, "A.md", 2000));

    /* the quick switcher */
    pty_clear(&t);
    pty_keys(&t, CTRL_O);
    CHECK(pty_wait(&t, "Open:", 2000));
    pty_keys(&t, "sub");
    CHECK(pty_wait(&t, "sub/C", 2000));
    pty_clear(&t);
    pty_keys(&t, "\r");
    CHECK(pty_wait(&t, "sub/C.md", 2000));

    /* a folder of the open note can be typed into; leaving saves */
    pty_keys(&t, "x");
    pty_clear(&t);
    pty_keys(&t, CTRL_O);
    pty_keys(&t, "b");
    pty_keys(&t, "\r");
    CHECK(pty_wait(&t, "B.md", 2000));
    CHECK(file_is_s(V("sub/C.md"), "xcee"));

    /* backlinks of B */
    pty_clear(&t);
    pty_keys(&t, "\x1b" "b");
    pty_drain(&t, 300);
    (void)!write(t.fd, "\x1b[B", 3);
    pty_drain(&t, 100);
    CHECK(pty_wait(&t, "Backlinks (1)", 2000));
    CHECK(pty_seen(&t, "[[B]] ja"));
    /* Enter on the source goes there */
    pty_clear(&t);
    pty_keys(&t, "\r");
    CHECK(pty_wait(&t, "A.md", 2000));
    pty_keys(&t, "\x1b" "b"); /* to the panel */
    pty_keys(&t, "\x1b" "b"); /* closes it */

    /* a missing note opens empty, and exists only after an edit */
    pty_clear(&t);
    pty_keys(&t, "\x1b[C\x1b[C\x1b[C\x1b[C\x1b[C\x1b[C\x1b[C\x1b[C\x1b[C\x1b[C\x1b[C");
    pty_keys(&t, "\x1d");
    CHECK(pty_wait(&t, "Puuttuu.md", 2000));
    CHECK(access(V("Puuttuu.md"), F_OK) != 0);
    pty_keys(&t, "uusi");
    pty_keys(&t, CTRL_S);
    int saved = 0;
    for (int i = 0; i < 100 && !saved; i++) {
        pty_drain(&t, 20);
        saved = file_is_s(V("Puuttuu.md"), "uusi");
    }
    CHECK(saved);

    /* a note made by another program is found */
    put_file(V("Ulkoa.md"), "z", 1);
    pty_drain(&t, 200);
    pty_clear(&t);
    pty_keys(&t, CTRL_O);
    pty_keys(&t, "ulk");
    CHECK(pty_wait(&t, "Ulkoa", 2000));
    pty_back(&t);
    pty_drain(&t, 60);

    /* [[ completion writes the link */
    pty_keys(&t, "\x1b[F");
    pty_keys(&t, " [[ulk");
    pty_drain(&t, 100);
    pty_keys(&t, "\r");
    pty_keys(&t, CTRL_S);
    saved = 0;
    for (int i = 0; i < 100 && !saved; i++) {
        pty_drain(&t, 20);
        saved = file_is_s(V("Puuttuu.md"), "uusi [[Ulkoa]]");
    }
    CHECK(saved);

    /* a hostile name for a new note is refused */
    pty_clear(&t);
    pty_keys(&t, "\x0e");
    pty_keys(&t, "../pako");
    pty_keys(&t, "\r");
    CHECK(pty_wait(&t, "Invalid", 2000));

    /* Ctrl-F: as you type, the match is selected and counted */
    put_text(V("Haku.md"), "ensin Omena\ntoinen omena ja P\xc3\x84\xc3\x84RYN\xc3\x84\n");
    pty_drain(&t, 200);
    pty_keys(&t, CTRL_O);
    pty_keys(&t, "haku");
    pty_keys(&t, "\r");
    pty_drain(&t, 100);
    pty_clear(&t);
    pty_keys(&t, "\x06");
    pty_keys(&t, "OMENA");
    CHECK(pty_wait(&t, "1 / 2", 2000));
    pty_keys(&t, "\r");
    CHECK(pty_wait(&t, "2 / 2", 2000));
    pty_back(&t);
    pty_drain(&t, 60);
    pty_keys(&t, "\x06");
    pty_keys(&t, "p\xc3\xa4\xc3\xa4");
    CHECK(pty_wait(&t, "1 / 1", 2000));
    pty_back(&t);
    pty_drain(&t, 60);

    /* Ctrl-R: one match, then the rest as one undo step */
    put_text(V("Korvaa.md"), "kissa ja Kissa ja kissa\n");
    pty_drain(&t, 200);
    pty_keys(&t, CTRL_O);
    pty_keys(&t, "korvaa");
    pty_keys(&t, "\r");
    pty_drain(&t, 100);
    pty_clear(&t);
    pty_keys(&t, "\x12");
    pty_keys(&t, "kissa");
    CHECK(pty_wait(&t, "1 / 3", 2000));
    pty_keys(&t, "\t");
    pty_keys(&t, "koira");
    pty_clear(&t);
    pty_keys(&t, "\r");
    CHECK(pty_wait(&t, "1 / 2", 2000));
    pty_keys(&t, CTRL_S);
    saved = 0;
    for (int i = 0; i < 100 && !saved; i++) {
        pty_drain(&t, 20);
        saved = file_is_s(V("Korvaa.md"), "koira ja Kissa ja kissa\n");
    }
    CHECK(saved);
    pty_clear(&t);
    pty_keys(&t, "\x01");
    CHECK(pty_wait(&t, "Replaced 2 matches", 2000));
    pty_keys(&t, CTRL_S);
    saved = 0;
    for (int i = 0; i < 100 && !saved; i++) {
        pty_drain(&t, 20);
        saved = file_is_s(V("Korvaa.md"), "koira ja koira ja koira\n");
    }
    CHECK(saved);
    pty_keys(&t, "\x1a"); /* Ctrl-Z takes back all of them at once */
    pty_keys(&t, CTRL_S);
    saved = 0;
    for (int i = 0; i < 100 && !saved; i++) {
        pty_drain(&t, 20);
        saved = file_is_s(V("Korvaa.md"), "koira ja Kissa ja kissa\n");
    }
    CHECK(saved);

    /* searching the vault: a word in another note, then opening the result */
    put_text(V("sub/Hakija.md"), "rivi\nainutlaatuinensana t\xc3\xa4ss\xc3\xa4 #hakutagi\n");
    pty_drain(&t, 200);
    pty_clear(&t);
    pty_keys(&t, "\x1b" "f");
    pty_keys(&t, "AINUTLAATUINEN");
    CHECK(pty_wait(&t, "sana t\xc3\xa4ss\xc3\xa4", 2000)); /* the match itself is marked */
    CHECK(pty_seen(&t, "sub/Hakija"));
    pty_clear(&t);
    pty_keys(&t, "\x1b[B\x1b[B");
    pty_keys(&t, "\r");
    CHECK(pty_wait(&t, "sub/Hakija.md", 2000));
    CHECK(pty_wait(&t, "line 2", 2000));

    /* filters */
    pty_keys(&t, "\x1b" "f");
    pty_clear(&t);
    pty_keys(&t, "tag:hakutagi");
    CHECK(pty_wait(&t, "sub/Hakija", 2000));
    pty_back(&t);
    pty_drain(&t, 60);

    /* the command palette finds the tag list */
    pty_clear(&t);
    pty_keys(&t, "\x10");
    CHECK(pty_wait(&t, "Command:", 2000));
    pty_keys(&t, "tags");
    pty_keys(&t, "\r");
    CHECK(pty_wait(&t, "#hakutagi", 2000));
    pty_back(&t);
    pty_drain(&t, 60);

    /* outline */
    pty_keys(&t, CTRL_O);
    pty_keys(&t, "b");
    pty_keys(&t, "\r");
    pty_drain(&t, 100);
    pty_clear(&t);
    pty_keys(&t, "\x1b" "o");
    CHECK(pty_wait(&t, "Outline:", 2000));
    pty_back(&t);
    pty_drain(&t, 60);

    /* neighbours of B: A links to it */
    pty_clear(&t);
    pty_keys(&t, "\x1b" "g");
    CHECK(pty_wait(&t, "Neighbours:", 2000));
    CHECK(pty_wait(&t, "\xe2\x86\x90 A", 2000) || pty_wait(&t, "\xe2\x86\x92 A", 500));
    pty_back(&t);
    pty_drain(&t, 60);

    /* a daily note from a template; the folder comes from the vault's config */
    snprintf(cmd, sizeof cmd, "mkdir -p '%s/.dcnotes' '%s/Templates'", root, root);
    CHECK(system(cmd) == 0);
    pty_keys(&t, CTRL_Q);
    CHECK(pty_end(&t) == 0);
    put_text(V(".dcnotes/config"), "daily-folder = P\xc3\xa4iv\xc3\xa4t\ndaily-template = Templates/Day.md\ncopy-command = false\n");
    put_file(V("Templates/Day.md"), "# {{title}}\n", 12);
    pty_start(&t, V("A.md"));
    pty_wait(&t, "A.md", 2000);
    pty_drain(&t, 200);
    pty_clear(&t);
    pty_keys(&t, "\x1b" "d");
    pty_keys(&t, CTRL_S);
    char day[32], dpath[64];
    time_t tnow = time(NULL);
    struct tm tmn;
    localtime_r(&tnow, &tmn);
    strftime(day, sizeof day, "%Y-%m-%d", &tmn);
    snprintf(dpath, sizeof dpath, "P\xc3\xa4iv\xc3\xa4t/%s.md", day);
    char want[64];
    snprintf(want, sizeof want, "# %s\n", day);
    saved = 0;
    for (int i = 0; i < 100 && !saved; i++) {
        pty_drain(&t, 20);
        saved = file_is_s(V(dpath), want);
    }
    CHECK(saved);

    /* rename from the keyboard, confirmed: links follow */
    put_text(V("Nimeä.md"), "n");
    put_text(V("Viite.md"), "[[Nimeä]]\n");
    pty_drain(&t, 200);
    pty_keys(&t, CTRL_O);
    pty_keys(&t, "nime");
    pty_keys(&t, "\r");
    pty_drain(&t, 100);
    pty_clear(&t);
    pty_keys(&t, "\x1b" "r");
    CHECK(pty_wait(&t, "Rename:", 2000));
    pty_keys(&t, "\x15"); /* Ctrl-U */
    pty_keys(&t, "Valmis");
    pty_keys(&t, "\r");
    CHECK(pty_wait(&t, "1 link(s) in 1 file(s)", 2000));
    pty_clear(&t);
    pty_keys(&t, "y");
    CHECK(pty_wait(&t, "Valmis.md", 2000));
    CHECK(file_is_s(V("Viite.md"), "[[Valmis]]\n"));
    CHECK(access(V("Nimeä.md"), F_OK) != 0);

    /* to the trash through the palette */
    pty_keys(&t, "\x10");
    pty_keys(&t, "trash");
    pty_keys(&t, "\r");
    CHECK(pty_wait(&t, "Move to trash", 2000));
    pty_keys(&t, "n"); /* no */
    CHECK(access(V("Valmis.md"), F_OK) == 0);
    pty_keys(&t, "\x10");
    pty_keys(&t, "trash");
    pty_keys(&t, "\r");
    pty_keys(&t, "y");
    pty_drain(&t, 200);
    CHECK(access(V("Valmis.md"), F_OK) != 0 && file_is_s(V(".trash/Valmis.md"), "n"));

    /* the differences of a conflict can be looked at before choosing */
    put_text(V("Ero.md"), "sama\nalku\nloppu\n");
    pty_drain(&t, 200);
    pty_keys(&t, CTRL_O);
    pty_keys(&t, "ero");
    pty_keys(&t, "\r");
    pty_drain(&t, 100);
    usleep(20000);
    put_text(V("Ero.md"), "sama\nheidan rivi\nloppu\n");
    (void)!write(t.fd, "\x1b[Bma ", 7);
    CHECK(pty_wait(&t, "changed on disk", 4000));
    pty_clear(&t);
    pty_keys(&t, "d");
    CHECK(pty_wait(&t, "heidan rivi", 2000));
    CHECK(pty_seen(&t, "ma alku"));
    pty_back(&t);
    pty_drain(&t, 60);
    pty_keys(&t, "k"); /* mine */
    int kept = 0;
    for (int i = 0; i < 100 && !kept; i++) {
        pty_drain(&t, 20);
        kept = file_is_s(V("Ero.md"), "sama\nma alku\nloppu\n");
    }
    CHECK(kept);

    /* reading mode: nothing typed reaches the note, a hostile cell stays harmless */
    put_text(V("Luku.md"), "| a\x1b]0;HUIJAUS\x07 |\n|---|\n| b |\n");
    pty_drain(&t, 200);
    pty_keys(&t, CTRL_O);
    pty_keys(&t, "luku");
    pty_keys(&t, "\r");
    pty_drain(&t, 100);
    pty_clear(&t);
    pty_keys(&t, "\x1b" "e");
    CHECK(pty_wait(&t, "reading", 2000));
    CHECK(pty_seen(&t, "\xe2\x94\x8c"));
    CHECK(!pty_seen(&t, "\x1b]0;HUIJAUS"));
    pty_keys(&t, "xyz\x7f");
    pty_keys(&t, "\x1b" "e");
    pty_drain(&t, 1300);
    CHECK(file_is_s(V("Luku.md"), "| a\x1b]0;HUIJAUS\x07 |\n|---|\n| b |\n"));

    /* nothing can be pasted into a note being read, or into the guide */
    pty_keys(&t, "\x1b" "e");
    pty_keys(&t, "\x1b[200~liitetty\x1b[201~");
    pty_clear(&t);
    pty_keys(&t, "\x1b" "h");
    CHECK(pty_wait(&t, "dcnotes guide", 2000));
    pty_keys(&t, "\x1b[200~liitetty2\x1b[201~");
    pty_keys(&t, "abc");
    pty_back(&t);
    pty_drain(&t, 60);
    pty_keys(&t, "\x1b" "e");
    pty_drain(&t, 1300);
    CHECK(file_is_s(V("Luku.md"), "| a\x1b]0;HUIJAUS\x07 |\n|---|\n| b |\n"));
    /* F1 and the palette open it too */
    pty_clear(&t);
    pty_keys(&t, "\x1bOP");
    CHECK(pty_wait(&t, "dcnotes guide", 2000));
    pty_back(&t);
    pty_drain(&t, 60);
    pty_clear(&t);
    pty_keys(&t, "\x10");
    pty_keys(&t, "help");
    pty_keys(&t, "\r");
    CHECK(pty_wait(&t, "dcnotes guide", 2000));
    pty_back(&t);
    pty_drain(&t, 60);

    /* a theme is chosen from a list */
    pty_clear(&t);
    pty_keys(&t, "\x10");
    pty_keys(&t, "theme");
    pty_keys(&t, "\r");
    CHECK(pty_wait(&t, "gruvbox", 2000));
    pty_back(&t);
    pty_drain(&t, 60);

    /* A missing note keeps the spelling of its link */
    put_file(V("Isot.md"), "[[IsoNimi]]", 11);
    pty_drain(&t, 200);
    pty_clear(&t);
    pty_keys(&t, CTRL_O);
    pty_keys(&t, "isot");
    pty_keys(&t, "\r");
    CHECK(pty_wait(&t, "Isot.md", 2000));
    pty_keys(&t, "\x1b" "b");
    pty_drain(&t, 400);
    CHECK(pty_wait(&t, "IsoNimi", 2000));
    pty_back(&t);
    pty_drain(&t, 60);

    /* nothing runs when nothing happens: panels open, then one with a
     * conflict waiting */
    pty_keys(&t, "\x1b" "t");
    pty_back(&t);
    pty_drain(&t, 600);
    CHECK(idle_wakeups(&t, 1200) == 0);
    pty_keys(&t, "\x1b" "t");
    pty_keys(&t, "\x1b" "t");
    pty_drain(&t, 600);
    usleep(20000);
    put_file(V("Isot.md"), "muutettu", 8);
    (void)!write(t.fd, "q", 1);
    CHECK(pty_wait(&t, "changed on disk", 4000));
    pty_drain(&t, 700);
    CHECK(idle_wakeups(&t, 1200) == 0);
    pty_keys(&t, "r"); /* takes the disk text */
    CHECK(file_is_s(V("Isot.md"), "muutettu"));

    pty_keys(&t, CTRL_Q);
    CHECK(pty_end(&t) == 0);

    /* with the vault as the argument the last note comes back */
    pty_start(&t, root);
    CHECK(pty_wait(&t, "Isot.md", 2000));
    pty_keys(&t, CTRL_Q);
    CHECK(pty_end(&t) == 0);
#undef V
}

static int saved_as(pty_t *t, const char *p, const char *s)
{
    pty_keys(t, CTRL_S);
    for (int i = 0; i < 100; i++) {
        pty_drain(t, 20);
        if (file_is_s(p, s))
            return 1;
    }
    return 0;
}

/* the Esc menu: it fits the place, and an item does what its key does */
static void test_menu(void)
{
    if (!g_bin)
        return;
    char root[PATH_MAX];
    make_vault_dir(root, sizeof root, "menu");
#define V(p) vault_path(root, p)
    CHECK(mkdir(V(".obsidian"), 0700) == 0);
    put_text(V("A.md"), "- [ ] asia\n[[Toinen]]\n");
    put_text(V("Toinen.md"), "toinen teksti\n");
    pty_t t;
    pty_start(&t, V("A.md"));
    CHECK(pty_wait(&t, "Esc menu", 2000));
    pty_drain(&t, 200);

    /* on a task the first item ticks it */
    pty_clear(&t);
    pty_keys(&t, "\x1b");
    CHECK(pty_wait(&t, "Tick the task off", 2000) && pty_wait(&t, "Search all notes", 2000) && !pty_seen(&t, "Follow the link"));
    pty_keys(&t, "\r");
    CHECK(saved_as(&t, V("A.md"), "- [x] asia\n[[Toinen]]\n"));

    /* a second Esc only closes it, and the note comes back from under it */
    pty_keys(&t, "\x1b");
    pty_clear(&t);
    pty_keys(&t, "\x1b");
    CHECK(pty_wait(&t, "asia", 2000) && !pty_seen(&t, "Untick"));
    /* what is typed over the menu is not lost */
    pty_keys(&t, "\x1b");
    pty_keys(&t, "q");
    CHECK(saved_as(&t, V("A.md"), "q- [x] asia\n[[Toinen]]\n"));
    pty_keys(&t, "\x1a");

    /* in the search the items are those of the search */
    pty_keys(&t, "\x06");
    pty_keys(&t, "asia");
    pty_clear(&t);
    pty_keys(&t, "\x1b");
    CHECK(pty_wait(&t, "Next match", 2000) && pty_wait(&t, "Replace with...", 2000) && !pty_seen(&t, "Search all notes"));
    pty_clear(&t);
    pty_keys(&t, "\r"); /* the first one leaves the search */
    CHECK(pty_wait(&t, "EDIT", 2000));

    /* a name that is not there can be made from the switcher's menu */
    pty_keys(&t, CTRL_O);
    pty_keys(&t, "Kolmas");
    pty_clear(&t);
    pty_keys(&t, "\x1b");
    CHECK(pty_wait(&t, "Create a note with this name", 2000) && !pty_seen(&t, "Open the selected note"));
    pty_keys(&t, "\x1b[B");
    pty_keys(&t, "\r");
    CHECK(pty_wait(&t, "Kolmas.md", 2000) && pty_wait(&t, "new note", 2000));
    pty_keys(&t, "\x1b[1;3D"); /* Alt-Left: back */

    /* on a link it is followed; the arrows go round over the last item */
    pty_keys(&t, "\x1b[B");
    pty_clear(&t);
    pty_keys(&t, "\x1b");
    CHECK(pty_wait(&t, "Follow the link", 2000) && pty_wait(&t, "Use the selected note", 2000));
    pty_keys(&t, "\x1b[A");
    pty_keys(&t, "\x1b[B");
    pty_keys(&t, "\r");
    CHECK(pty_wait(&t, "Toinen.md", 2000) && pty_wait(&t, "toinen teksti", 2000));

    /* a question: the first item is the harmless one */
    pty_keys(&t, "\x1b" "r");
    pty_keys(&t, "X");
    pty_keys(&t, "\r");
    pty_clear(&t);
    pty_keys(&t, "\x1b");
    CHECK(pty_wait(&t, "Yes, rename", 2000));
    pty_keys(&t, "\r");
    CHECK(access(V("Toinen.md"), F_OK) == 0 && access(V("ToinenX.md"), F_OK) != 0);

    /* a conflict that comes while the menu is open changes the menu */
    pty_keys(&t, "\x1b");
    pty_keys(&t, "\x1b");
    pty_keys(&t, "z");
    pty_keys(&t, "\x1b");
    pty_clear(&t);
    put_text(V("Toinen.md"), "muualta\n");
    int conflict = pty_wait(&t, "Keep my version", 3000);
    if (!conflict) { /* the save was faster than the change: make it again */
        pty_keys(&t, "\x1b");
        pty_keys(&t, "z");
        put_text(V("Toinen.md"), "muualta\n");
        CHECK(pty_wait(&t, "changed on disk", 3000));
        pty_keys(&t, "\x1b");
    }
    pty_keys(&t, "\x1b[B"); /* the second item takes the version on disk */
    pty_keys(&t, "\r");
    pty_drain(&t, 300);
    CHECK(file_is_s(V("Toinen.md"), "muualta\n"));

    /* the last item quits */
    pty_keys(&t, "\x1b");
    pty_keys(&t, "\x1b[F");
    pty_keys(&t, "\r");
    CHECK(pty_end(&t) == 0);
    CHECK(file_is_s(V("Toinen.md"), "muualta\n"));
#undef V
}

/* started in any folder without arguments, the home vault opens */
static void test_home_vault(void)
{
    if (!g_bin)
        return;
    char cmd[PATH_MAX * 8], home[PATH_MAX], else_[PATH_MAX], own[PATH_MAX], hv[PATH_MAX + 64], p[PATH_MAX + 128];
    snprintf(home, sizeof home, "%s", tp("home"));
    snprintf(else_, sizeof else_, "%s", tp("elsewhere"));
    snprintf(own, sizeof own, "%s", tp("own"));
    snprintf(hv, sizeof hv, "%s/.local/share/dcnotes", home);
    snprintf(cmd, sizeof cmd, "rm -rf '%s'; mkdir -p '%s' '%s' '%s/.obsidian' '%s/deep'", home, home, else_, own, own);
    CHECK(system(cmd) == 0);

#define SH(env, args) \
    (snprintf(cmd, sizeof cmd, "cd '%s' && env -u DCNOTES_VAULT -u XDG_DATA_HOME HOME='%s' XDG_CONFIG_HOME='%s/cfg' XDG_STATE_HOME='%s' " env " '%s' " args " >/dev/null 2>&1", \
              else_, home, home, tp("state"), g_bin), WEXITSTATUS(system(cmd)))
    /* a command that only reads makes nothing */
    CHECK(SH("", "tags") == 2 && access(hv, F_OK) != 0);

    pty_t t;
    pty_start_in(&t, NULL, else_);
    CHECK(pty_wait(&t, "New vault", 2000));
    pty_keys(&t, "muistiin");
    pty_keys(&t, CTRL_S);
    snprintf(p, sizeof p, "%s/Untitled.md", hv);
    int saved = 0;
    for (int i = 0; i < 100 && !saved; i++) {
        pty_drain(&t, 20);
        saved = file_is_s(p, "muistiin");
    }
    CHECK(saved);
    pty_keys(&t, CTRL_Q);
    CHECK(pty_end(&t) == 0);
    struct stat st;
    CHECK(stat(hv, &st) == 0 && (st.st_mode & 0777) == 0700);

    /* the same notes from another folder, and now nothing is new */
    pty_start_in(&t, NULL, home);
    CHECK(pty_wait(&t, "Untitled.md", 2000));
    CHECK(pty_wait(&t, "muistiin", 2000));
    CHECK(!pty_seen(&t, "New vault"));
    pty_keys(&t, CTRL_Q);
    CHECK(pty_end(&t) == 0);

    /* inside a vault that vault opens */
    snprintf(p, sizeof p, "%s/Oma.md", own);
    put_text(p, "oma teksti\n");
    CHECK(SH("", "tags") == 0);
    snprintf(p, sizeof p, "%s/deep", own);
    pty_start_in(&t, NULL, p);
    CHECK(pty_wait(&t, "Oma", 2000));
    pty_keys(&t, CTRL_Q);
    CHECK(pty_end(&t) == 0);

    /* a vault that is named but missing is an error, not another vault */
    CHECK(SH("DCNOTES_VAULT=/no/such", "new Eksy") == 2);
    snprintf(cmd, sizeof cmd, "mkdir -p '%s/cfg/dcnotes' '%s/omat'", home, home);
    CHECK(system(cmd) == 0);
    snprintf(p, sizeof p, "%s/cfg/dcnotes/config", home);
    put_text(p, "vault = ~/missing\n");
    CHECK(SH("", "new Eksy") == 2);
    snprintf(p, sizeof p, "%s/Eksy.md", hv);
    CHECK(access(p, F_OK) != 0);
    snprintf(p, sizeof p, "%s/cfg/dcnotes/config", home);
    put_text(p, "vault = ~/omat\n");
    CHECK(SH("", "new Perille") == 0);
    snprintf(p, sizeof p, "%s/omat/Perille.md", home);
    CHECK(access(p, F_OK) == 0);
#undef SH
}

static void test_input(void)
{
    kev_t e;
    CHECK(input_decode((const unsigned char *)"\x1bx", 2, 0, &e) == 2 && e.key == 'x' && e.mod == MOD_ALT);
    CHECK(input_decode((const unsigned char *)"\x1b\r", 2, 0, &e) == 2 && e.key == KEY_ENTER && e.mod == MOD_ALT);
    CHECK(input_decode((const unsigned char *)"\x1b", 1, 0, &e) == 0);
    CHECK(input_decode((const unsigned char *)"\x1b", 1, 1, &e) == 1 && e.key == KEY_ESC);
    CHECK(input_decode((const unsigned char *)"\x1b[I", 3, 0, &e) == 3 && e.key == KEY_FOCUS_IN);
    CHECK(input_decode((const unsigned char *)"\x1b[O", 3, 0, &e) == 3 && e.key == KEY_FOCUS_OUT);
    CHECK(input_decode((const unsigned char *)"\x1b[1;2C", 6, 0, &e) == 6 && e.key == KEY_RIGHT && e.mod == MOD_SHIFT);
    CHECK(input_decode((const unsigned char *)"\x1b[1;5D", 6, 0, &e) == 6 && e.key == KEY_LEFT && e.mod == MOD_CTRL);
    CHECK(input_decode((const unsigned char *)"\r", 1, 0, &e) == 1 && e.key == KEY_ENTER && e.cr);
    CHECK(input_decode((const unsigned char *)"\n", 1, 0, &e) == 1 && e.key == KEY_ENTER && !e.cr);
}

int main(int argc, char **argv)
{
    g_bin = argc > 1 ? argv[1] : NULL;
    if (g_bin && g_bin[0] != '/') {
        static char abs[PATH_MAX];
        if (realpath(g_bin, abs))
            g_bin = abs;
    }
    signal(SIGPIPE, SIG_IGN);
    const char *base = getenv("TMPDIR");
    snprintf(g_dir, sizeof g_dir, "%s/dcnotes-test-XXXXXX", base && *base ? base : "/tmp");
    if (!mkdtemp(g_dir)) {
        perror("mkdtemp");
        return 2;
    }
    static const struct {
        const char *name;
        void (*fn)(void);
    } T[] = {
        {"buffer model", test_buffer_model}, {"buffer revisions", test_buffer_rev},
        {"clusters", test_cluster},          {"wrapping", test_wrap},
        {"input", test_input},               {"editing", test_edit},
        {"markdown inline", test_md_inline}, {"markdown blocks", test_md_blocks},
        {"line states", test_md_states},     {"live preview", test_preview_view},
        {"name normal form", test_norm},     {"fuzzy match", test_fuzzy},
        {"find", test_find},                 {"templates", test_templates},
        {"index", test_index},               {"vault", test_vault},
        {"save", test_save_basic},           {"save conflicts", test_save_conflict},
        {"save chaos", test_save_chaos},     {"document", test_doc},
        {"reading mode", test_read},         {"panes", test_panes},         {"rename and trash", test_rename},   {"batch commands", test_batch},
        {"end to end", test_e2e},            {"end to end, vault", test_e2e_vault},
        {"home vault", test_home_vault},       {"menu", test_menu},
    };
    for (size_t i = 0; i < ARRAY_LEN(T); i++) {
        printf("%s\n", T[i].name);
        fflush(stdout);
        T[i].fn();
    }
    char cmd[PATH_MAX + 16];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", g_dir);
    (void)!system(cmd);
    md_free(&g_ml);
    view_free(&g_v);
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
