/* cli.c - command line and configuration file */
#include "cli.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "clip.h"
#include "theme.h"

enum { SET_THEME = 1, SET_WIDTH = 2, SET_TAB = 4, SET_MOUSE = 8, SET_PREVIEW = 16 };

const char *cli_usage(void)
{
    return "Usage: dcnotes [OPTIONS] [VAULT | FILE]\n"
           "       dcnotes [--vault DIR] [--json] COMMAND ...\n"
           "\n"
           "A light Markdown notes editor for the terminal.  Saves automatically.\n"
           "Without arguments: the vault you are in, or else the default vault,\n"
           "~/.local/share/dcnotes (the setting 'vault = DIR' changes it).\n"
           "\n"
           "Options:\n"
           "  --theme NAME       colour theme\n"
           "  --text-width N     widest text column (default 100)\n"
           "  --tab-width N      tab stop (default 4)\n"
           "  --no-preview       show the Markdown source (Alt-p switches)\n"
           "  --dump-links       print the links and tags of the vault as JSON and exit\n"
           "  --no-mouse         leave the mouse to the terminal\n"
           "  --no-colors        no colours\n"
           "  --ascii            ASCII output only\n"
           "  --vault DIR        the vault for a command\n"
           "  --json             commands print JSON\n"
           "  --config FILE      configuration file\n"
           "  --no-config        do not read the configuration file\n"
           "  -h, --help         this help\n"
           "  -V, --version      version\n"
           "\n"
           "Commands (a file of the same name wins; write ./tags to be sure):\n"
           "  new NAME | daily | rename NOTE NAME\n"
           "  search QUERY | backlinks NOTE | tags | orphans | broken\n"
           "  graph --dot | check (exit status 1 if links are broken or names repeat)\n"
           "\n"
           "Keys:  Esc menu of what you can do here   Alt-h or F1 guide\n"
           "       Ctrl-S save now   Ctrl-Q quit   Ctrl-Z undo   Ctrl-Y redo\n"
           "       Ctrl-A all   Ctrl-C copy   Ctrl-X cut   Ctrl-V paste (internal)\n"
           "       Alt-w next pane   Alt-, narrower   Alt-. wider\n"
           "       Ctrl-O open note   Ctrl-N new note   Ctrl-] or Alt-Enter follow link\n"
           "       Alt-Left / Alt-Right history   Alt-t files   Alt-b links\n"
           "       Ctrl-P commands   Ctrl-F find   Ctrl-R replace   Alt-f search vault\n"
           "       Alt-o outline   Alt-g neighbours   Alt-d daily note   Alt-r rename   Alt-e read\n"
           "       Alt-x task   Alt-i italic   Alt-m bold   Tab / Shift-Tab indent\n";
}

static int to_int(const char *s, int lo, int hi, int *out)
{
    char *e;
    errno = 0;
    long v = strtol(s, &e, 10);
    if (errno || e == s || *e || v < lo || v > hi)
        return -1;
    *out = (int)v;
    return 0;
}

static int is_command(const char *a)
{
    static const char *const CMD[] = {"new", "daily", "search", "backlinks", "tags", "orphans", "broken", "graph", "check", "rename"};
    for (size_t i = 0; i < sizeof CMD / sizeof CMD[0]; i++)
        if (!strcmp(a, CMD[i]))
            return 1;
    return 0;
}

