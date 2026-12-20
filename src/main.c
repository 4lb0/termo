#include "app.h"
#include "config.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_usage(FILE *out) {
  fprintf(out,
          "Usage: %s [options] [-- command [args...]]\n"
          "\n"
          "Options:\n"
          "  --config PATH       Config file (default: ~/.config/termo/config)\n"
          "  --theme THEME       dark or light\n"
          "  --font-family NAME  Monospace font family\n"
          "  --font-path PATH    Explicit regular font file\n"
          "  --font-size N       Font size in points\n"
          "  --shell PATH        Shell to launch (default: $SHELL)\n"
          "  --startup MODE      auto, shell or tmux\n"
          "  -e, --              Run the following command instead of a shell\n"
          "  -h, --help          Show this help\n"
          "  --version           Show version\n",
          TERMO_NAME);
}

static bool parse_float_arg(const char *s, float *out) {
  if (!s || !s[0]) return false;
  errno = 0;
  char *end = NULL;
  float v = strtof(s, &end);
  if (errno || !end || *end != '\0' || !(v >= 1.0f && v <= 200.0f))
    return false;
  *out = v;
  return true;
}

static bool set_str(char *dst, size_t cap, const char *src) {
  if (!src || !src[0] || strlen(src) >= cap) return false;
  snprintf(dst, cap, "%s", src);
  return true;
}

int main(int argc, char **argv) {
  TermoConfig config;
  termo_config_defaults(&config);

  char config_path[1024] = {0};
  bool config_path_set = false;
  bool set_font_size = false, set_font_family = false, set_font_path = false;
  bool set_theme = false, set_shell = false, set_startup = false;
  float font_size = config.font_size;
  char font_family[sizeof(config.font_family)] = {0};
  char font_path[sizeof(config.font_path)] = {0};
  char shell[sizeof(config.shell)] = {0};
  TermoTheme theme = config.theme;
  TermoStartup startup = config.startup;

  int i = 1;
  for (; i < argc; i++) {
    const char *a = argv[i];
    if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
      print_usage(stdout);
      return 0;
    }
    if (strcmp(a, "--version") == 0) {
      printf("%s %s\n", TERMO_NAME, TERMO_VERSION);
      return 0;
    }
    if (strcmp(a, "-e") == 0 || strcmp(a, "--") == 0) {
      i++;
      break;
    }
    if (strcmp(a, "--config") == 0) {
      if (++i >= argc || !set_str(config_path, sizeof(config_path), argv[i])) {
        fprintf(stderr, "%s: --config requires a valid path\n", TERMO_NAME);
        return 2;
      }
      config_path_set = true;
    } else if (strcmp(a, "--font-size") == 0) {
      if (++i >= argc || !parse_float_arg(argv[i], &font_size)) {
        fprintf(stderr, "%s: --font-size requires a number in 1..200\n",
                TERMO_NAME);
        return 2;
      }
      set_font_size = true;
    } else if (strcmp(a, "--font-family") == 0) {
      if (++i >= argc || !set_str(font_family, sizeof(font_family), argv[i])) {
        fprintf(stderr, "%s: --font-family requires a value\n", TERMO_NAME);
        return 2;
      }
      set_font_family = true;
    } else if (strcmp(a, "--font-path") == 0) {
      if (++i >= argc || !set_str(font_path, sizeof(font_path), argv[i])) {
        fprintf(stderr, "%s: --font-path requires a value\n", TERMO_NAME);
        return 2;
      }
      set_font_path = true;
    } else if (strcmp(a, "--theme") == 0) {
      if (++i >= argc) {
        fprintf(stderr, "%s: --theme requires dark or light\n", TERMO_NAME);
        return 2;
      }
      if (strcmp(argv[i], "dark") == 0)
        theme = TERMO_THEME_DARK;
      else if (strcmp(argv[i], "light") == 0)
        theme = TERMO_THEME_LIGHT;
      else {
        fprintf(stderr, "%s: --theme requires dark or light\n", TERMO_NAME);
        return 2;
      }
      set_theme = true;
    } else if (strcmp(a, "--shell") == 0) {
      if (++i >= argc || !set_str(shell, sizeof(shell), argv[i])) {
        fprintf(stderr, "%s: --shell requires a value\n", TERMO_NAME);
        return 2;
      }
      set_shell = true;
    } else if (strcmp(a, "--startup") == 0) {
      if (++i >= argc) {
        fprintf(stderr, "%s: --startup requires auto, shell or tmux\n",
                TERMO_NAME);
        return 2;
      }
      if (strcmp(argv[i], "auto") == 0)
        startup = TERMO_STARTUP_AUTO;
      else if (strcmp(argv[i], "shell") == 0)
        startup = TERMO_STARTUP_SHELL;
      else if (strcmp(argv[i], "tmux") == 0)
        startup = TERMO_STARTUP_TMUX;
      else {
        fprintf(stderr, "%s: --startup requires auto, shell or tmux\n",
                TERMO_NAME);
        return 2;
      }
      set_startup = true;
    } else if (a[0] == '-' && a[1] != '\0') {
      fprintf(stderr, "%s: unknown option '%s'\n", TERMO_NAME, a);
      print_usage(stderr);
      return 2;
    } else {
      break;
    }
  }

  if (!config_path_set && !termo_config_default_path(config_path,
                                                     sizeof(config_path))) {
    config_path[0] = '\0';
  }
  if (config_path[0]) {
    char err[512];
    if (!termo_config_load(&config, config_path, err, sizeof(err))) {
      fprintf(stderr, "%s: %s\n", TERMO_NAME, err);
      return 2;
    }
  }

  if (set_font_size) config.font_size = font_size;
  if (set_font_family) snprintf(config.font_family, sizeof(config.font_family), "%s", font_family);
  if (set_font_path) snprintf(config.font_path, sizeof(config.font_path), "%s", font_path);
  if (set_theme) config.theme = theme;
  if (set_shell) snprintf(config.shell, sizeof(config.shell), "%s", shell);
  if (set_startup) config.startup = startup;

  const char *const *command = (i < argc) ? (const char *const *)&argv[i] : NULL;
  char err[512] = {0};
  int status = termo_app_run(&config, command, err, sizeof(err));
  if (status != 0 && err[0]) fprintf(stderr, "%s: %s\n", TERMO_NAME, err);
  return status;
}
