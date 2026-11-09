/* cli.h - command line and configuration file */
#ifndef DN_CLI_H
#define DN_CLI_H

#include <stddef.h>
#include <stdint.h>

#define DCNOTES_VERSION "0.1.0"

typedef struct {
    const char *file;
    const char *config;     /* --config FILE                     */
    int         no_config, no_colors, ascii, no_mouse, no_preview;
    int         theme;      /* index, -1 = default               */
    int         text_width, tab_width;
    int         clipboard;  /* CLIP_* (clip.h)                   */
    char        copy_command[512];
    char        vault[512];
    char        daily_folder[256], daily_format[64], daily_template[256], templates_folder[256];
    int         no_file_panel, left_width, right_width;
    int         dump_links, json, dot;
    const char *cmd, *arg1, *arg2;     /* a batch command and its arguments */
    const char *vault_arg;             /* --vault DIR                       */
    uint64_t    clip_max;
    unsigned    set;        /* options given on the command line */
} config_t;

enum { CLI_RUN, CLI_HELP, CLI_VERSION, CLI_ERROR };

int         cli_parse(int argc, char **argv, config_t *c, char *err, size_t cap);
const char *cli_usage(void);

/* Merge a configuration file (`key = value` lines); command line options
 * win.  path NULL = the default file, which may be missing.  0, or -1. */
int         cli_config(config_t *c, const char *path, char *err, size_t cap);

/* Set `key = value` in the configuration file (NULL = the default one),
 * replacing the file atomically.  Everything else in it stays.  0, or -1. */
int         cli_config_save(const char *path, const char *key, const char *value, char *err, size_t cap);

/* A vault may come from someone else, so <vault>/.dcnotes/config can only
 * set where daily notes and templates are.  Anything else in it is ignored. */
void        cli_vault_config(config_t *c, const char *path);

#endif