int cli_parse(int argc, char **argv, config_t *c, char *err, size_t cap)
{
    c->theme = -1;
    c->text_width = 100;
    c->tab_width = 4;
    c->clip_max = 1u << 20;
    snprintf(c->daily_format, sizeof c->daily_format, "%%Y-%%m-%%d");
    snprintf(c->templates_folder, sizeof c->templates_folder, "Templates");
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        int more = i + 1 < argc;
        if (!strcmp(a, "-h") || !strcmp(a, "--help"))
            return CLI_HELP;
        if (!strcmp(a, "-V") || !strcmp(a, "--version"))
            return CLI_VERSION;
        if (!strcmp(a, "--no-mouse")) {
            c->no_mouse = 1;
            c->set |= SET_MOUSE;
        } else if (!strcmp(a, "--no-preview")) {
            c->no_preview = 1;
            c->set |= SET_PREVIEW;
        } else if (!strcmp(a, "--json")) {
            c->json = 1;
        } else if (!strcmp(a, "--dot")) {
            c->dot = 1;
        } else if (!strcmp(a, "--vault") && more) {
            c->vault_arg = argv[++i];
        } else if (!strcmp(a, "--dump-links")) {
            c->dump_links = 1;
        } else if (!strcmp(a, "--no-colors")) {
            c->no_colors = 1;
        } else if (!strcmp(a, "--ascii")) {
            c->ascii = 1;
        } else if (!strcmp(a, "--no-config")) {
            c->no_config = 1;
        } else if (!strcmp(a, "--config") && more) {
            c->config = argv[++i];
        } else if (!strcmp(a, "--theme") && more) {
            c->theme = theme_find(argv[++i]);
            c->set |= SET_THEME;
            if (c->theme < 0) {
                snprintf(err, cap, "unknown theme '%.60s' (%s)", argv[i], theme_names());
                return CLI_ERROR;
            }
        } else if (!strcmp(a, "--text-width") && more) {
            c->set |= SET_WIDTH;
            if (to_int(argv[++i], 10, 10000, &c->text_width) != 0) {
                snprintf(err, cap, "bad --text-width");
                return CLI_ERROR;
            }
        } else if (!strcmp(a, "--tab-width") && more) {
            c->set |= SET_TAB;
            if (to_int(argv[++i], 1, 16, &c->tab_width) != 0) {
                snprintf(err, cap, "bad --tab-width");
                return CLI_ERROR;
            }
        } else if (!strcmp(a, "--") && more && !c->file) {
            c->file = argv[++i];
        } else if (a[0] == '-' && a[1]) {
            snprintf(err, cap, "unknown or incomplete option '%.60s'", a);
            return CLI_ERROR;
        } else if (c->cmd) {
            if (!c->arg1)
                c->arg1 = a;
            else if (!c->arg2)
                c->arg2 = a;
            else {
                snprintf(err, cap, "too many arguments");
                return CLI_ERROR;
            }
        } else if (!c->file && is_command(a) && access(a, F_OK) != 0) {
            c->cmd = a;
        } else if (!c->file) {
            c->file = a;
        } else {
            snprintf(err, cap, "only one FILE is accepted");
            return CLI_ERROR;
        }
    }
    return CLI_RUN;
}

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t')
        s++;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = '\0';
    return s;
}

static int apply_vault(config_t *c, const char *k, const char *v)
{
#define S(name, field)                                      \
    if (!strcmp(k, name)) {                                 \
        snprintf(c->field, sizeof c->field, "%s", v);       \
        return 0;                                           \
    }
    S("daily-folder", daily_folder)
    S("daily-format", daily_format)
    S("daily-template", daily_template)
    S("templates-folder", templates_folder)
#undef S
    return -1;
}

static int apply(config_t *c, const char *k, const char *v)
{
    if (apply_vault(c, k, v) == 0)
        return 0;
    int x;
    if (!strcmp(k, "theme")) {
        if (c->set & SET_THEME)
            return 0;
        c->theme = theme_find(v);
        return c->theme < 0 ? -1 : 0;
    }
    if (!strcmp(k, "text-width")) {
        if (c->set & SET_WIDTH)
            return 0;
        return to_int(v, 10, 10000, &c->text_width);
    }
    if (!strcmp(k, "tab-width")) {
        if (c->set & SET_TAB)
            return 0;
        return to_int(v, 1, 16, &c->tab_width);
    }
    if (!strcmp(k, "mouse")) {
        if (c->set & SET_MOUSE)
            return 0;
        c->no_mouse = !strcmp(v, "off") || !strcmp(v, "no");
        return 0;
    }
    if (!strcmp(k, "file-panel")) {
        c->no_file_panel = !strcmp(v, "off") || !strcmp(v, "no");
        return 0;
    }
    if (!strcmp(k, "left-width"))
        return to_int(v, 16, 500, &c->left_width);
    if (!strcmp(k, "right-width"))
        return to_int(v, 16, 500, &c->right_width);
    if (!strcmp(k, "preview")) {
        if (c->set & SET_PREVIEW)
            return 0;
        c->no_preview = !strcmp(v, "off") || !strcmp(v, "no");
        return 0;
    }
    if (!strcmp(k, "clipboard")) {
        c->clipboard = clip_mode_find(v);
        if (c->clipboard < 0) {
            c->clipboard = 0;
            return -1;
        }
        return 0;
    }
    if (!strcmp(k, "vault")) {
        snprintf(c->vault, sizeof c->vault, "%s", v);
        return 0;
    }
    if (!strcmp(k, "copy-command")) {
        snprintf(c->copy_command, sizeof c->copy_command, "%s", v);
        return 0;
    }
    if (!strcmp(k, "clip-max")) {
        if (to_int(v, 0, INT_MAX, &x) != 0)
            return -1;
        c->clip_max = (uint64_t)x;
        return 0;
    }
    return -1;
}

