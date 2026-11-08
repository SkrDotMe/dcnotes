/* bench.c - how the vault behaves at size.
 *
 *   build/bench [notes]
 *
 * Generates a vault in $TMPDIR, walks it twice (the second walk finds
 * nothing changed) and times the things done on a keystroke. */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>

#include "app.h"
#include "nav.h"
#include "save.h"
#include "switcher.h"
#include "util.h"
#include "vault.h"

static double ms_since(uint64_t t0) { return (double)(mono_ns() - t0) / 1e6; }

static long rss_kib(void)
{
    FILE *f = fopen("/proc/self/statm", "r");
    long a = 0, b = 0;
    if (f) {
        if (fscanf(f, "%ld %ld", &a, &b) != 2)
            b = 0;
        fclose(f);
    }
    return b * (sysconf(_SC_PAGESIZE) / 1024);
}

/* ---- the program through a pseudo-terminal ---------------------------- */

static int g_pt;
static pid_t g_pid;

static void ui_start(const char *bin, const char *file, const char *state)
{
    g_pt = posix_openpt(O_RDWR | O_NOCTTY);
    grantpt(g_pt);
    unlockpt(g_pt);
    struct winsize ws = {40, 120, 0, 0};
    ioctl(g_pt, TIOCSWINSZ, &ws);
    fcntl(g_pt, F_SETFL, O_NONBLOCK);
    g_pid = fork();
    if (g_pid == 0) {
        setsid();
        int s = open(ptsname(g_pt), O_RDWR);
        ioctl(s, TIOCSCTTY, 0);
        dup2(s, 0);
        dup2(s, 1);
        dup2(s, 2);
        setenv("TERM", "xterm-256color", 1);
        setenv("XDG_STATE_HOME", state, 1);
        setenv("LANG", "C.UTF-8", 1);
        execl(bin, bin, "--no-config", file, (char *)NULL);
        _exit(127);
    }
}

/* wait for output, then read until the terminal is quiet for quiet_ms */
static size_t ui_read(int first_ms, int quiet_ms, uint64_t *first_at)
{
    size_t total = 0;
    int wait = first_ms;
    for (;;) {
        struct pollfd pf = {g_pt, POLLIN, 0};
        if (poll(&pf, 1, wait) <= 0)
            return total;
        char b[65536];
        ssize_t r = read(g_pt, b, sizeof b);
        if (r <= 0)
            return total;
        if (!total && first_at)
            *first_at = mono_ns();
        total += (size_t)r;
        wait = quiet_ms;
    }
}

static void measure_ui(const char *bin, const char *root)
{
    char file[1200], state[1200];
    snprintf(file, sizeof file, "%s/kansio 3/muistio 3.md", root);
    snprintf(state, sizeof state, "%s/.state", root);
    uint64_t t0 = mono_ns(), at = 0;
    ui_start(bin, file, state);
    for (char seen[65536]; !at;) { /* the status line is drawn last */
        struct pollfd pf = {g_pt, POLLIN, 0};
        if (poll(&pf, 1, 5000) <= 0)
            break;
        ssize_t r = read(g_pt, seen, sizeof seen);
        if (r <= 0)
            break;
        if (memmem(seen, (size_t)r, "rivi ", 5))
            at = mono_ns();
    }
    printf("first frame  %8.1f ms\n", (double)(at - t0) / 1e6);
    usleep(1500000); /* the index is ready */
    ui_read(50, 50, NULL);

    uint64_t sum = 0, worst = 0;
    size_t bytes = 0;
    int n = 200;
    for (int i = 0; i < n; i++) {
        uint64_t t = mono_ns(), got = 0;
        (void)!write(g_pt, "x", 1);
        bytes += ui_read(1000, 2, &got);
        uint64_t d = got - t;
        sum += d;
        if (d > worst)
            worst = d;
    }
    printf("typing       %8.3f ms per key (worst %.3f), %zu B per key\n", (double)sum / n / 1e6, (double)worst / 1e6, bytes / (size_t)n);
    bytes = 0;
    for (int i = 0; i < n; i++) {
        (void)!write(g_pt, i % 2 ? "\x1b[C" : "\x1b[D", 3);
        bytes += ui_read(1000, 2, NULL);
    }
    printf("arrow key    %8zu B per key\n", bytes / (size_t)n);
    bytes = 0;
    for (int i = 0; i < 20; i++) {
        (void)!write(g_pt, i % 2 ? "\x1b[5~" : "\x1b[6~", 4);
        bytes += ui_read(1000, 2, NULL);
    }
    printf("page key     %8zu B per key\n", bytes / 20);
    t0 = mono_ns();
    (void)!write(g_pt, "\x1b" "f", 2);
    ui_read(1000, 5, NULL);
    (void)!write(g_pt, "zzzz", 4);
    ui_read(5000, 400, &at);
    (void)!write(g_pt, "\x1b", 1);
    ui_read(200, 50, NULL);
    (void)!write(g_pt, "\x11", 1);
    ui_read(3000, 200, NULL);
    kill(g_pid, SIGTERM);
    waitpid(g_pid, NULL, 0);
    close(g_pt);
}

