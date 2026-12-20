#ifndef TERMO_CONFIG_H
#define TERMO_CONFIG_H

#include <stdbool.h>
#include <stddef.h>

#define TERMO_NAME "termo"
#define TERMO_VERSION "0.1.0"

typedef enum {
  TERMO_THEME_DARK = 0,
  TERMO_THEME_LIGHT = 1,
} TermoTheme;

typedef enum {
  TERMO_OPTION_AS_ALT_FALSE = 0,
  TERMO_OPTION_AS_ALT_TRUE = 1,
  TERMO_OPTION_AS_ALT_LEFT = 2,
  TERMO_OPTION_AS_ALT_RIGHT = 3,
} TermoOptionAsAlt;

typedef enum {
  TERMO_STARTUP_AUTO = 0,  /* tmux on macOS app launch, shell elsewhere */
  TERMO_STARTUP_SHELL = 1, /* always start the configured login shell */
  TERMO_STARTUP_TMUX = 2,  /* tmux attach, or new-session if none exists */
} TermoStartup;

typedef struct {
  float font_size;
  char font_family[64];
  char font_path[1024];
  TermoTheme theme;
  size_t scrollback_lines;
  size_t scrollback_bytes;
  char shell[512];
  TermoOptionAsAlt option_as_alt;
  TermoStartup startup;
} TermoConfig;

void termo_config_defaults(TermoConfig *config);

/* Fill path with the default config path. Returns false if no home could be
 * determined. */
bool termo_config_default_path(char *path, size_t cap);

/* Parse one "key = value" line. Exposed for tests. Returns false and fills err
 * on error. */
bool termo_config_parse_line(TermoConfig *config, const char *line, int line_no,
                             char *err, size_t err_cap);

/* Load a config file. A missing file is not an error. Returns false and fills
 * err on parse/I/O error. */
bool termo_config_load(TermoConfig *config, const char *path, char *err,
                       size_t err_cap);

#endif
