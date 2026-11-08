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
    vault_close(&v);
    snprintf(p, sizeof p, "rm -rf '%s'", root);
    (void)!system(p);
    return 0;
}
