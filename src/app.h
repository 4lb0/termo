#ifndef TERMO_APP_H
#define TERMO_APP_H

#include "config.h"

#include <stdbool.h>
#include <stddef.h>

/* Run the terminal UI. command_argv is NULL to launch the configured shell.
 * Returns the process exit status (0 on clean shutdown). */
int termo_app_run(const TermoConfig *config, const char *const command_argv[],
                  char *err, size_t err_cap);

#endif
