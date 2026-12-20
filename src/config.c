#include "config.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <pwd.h>
#include <unistd.h>
#endif

void termo_config_defaults(TermoConfig *c) {
  memset(c, 0, sizeof(*c));
  c->font_size = 15.0f;
  snprintf(c->font_family, sizeof(c->font_family), "%s",
           "JetBrainsMono Nerd Font Mono");
  c->theme = TERMO_THEME_DARK;
  c->scrollback_lines = 10000;
  c->scrollback_bytes = 10u * 1024u * 1024u;
  c->option_as_alt = TERMO_OPTION_AS_ALT_FALSE;
  c->startup = TERMO_STARTUP_AUTO;
}

bool termo_config_default_path(char *path, size_t cap) {
  const char *xdg = getenv("XDG_CONFIG_HOME");
  if (xdg && xdg[0]) {
    int n = snprintf(path, cap, "%s/termo/config", xdg);
    return n > 0 && (size_t)n < cap;
  }
  const char *home = getenv("HOME");
  if (!home || !home[0]) {
    const char *profile = getenv("USERPROFILE");
    if (profile && profile[0]) {
      home = profile;
    } else {
#ifndef _WIN32
      struct passwd *pw = getpwuid(getuid());
      if (!pw || !pw->pw_dir || !pw->pw_dir[0]) return false;
      home = pw->pw_dir;
#else
      return false;
#endif
    }
  }
  int n = snprintf(path, cap, "%s/.config/termo/config", home);
  return n > 0 && (size_t)n < cap;
}

static char *trim(char *s) {
  while (*s && isspace((unsigned char)*s)) s++;
  char *end = s + strlen(s);
  while (end > s && isspace((unsigned char)end[-1])) end--;
  *end = '\0';
  return s;
}

static bool unquote(char *s) {
  size_t n = strlen(s);
  if (n >= 2 && (s[0] == '"' || s[0] == '\'') && s[n - 1] == s[0]) {
    memmove(s, s + 1, n - 2);
    s[n - 2] = '\0';
    return true;
  }
  return false;
}

static bool parse_size(const char *value, size_t *out) {
  if (!value[0] || value[0] == '-') return false;
  errno = 0;
  char *end = NULL;
  unsigned long long v = strtoull(value, &end, 10);
  if (errno || !end || *end != '\0') return false;
  if (v > (unsigned long long)SIZE_MAX) return false;
  *out = (size_t)v;
  return true;
}

static bool parse_float(const char *value, float *out) {
  if (!value[0]) return false;
  errno = 0;
  char *end = NULL;
  float v = strtof(value, &end);
  if (errno || !end || *end != '\0' || !(v >= 1.0f && v <= 200.0f)) return false;
  *out = v;
  return true;
}

static bool set_string(char *dst, size_t cap, const char *value) {
  size_t n = strlen(value);
  if (n == 0 || n >= cap) return false;
  memcpy(dst, value, n + 1);
  return true;
}

bool termo_config_parse_line(TermoConfig *c, const char *raw, int line_no,
                             char *err, size_t err_cap) {
  char buf[2048];
  if (strlen(raw) >= sizeof(buf)) {
    snprintf(err, err_cap, "config line %d: line too long", line_no);
    return false;
  }
  strcpy(buf, raw);
  char *hash = strchr(buf, '#');
  if (hash) *hash = '\0';
  char *line = trim(buf);
  if (!line[0]) return true;

  char *eq = strchr(line, '=');
  if (!eq) {
    snprintf(err, err_cap, "config line %d: expected key = value", line_no);
    return false;
  }
  *eq = '\0';
  char *key = trim(line);
  char *value = trim(eq + 1);
  if (!key[0] || !value[0]) {
    snprintf(err, err_cap, "config line %d: empty key or value", line_no);
    return false;
  }
  unquote(value);

  if (strcmp(key, "font_family") == 0) {
    if (!set_string(c->font_family, sizeof(c->font_family), value)) {
      snprintf(err, err_cap, "config line %d: invalid font_family", line_no);
      return false;
    }
  } else if (strcmp(key, "font_path") == 0) {
    if (!set_string(c->font_path, sizeof(c->font_path), value)) {
      snprintf(err, err_cap, "config line %d: invalid font_path", line_no);
      return false;
    }
  } else if (strcmp(key, "font_size") == 0) {
    if (!parse_float(value, &c->font_size)) {
      snprintf(err, err_cap, "config line %d: font_size must be 1..200", line_no);
      return false;
    }
  } else if (strcmp(key, "theme") == 0) {
    if (strcmp(value, "dark") == 0) {
      c->theme = TERMO_THEME_DARK;
    } else if (strcmp(value, "light") == 0) {
      c->theme = TERMO_THEME_LIGHT;
    } else {
      snprintf(err, err_cap, "config line %d: theme must be dark or light",
               line_no);
      return false;
    }
  } else if (strcmp(key, "scrollback_lines") == 0) {
    if (!parse_size(value, &c->scrollback_lines)) {
      snprintf(err, err_cap, "config line %d: invalid scrollback_lines", line_no);
      return false;
    }
  } else if (strcmp(key, "scrollback_bytes") == 0) {
    if (!parse_size(value, &c->scrollback_bytes)) {
      snprintf(err, err_cap, "config line %d: invalid scrollback_bytes", line_no);
      return false;
    }
  } else if (strcmp(key, "shell") == 0) {
    if (!set_string(c->shell, sizeof(c->shell), value)) {
      snprintf(err, err_cap, "config line %d: invalid shell", line_no);
      return false;
    }
  } else if (strcmp(key, "option_as_alt") == 0) {
    if (strcmp(value, "false") == 0) {
      c->option_as_alt = TERMO_OPTION_AS_ALT_FALSE;
    } else if (strcmp(value, "true") == 0) {
      c->option_as_alt = TERMO_OPTION_AS_ALT_TRUE;
    } else if (strcmp(value, "left") == 0) {
      c->option_as_alt = TERMO_OPTION_AS_ALT_LEFT;
    } else if (strcmp(value, "right") == 0) {
      c->option_as_alt = TERMO_OPTION_AS_ALT_RIGHT;
    } else {
      snprintf(err, err_cap,
               "config line %d: option_as_alt must be false, true, left, right",
               line_no);
      return false;
    }
  } else if (strcmp(key, "startup") == 0) {
    if (strcmp(value, "auto") == 0) {
      c->startup = TERMO_STARTUP_AUTO;
    } else if (strcmp(value, "shell") == 0) {
      c->startup = TERMO_STARTUP_SHELL;
    } else if (strcmp(value, "tmux") == 0) {
      c->startup = TERMO_STARTUP_TMUX;
    } else {
      snprintf(err, err_cap,
               "config line %d: startup must be auto, shell or tmux", line_no);
      return false;
    }
  } else {
    snprintf(err, err_cap, "config line %d: unknown key '%s'", line_no, key);
    return false;
  }
  return true;
}

bool termo_config_load(TermoConfig *c, const char *path, char *err,
                       size_t err_cap) {
  FILE *f = fopen(path, "r");
  if (!f) {
    if (errno == ENOENT) return true;
    snprintf(err, err_cap, "cannot open %s: %s", path, strerror(errno));
    return false;
  }
  char line[2048];
  int line_no = 0;
  bool ok = true;
  while (fgets(line, sizeof(line), f)) {
    line_no++;
    if (!termo_config_parse_line(c, line, line_no, err, err_cap)) {
      ok = false;
      break;
    }
  }
  if (ok && ferror(f)) {
    snprintf(err, err_cap, "error reading %s", path);
    ok = false;
  }
  fclose(f);
  return ok;
}
