#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <process.h>
#define TERMO_GETPID _getpid
#else
#include <unistd.h>
#define TERMO_GETPID getpid
#endif

#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
      exit(1);                                                               \
    }                                                                        \
  } while (0)

static bool write_file(const char *path, const char *text) {
  FILE *f = fopen(path, "wb");
  if (!f) return false;
  bool ok = fwrite(text, 1, strlen(text), f) == strlen(text);
  if (fclose(f) != 0) ok = false;
  return ok;
}

static void make_tmp_path(char *path, size_t cap, const char *name) {
  const char *dir = getenv("TMPDIR");
  if (!dir || !dir[0]) dir = getenv("TEMP");
  if (!dir || !dir[0]) dir = "/tmp";
  snprintf(path, cap, "%s/termo-test-%s-%ld.conf", dir, name,
           (long)TERMO_GETPID());
}

int main(void) {
  TermoConfig c;
  char err[256];
  termo_config_defaults(&c);
  CHECK(c.font_size == 15.0f);
  CHECK(strcmp(c.font_family, "JetBrainsMono Nerd Font Mono") == 0);
  CHECK(c.font_path[0] == '\0');
  CHECK(c.shell[0] == '\0');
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
  CHECK(termo_config_parse_line(&c, "font_family = 'JetBrains Mono NL'", 3,
                                err, sizeof(err)));
  CHECK(strcmp(c.font_family, "JetBrains Mono NL") == 0);
  CHECK(termo_config_parse_line(&c, "font_family = a=b", 3, err,
                                sizeof(err)));
  CHECK(strcmp(c.font_family, "a=b") == 0);
  CHECK(termo_config_parse_line(&c, "font_path = /tmp/font.ttf", 4, err,
                                sizeof(err)));
  CHECK(strcmp(c.font_path, "/tmp/font.ttf") == 0);
  CHECK(termo_config_parse_line(&c, "shell = /bin/zsh", 4, err,
                                sizeof(err)));
  CHECK(strcmp(c.shell, "/bin/zsh") == 0);
  CHECK(termo_config_parse_line(&c, "scrollback_lines = 500", 4, err,
                                sizeof(err)));
  CHECK(c.scrollback_lines == 500);
  CHECK(termo_config_parse_line(&c, "scrollback_bytes = 2048", 5, err,
                                sizeof(err)));
  CHECK(c.scrollback_bytes == 2048);
  CHECK(termo_config_parse_line(&c, "scrollback_lines = 0", 5, err,
                                sizeof(err)));
  CHECK(c.scrollback_lines == 0);
  CHECK(termo_config_parse_line(&c, "scrollback_bytes = 0", 5, err,
                                sizeof(err)));
  CHECK(c.scrollback_bytes == 0);
  CHECK(termo_config_parse_line(&c, "option_as_alt = true", 6, err,
                                sizeof(err)));
  CHECK(c.option_as_alt == TERMO_OPTION_AS_ALT_TRUE);
  CHECK(termo_config_parse_line(&c, "option_as_alt = left", 6, err,
                                sizeof(err)));
  CHECK(c.option_as_alt == TERMO_OPTION_AS_ALT_LEFT);
  CHECK(termo_config_parse_line(&c, "option_as_alt = right", 6, err,
                                sizeof(err)));
  CHECK(c.option_as_alt == TERMO_OPTION_AS_ALT_RIGHT);
  CHECK(termo_config_parse_line(&c, "option_as_alt = false", 6, err,
                                sizeof(err)));
  CHECK(c.option_as_alt == TERMO_OPTION_AS_ALT_FALSE);
  CHECK(termo_config_parse_line(&c, "startup = tmux", 6, err, sizeof(err)));
  CHECK(c.startup == TERMO_STARTUP_TMUX);
  CHECK(termo_config_parse_line(&c, "startup = shell", 6, err, sizeof(err)));
  CHECK(c.startup == TERMO_STARTUP_SHELL);
  CHECK(termo_config_parse_line(&c, "startup = auto", 6, err, sizeof(err)));
  CHECK(c.startup == TERMO_STARTUP_AUTO);
  CHECK(!termo_config_parse_line(&c, "startup = nope", 6, err, sizeof(err)));
  CHECK(termo_config_parse_line(&c, "font_size = 1", 6, err, sizeof(err)));
  CHECK(c.font_size == 1.0f);
  CHECK(termo_config_parse_line(&c, "font_size = 200", 6, err, sizeof(err)));
  CHECK(c.font_size == 200.0f);
  CHECK(termo_config_parse_line(&c, "font_size = 16.5", 6, err,
                                sizeof(err)));
  CHECK(termo_config_parse_line(&c, "  # only a comment\n", 7, err,
                                sizeof(err)));
  CHECK(termo_config_parse_line(&c, "\n", 8, err, sizeof(err)));
  CHECK(termo_config_parse_line(&c, "   \r\n", 8, err, sizeof(err)));

  CHECK(!termo_config_parse_line(&c, "unknown = 1", 9, err, sizeof(err)));
  CHECK(strstr(err, "unknown key") != NULL);
  CHECK(strstr(err, "line 9") != NULL);
  CHECK(!termo_config_parse_line(&c, "font_size = 0", 10, err, sizeof(err)));
  CHECK(!termo_config_parse_line(&c, "font_size = 200.1", 10, err,
                                 sizeof(err)));
  CHECK(!termo_config_parse_line(&c, "font_size = nan", 10, err,
                                 sizeof(err)));
  CHECK(!termo_config_parse_line(&c, "font_size = inf", 10, err,
                                 sizeof(err)));
  CHECK(!termo_config_parse_line(&c, "font_size = 12px", 10, err,
                                 sizeof(err)));
  CHECK(!termo_config_parse_line(&c, "font_size = ", 10, err, sizeof(err)));
  CHECK(!termo_config_parse_line(&c, "theme = blue", 11, err, sizeof(err)));
  CHECK(!termo_config_parse_line(&c, "no equals sign", 12, err, sizeof(err)));
  CHECK(strstr(err, "expected key = value") != NULL);
  CHECK(!termo_config_parse_line(&c, " = 1", 12, err, sizeof(err)));
  CHECK(!termo_config_parse_line(&c, "key =", 12, err, sizeof(err)));
  CHECK(!termo_config_parse_line(&c, "scrollback_lines = -1", 13, err,
                                 sizeof(err)));
  CHECK(!termo_config_parse_line(&c, "scrollback_lines = 1x", 13, err,
                                 sizeof(err)));
  CHECK(!termo_config_parse_line(&c,
                                 "scrollback_bytes = 184467440737095516160", 13,
                                 err, sizeof(err)));
  CHECK(!termo_config_parse_line(&c, "option_as_alt = maybe", 13, err,
                                 sizeof(err)));

  char long_value[128];
  memset(long_value, 'a', sizeof(long_value));
  memcpy(long_value, "font_family = ", 14);
  long_value[100] = '\0';
  CHECK(!termo_config_parse_line(&c, long_value, 14, err, sizeof(err)));
  CHECK(strstr(err, "invalid font_family") != NULL);

  char huge_line[2200];
  memset(huge_line, 'x', sizeof(huge_line) - 1);
  huge_line[sizeof(huge_line) - 1] = '\0';
  CHECK(!termo_config_parse_line(&c, huge_line, 15, err, sizeof(err)));
  CHECK(strstr(err, "line too long") != NULL);
  CHECK(c.font_size == 16.5f);
  CHECK(c.theme == TERMO_THEME_LIGHT);

  char path[1024];
  if (termo_config_default_path(path, sizeof(path)))
    CHECK(strstr(path, "config") != NULL);
  CHECK(!termo_config_default_path(path, 4));

#ifndef _WIN32
  {
    const char *old_xdg = getenv("XDG_CONFIG_HOME");
    char *saved_xdg = old_xdg ? strdup(old_xdg) : NULL;
    const char *old_home = getenv("HOME");
    char *saved_home = old_home ? strdup(old_home) : NULL;
    setenv("XDG_CONFIG_HOME", "/custom/xdg", 1);
    CHECK(termo_config_default_path(path, sizeof(path)));
    CHECK(strcmp(path, "/custom/xdg/termo/config") == 0);
    setenv("XDG_CONFIG_HOME", "", 1);
    setenv("HOME", "/custom/home", 1);
    CHECK(termo_config_default_path(path, sizeof(path)));
    CHECK(strcmp(path, "/custom/home/.config/termo/config") == 0);
    unsetenv("XDG_CONFIG_HOME");
    setenv("HOME", "", 1);
    CHECK(termo_config_default_path(path, sizeof(path)));
    if (saved_xdg) {
      setenv("XDG_CONFIG_HOME", saved_xdg, 1);
      free(saved_xdg);
    } else {
      unsetenv("XDG_CONFIG_HOME");
    }
    if (saved_home) {
      setenv("HOME", saved_home, 1);
      free(saved_home);
    } else {
      unsetenv("HOME");
    }
  }
#endif

  char conf[1024];
  make_tmp_path(conf, sizeof(conf), "load");

  /* Missing config files are fine and leave defaults untouched. */
  remove(conf);
  termo_config_defaults(&c);
  CHECK(termo_config_load(&c, conf, err, sizeof(err)));
  CHECK(c.theme == TERMO_THEME_DARK);
  CHECK(c.font_size == 15.0f);

  /* Valid files apply all settings and ignore comments/blank lines. */
  CHECK(write_file(conf, "# comment\n"
                         "theme = light\n"
                         "font_size = 18\n"
                         "font_family = \"JetBrains Mono\"\n"
                         "scrollback_lines = 120\n"
                         "scrollback_bytes = 4096\n"
                         "option_as_alt = left\n"
                         "startup = shell\n"));
  termo_config_defaults(&c);
  CHECK(termo_config_load(&c, conf, err, sizeof(err)));
  CHECK(c.theme == TERMO_THEME_LIGHT);
  CHECK(c.font_size == 18.0f);
  CHECK(strcmp(c.font_family, "JetBrains Mono") == 0);
  CHECK(c.scrollback_lines == 120);
  CHECK(c.scrollback_bytes == 4096);
  CHECK(c.option_as_alt == TERMO_OPTION_AS_ALT_LEFT);
  CHECK(c.startup == TERMO_STARTUP_SHELL);

  /* Malformed files fail with line context. */
  CHECK(write_file(conf, "theme = dark\n"
                         "bogus_key = 1\n"
                         "font_size = 20\n"));
  termo_config_defaults(&c);
  CHECK(!termo_config_load(&c, conf, err, sizeof(err)));
  CHECK(strstr(err, "line 2") != NULL);
  CHECK(strstr(err, "unknown key") != NULL);

  CHECK(write_file(conf, "font_size = 0\n"));
  termo_config_defaults(&c);
  CHECK(!termo_config_load(&c, conf, err, sizeof(err)));
  CHECK(strstr(err, "line 1") != NULL);
  CHECK(strstr(err, "font_size") != NULL);

  CHECK(write_file(conf, "theme = dark"));
  termo_config_defaults(&c);
  CHECK(termo_config_load(&c, conf, err, sizeof(err)));
  CHECK(c.theme == TERMO_THEME_DARK);

  remove(conf);
  printf("test_config: ok\n");
  return 0;
}
