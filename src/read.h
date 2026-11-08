/* read.h - reading mode: the note laid out once, as finished rows */
#ifndef DN_READ_H
#define DN_READ_H

#include "app.h"

void read_toggle(app_t *a);
void read_sync(app_t *a);              /* lay out again if the note, width or index changed */
int  read_key(app_t *a, int key);      /* 1 = it was a key of this mode */
void read_scroll(app_t *a, int by);
void read_click(app_t *a, int row, int col);
void read_follow(app_t *a);            /* the selected link */
void read_free(app_t *a);

/* the guide is laid out like a note, and scrolls like one */
void guide_toggle(app_t *a);
void guide_key(app_t *a, int key);

#endif
