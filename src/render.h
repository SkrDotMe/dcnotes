/* render.h - drawing the screen */
#ifndef DN_RENDER_H
#define DN_RENDER_H

#include "app.h"

void render_frame(app_t *a);
void render_invalidate(int clear);
void render_free(void);

#endif
