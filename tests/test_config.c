#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
      exit(1);                                                               \
    }                                                                        \
  } while (0)

int main(void) {
  TermoConfig c;
  char err[256];
  termo_config_defaults(&c);
  CHECK(c.font_size == 15.0f);
  CHECK(strcmp(c.font_family, "JetBrainsMono Nerd Font Mono") == 0);
  CHECK(c.theme == TERMO_THEME_DARK);
  CHECK(c.scrollback_lines == 10000);
  CHECK(c.scrollback_bytes == 10u * 1024u * 1024u);
  CHECK(c.option_as_alt == TERMO_OPTION_AS_ALT_FALSE);
  CHECK(c.startup == TERMO_STARTUP_AUTO);

  CHECK(termo_config_parse_line(&c, "theme = light # comment\n", 1, err,
                                sizeof(err)));
  CHECK(c.theme == TERMO_THEME_LIGHT);
  CHECK(termo_config_parse_line(&c, "font_size = 16.5", 2, err, sizeof(err)));
  CHECK(c.font_size == 16.5f);
  CHECK(termo_config_parse_line(&c, "font_family = \"Fira Code\"", 3, err,
                                sizeof(err)));
  CHECK(strcmp(c.font_family, "Fira Code") == 0);
  CHECK(termo_config_parse_line(&c, "scrollback_lines = 500", 4, err,
                                sizeof(err)));
  CHECK(c.scrollback_lines == 500);
  CHECK(termo_config_parse_line(&c, "scrollback_bytes = 2048", 5, err,
                                sizeof(err)));
  CHECK(c.scrollback_bytes == 2048);
  CHECK(termo_config_parse_line(&c, "option_as_alt = true", 6, err,
                                sizeof(err)));
  CHECK(c.option_as_alt == TERMO_OPTION_AS_ALT_TRUE);
  CHECK(termo_config_parse_line(&c, "startup = tmux", 6, err, sizeof(err)));
  CHECK(c.startup == TERMO_STARTUP_TMUX);
  CHECK(termo_config_parse_line(&c, "startup = shell", 6, err, sizeof(err)));
  CHECK(c.startup == TERMO_STARTUP_SHELL);
  CHECK(termo_config_parse_line(&c, "startup = auto", 6, err, sizeof(err)));
  CHECK(c.startup == TERMO_STARTUP_AUTO);
  CHECK(!termo_config_parse_line(&c, "startup = nope", 6, err, sizeof(err)));
  CHECK(termo_config_parse_line(&c, "  # only a comment\n", 7, err,
                                sizeof(err)));
  CHECK(termo_config_parse_line(&c, "\n", 8, err, sizeof(err)));

  CHECK(!termo_config_parse_line(&c, "unknown = 1", 9, err, sizeof(err)));
  CHECK(strstr(err, "unknown key") != NULL);
  CHECK(!termo_config_parse_line(&c, "font_size = 0", 10, err, sizeof(err)));
  CHECK(!termo_config_parse_line(&c, "theme = blue", 11, err, sizeof(err)));
  CHECK(!termo_config_parse_line(&c, "no equals sign", 12, err, sizeof(err)));
  CHECK(!termo_config_parse_line(&c, "scrollback_lines = -1", 13, err,
                                 sizeof(err)));
  CHECK(c.font_size == 16.5f);
  CHECK(c.theme == TERMO_THEME_LIGHT);

  char path[1024];
  if (termo_config_default_path(path, sizeof(path))) CHECK(strstr(path, "config") != NULL);
  printf("test_config: ok\n");
  return 0;
}
