/* batch.h - work without a terminal */
#ifndef DN_BATCH_H
#define DN_BATCH_H

#include "cli.h"

int batch_dump_links(const char *root);                   /* an exit status */
int batch_run(const config_t *cfg, const char *root);     /* cfg->cmd       */

#endif
