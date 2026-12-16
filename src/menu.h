/* menu.h - the Esc menu: what can be done right here */
#ifndef DN_MENU_H
#define DN_MENU_H

#include "app.h"
#include "input.h"

int  menu_open(app_t *a);   /* 0 = the window is too small for it */
/* 1 = the menu is closed and *out is to be handled as if it had been typed */
int  menu_key(app_t *a, const kev_t *k, kev_t *out);
void menu_sync(app_t *a);   /* before drawing: the state may have changed under it */
/* where the box is drawn, borders included; 0 = no menu */
int  menu_box(const app_t *a, int *x, int *y, int *w, int *h);

#endif