int cli_config(config_t *c, const char *path, char *err, size_t cap)
{
    char def[PATH_MAX];
    int required = path != NULL;
    if (!path) {
        const char *x = getenv("XDG_CONFIG_HOME"), *h = getenv("HOME");
        if (x && x[0] == '/')
            snprintf(def, sizeof def, "%.4000s/dcnotes/config", x);
        else if (h && h[0] == '/')
            snprintf(def, sizeof def, "%.4000s/.config/dcnotes/config", h);
        else
            return 0;
        path = def;
    }
    FILE *f = fopen(path, "r");
    if (!f) {
        if (!required && errno == ENOENT)
            return 0;
        snprintf(err, cap, "cannot read %.200s: %s", path, strerror(errno));
        return -1;
    }
    char line[1024];
    int no = 0, rc = 0;
    while (fgets(line, sizeof line, f)) {
        no++;
        char *s = trim(line);
        if (!*s || *s == '#')
            continue;
        char *eq = strchr(s, '=');
        if (eq)
            *eq = '\0';
        if (!eq || apply(c, trim(s), trim(eq + 1)) != 0) {
            snprintf(err, cap, "%.200s:%d: bad setting '%.60s'", path, no, trim(s));
            rc = -1;
            break;
        }
    }
    fclose(f);
    return rc;
}

void cli_vault_config(config_t *c, const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        char *s = trim(line), *eq = strchr(s, '=');
        if (*s == '#' || !eq)
            continue;
        *eq = '\0';
        (void)apply_vault(c, trim(s), trim(eq + 1));
    }
    fclose(f);
}

static int default_path(char *out, size_t cap)
{
    const char *x = getenv("XDG_CONFIG_HOME"), *h = getenv("HOME");
    if (x && x[0] == '/')
        snprintf(out, cap, "%.4000s/dcnotes/config", x);
    else if (h && h[0] == '/')
        snprintf(out, cap, "%.4000s/.config/dcnotes/config", h);
    else
        return -1;
    return 0;
}

int cli_config_save(const char *path, const char *key, const char *value, char *err, size_t cap)
{
    char def[PATH_MAX], tmp[PATH_MAX + 32];
    if (!path) {
        if (default_path(def, sizeof def) != 0) {
            snprintf(err, cap, "no place for the configuration file");
            return -1;
        }
        for (char *s = strchr(def + 1, '/'); s; s = strchr(s + 1, '/')) {
            *s = '\0';
            (void)!mkdir(def, 0777);
            *s = '/';
        }
        path = def;
    }
    FILE *in = fopen(path, "r");
    snprintf(tmp, sizeof tmp, "%s.dcnotes-new", path);
    FILE *out = fopen(tmp, "w");
    if (!out) {
        if (in)
            fclose(in);
        snprintf(err, cap, "%.200s: %s", tmp, strerror(errno));
        return -1;
    }
    char line[1024];
    int done = 0;
    size_t kl = strlen(key);
    while (in && fgets(line, sizeof line, in)) {
        char *s = line;
        while (*s == ' ' || *s == '\t')
            s++;
        char *e = s + (strncmp(s, key, kl) ? 0 : kl);
        while (e != s && (*e == ' ' || *e == '\t'))
            e++;
        if (e != s && *e == '=') {
            if (!done)
                fprintf(out, "%s = %s\n", key, value);
            done = 1;
        } else {
            fputs(line, out);
        }
    }
    if (!done)
        fprintf(out, "%s = %s\n", key, value);
    if (in)
        fclose(in);
    int bad = ferror(out) || fflush(out) != 0 || fsync(fileno(out)) != 0;
    bad |= fclose(out) != 0;
    if (bad || rename(tmp, path) != 0) {
        snprintf(err, cap, "%.200s: %s", path, strerror(errno));
        unlink(tmp);
        return -1;
    }
    return 0;
}
