/* ops.h - changes that touch several files: renaming and deleting notes */
#ifndef DN_OPS_H
#define DN_OPS_H

#include "app.h"

typedef struct {
    int sources;  /* files that link to the note */
    int links;    /* links to rewrite            */
} ops_plan_t;

/* the note's vault path after the rename, or -1 if the name cannot be used */
int ops_new_path(const app_t *a, const char *old_rel, const char *name, size_t n, char *out, size_t cap);

/* What a rename would touch, from the index.  0, or -1 (no such note). */
int ops_plan(app_t *a, const char *old_rel, ops_plan_t *p);

/* Rewrite every link and then rename the file.  Files that could not be
 * updated are listed in failed, one per line, and the rename still goes
 * ahead: what is left is visible as broken links.  0, or -1 with err set and
 * nothing changed. */
int ops_rename(app_t *a, const char *old_rel, const char *new_rel, sbuf_t *failed, char *err, size_t cap);

/* Move a note to .trash in the vault.  0, or -1 with err set. */
int ops_delete(app_t *a, const char *rel, char *err, size_t cap);

#endif