int main(int argc, char **argv)
{
    int n = argc > 1 ? atoi(argv[1]) : 10000;
    const char *base = getenv("TMPDIR");
    char root[1024], p[1200];
    snprintf(root, sizeof root, "%s/dcnotes-bench-XXXXXX", base && *base ? base : "/tmp");
    if (!mkdtemp(root)) {
        perror("mkdtemp");
        return 2;
    }
    snprintf(p, sizeof p, "%s/.obsidian", root); /* so that the program sees a vault */
    mkdir(p, 0777);
    srand(42);
    uint64_t bytes = 0;
    for (int d = 0; d < 100; d++) {
        snprintf(p, sizeof p, "%s/kansio %d", root, d);
        mkdir(p, 0777);
    }
    for (int i = 0; i < n; i++) {
        snprintf(p, sizeof p, "%s/kansio %d/muistio %d.md", root, i % 100, i);
        FILE *f = fopen(p, "w");
        if (!f) {
            perror(p);
            return 2;
        }
        fprintf(f, "---\ntags: [aihe%d, yleinen]\naliases: [nimi %d]\n---\n# Otsikko %d\n\n", i % 50, i, i);
        for (int k = 0; k < 40; k++) /* about 4 KiB with 20 links */
            fprintf(f, "Lorem ipsum dolor sit amet **consectetur** adipiscing elit, sed do %s\n",
                    k % 2 ? "eiusmod tempor" : "");
        for (int k = 0; k < 20; k++)
            fprintf(f, "- katso [[muistio %d]] #aihe%d\n", rand() % n, k);
        bytes += (uint64_t)ftell(f);
        fclose(f);
    }
    printf("%d notes, %.1f MiB\n", n, (double)bytes / 1048576.0);

    long r0 = rss_kib();
    vault_t v;
    if (vault_open(&v, root, 1) != 0) {
        perror("vault_open");
        return 2;
    }
    uint64_t t = mono_ns();
    int slices = 0;
    while (vault_step(&v, 8 * NS_PER_MS))
        slices++;
    double first = ms_since(t);
    long r1 = rss_kib();
    printf("first walk   %8.1f ms (%d slices)\n", first, slices);
    printf("memory       %8.0f B per note (rss %ld -> %ld KiB, %s watches)\n",
           (double)(r1 - r0) * 1024.0 / n, r0, r1, v.w.limited ? "out of" : "with");

    t = mono_ns();
    vault_rescan(&v);
    while (vault_step(&v, NS_PER_SEC)) {
    }
    printf("rescan       %8.1f ms\n", ms_since(t));

    index_t *ix = &v.ix;
    uint32_t me = idx_find(ix, "kansio 7/muistio 7.md");
    t = mono_ns();
    size_t back = 0;
    for (uint32_t i = 0; i < ix->nnotes; i++)
        for (uint32_t k = 0; k < ix->notes[i].nlinks; k++)
            back += idx_resolve(ix, ix->notes[i].links[k].target, i) == me;
    printf("backlinks    %8.3f ms (cold, %zu found)\n", ms_since(t), back);
    t = mono_ns();
    back = 0;
    for (uint32_t i = 0; i < ix->nnotes; i++)
        for (uint32_t k = 0; k < ix->notes[i].nlinks; k++)
            back += idx_resolve(ix, ix->notes[i].links[k].target, i) == me;
    printf("backlinks    %8.3f ms (cached)\n", ms_since(t));

    sw_item_t it[48];
    static const char *const Q[] = {"", "m", "muistio 77", "ms7", "zzzz"};
    for (size_t i = 0; i < ARRAY_LEN(Q); i++) {
        t = mono_ns();
        int found = sw_search(ix, Q[i], strlen(Q[i]), NULL, 0, it, 48);
        printf("switcher     %8.3f ms ('%s', %d shown)\n", ms_since(t), Q[i], found);
    }

    /* searching every file for something that is not there */
    app_t *a = calloc(1, sizeof *a);
    a->v = &v;
    a->solo.fd = -1;
    t = mono_ns();
    views_open(a, LV_SEARCH);
    views_search(a, "zzzzqq", 6);
    while (a->lv.running)
        views_step(a, NS_PER_SEC);
    printf("vault search %8.1f ms (word not found)\n", ms_since(t));
    t = mono_ns();
    views_open(a, LV_SEARCH);
    views_search(a, "tag:aihe7", 9);
    while (a->lv.running)
        views_step(a, NS_PER_SEC);
    printf("tag search   %8.3f ms (%zu found)\n", ms_since(t), a->lv.nvis);
    views_free(a);
    free(a);

    /* the cost of forking this process for a save */
    buf_t b;
    memset(&b, 0, sizeof b);
    buf_load(&b, "x", 1);
    char sp[1200];
    snprintf(sp, sizeof sp, "%s/kansio 1/saved.md", root);
    fid_t f;
    uint64_t fsum = 0, tsum = 0;
    for (int i = 0; i < 50; i++) {
        save_stat(sp, &f);
        if (f.exists)
            save_hash_file(sp, &f.hash);
        save_job_t j;
        save_res_t r;
        uint64_t t1 = mono_ns();
        if (save_start(&j, &b, sp, &f, 0, "", 0) != 0)
            break;
        fsum += mono_ns() - t1;
        save_wait(&j, &r);
        tsum += mono_ns() - t1;
    }
    printf("fork, save   %8.3f ms, %.3f ms whole (rss %ld KiB)\n", (double)fsum / 50 / 1e6, (double)tsum / 50 / 1e6, rss_kib());
    buf_free(&b);

    /* one enormous line on screen */
    size_t big = 8u << 20;
    char *bt = malloc(big);
    memset(bt, 'a', big);
    for (size_t i = 7; i < big; i += 8)
        bt[i] = ' ';
    ed_t e;
    memset(&e, 0, sizeof e);
    e.width = 100;
    e.tab = 4;
    ed_load(&e, bt, big);
    free(bt);
    t = mono_ns();
    ed_view(&e, 0);
    printf("8 MiB line   %8.1f ms per frame\n", ms_since(t));
    ed_free(&e);

    vault_close(&v);
    if (argc > 2)
        measure_ui(argv[2], root);
    snprintf(p, sizeof p, "rm -rf '%s'", root);
    (void)!system(p);
    return 0;
}
