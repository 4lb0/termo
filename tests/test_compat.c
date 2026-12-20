#include "platform.h"
#include "term.h"

#include <ghostty/vt.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
      exit(1);                                                               \
    }                                                                        \
  } while (0)

typedef struct {
  TermoPty *pty;
} Compat;

static void cb_write(void *ud, const uint8_t *data, size_t len) {
  Compat *c = ud;
  if (c->pty) termo_pty_write(c->pty, data, len);
}

static void cb_title(void *ud, const char *title, size_t len) {
  (void)ud;
  (void)title;
  (void)len;
}

static uint64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static bool in_path(const char *name) {
  const char *path = getenv("PATH");
  if (!path) return false;
  char buf[1024];
  const char *p = path;
  while (*p) {
    const char *colon = strchr(p, ':');
    size_t len = colon ? (size_t)(colon - p) : strlen(p);
    if (len + strlen(name) + 2 < sizeof(buf)) {
      memcpy(buf, p, len);
      buf[len] = '/';
      snprintf(buf + len + 1, sizeof(buf) - len - 1, "%s", name);
      if (access(buf, X_OK) == 0) return true;
    }
    if (!colon) break;
    p = colon + 1;
  }
  return false;
}

static char g_tmux_socket[128];

static void kill_tmux_server(void) {
  if (!g_tmux_socket[0]) return;
  pid_t pid = fork();
  if (pid == 0) {
    execlp("tmux", "tmux", "-L", g_tmux_socket, "kill-server", (char *)NULL);
    _exit(127);
  }
  if (pid > 0) waitpid(pid, NULL, 0);
}

static size_t append_utf8(char *out, size_t cap, size_t n, uint32_t cp) {
  if (cp < 0x80) {
    if (n + 1 < cap) out[n++] = (char)cp;
  } else if (cp < 0x800) {
    if (n + 2 < cap) {
      out[n++] = (char)(0xc0 | (cp >> 6));
      out[n++] = (char)(0x80 | (cp & 0x3f));
    }
  } else if (cp < 0x10000) {
    if (n + 3 < cap) {
      out[n++] = (char)(0xe0 | (cp >> 12));
      out[n++] = (char)(0x80 | ((cp >> 6) & 0x3f));
      out[n++] = (char)(0x80 | (cp & 0x3f));
    }
  } else if (n + 4 < cap) {
    out[n++] = (char)(0xf0 | (cp >> 18));
    out[n++] = (char)(0x80 | ((cp >> 12) & 0x3f));
    out[n++] = (char)(0x80 | ((cp >> 6) & 0x3f));
    out[n++] = (char)(0x80 | (cp & 0x3f));
  }
  return n;
}

static bool screen_contains(Term *t, const char *needle) {
  term_update_render(t);
  GhosttyRenderState state = term_render_state(t);
  GhosttyRenderStateRowIterator it = NULL;
  if (ghostty_render_state_row_iterator_new(NULL, &it) != GHOSTTY_SUCCESS)
    return false;
  ghostty_render_state_get(state, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &it);
  bool found = false;
  while (!found && ghostty_render_state_row_iterator_next(it)) {
    GhosttyRenderStateRowCells cells = NULL;
    if (ghostty_render_state_row_cells_new(NULL, &cells) != GHOSTTY_SUCCESS)
      continue;
    if (ghostty_render_state_row_get(it,
                                     GHOSTTY_RENDER_STATE_ROW_DATA_CELLS,
                                     &cells) != GHOSTTY_SUCCESS) {
      ghostty_render_state_row_cells_free(cells);
      continue;
    }
    char line[512];
    size_t n = 0;
    while (ghostty_render_state_row_cells_next(cells) &&
           n + 1 < sizeof(line)) {
      uint32_t cp[4];
      GhosttyCodepointBuffer gb = {.ptr = cp, .cap = 4, .len = 0};
      if (ghostty_render_state_row_cells_get(
              cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_BUF,
              &gb) == GHOSTTY_SUCCESS &&
          gb.len > 0 && cp[0] >= 0x20) {
        n = append_utf8(line, sizeof(line), n, cp[0]);
      } else {
        if (n + 1 < sizeof(line)) line[n++] = ' ';
      }
    }
    line[n] = '\0';
    if (strstr(line, needle)) found = true;
    ghostty_render_state_row_cells_free(cells);
  }
  ghostty_render_state_row_iterator_free(it);
  term_render_clean(t);
  return found;
}

static bool pump_until(Term *t, TermoPty *pty, const char *needle,
                       int timeout_ms) {
  uint64_t deadline = now_ms() + (uint64_t)timeout_ms;
  uint8_t buf[8192];
  for (;;) {
    long n = termo_pty_read_timeout(pty, buf, sizeof(buf), 25);
    if (n > 0) {
      term_write(t, buf, (size_t)n);
    } else if (n == 0) {
      return false;
    } else if (n == -1 || n == -2) {
      return false;
    }
    if (needle && screen_contains(t, needle)) return true;
    if (now_ms() >= deadline) return false;
  }
}

static void send_text(Term *t, const char *s) {
  term_text_input(t, s, strlen(s));
}

static void send_key(Term *t, GhosttyKey key, GhosttyMods mods,
                     const char *text) {
  TermKeyInput in = {
      .key = key,
      .action = GHOSTTY_KEY_ACTION_PRESS,
      .mods = mods,
      .utf8 = text,
      .utf8_len = text ? strlen(text) : 0,
      .unshifted_codepoint = 0,
  };
  term_key_event(t, &in);
}

static void send_enter(Term *t) {
  send_key(t, GHOSTTY_KEY_ENTER, 0, NULL);
}

int main(void) {
  if (!in_path("tmux") || !in_path("nvim")) {
    printf("test_compat: skipped (tmux or nvim not available)\n");
    return 77;
  }

  /* Simulate a minimal GUI launch (Finder) with no locale variables. */
  unsetenv("LC_ALL");
  unsetenv("LC_CTYPE");
  unsetenv("LANG");

  snprintf(g_tmux_socket, sizeof(g_tmux_socket), "termo-compat-%ld",
           (long)getpid());
  atexit(kill_tmux_server);

  Compat compat = {0};
  TermCallbacks callbacks = {
      .userdata = &compat,
      .write_pty = cb_write,
      .title_changed = cb_title,
  };
  TermOptions opts = {
      .cols = 100,
      .rows = 30,
      .cell_width = 10,
      .cell_height = 20,
      .theme = TERMO_THEME_DARK,
      .option_as_alt = TERMO_OPTION_AS_ALT_FALSE,
      .scrollback_lines = 10000,
      .scrollback_bytes = 8u * 1024u * 1024u,
      .terminfo_name = "xterm-256color",
      .callbacks = callbacks,
  };
  char err[256];
  Term *t = NULL;
  CHECK(term_init(&t, &opts, err, sizeof(err)));

  const char *tmux_argv[] = {"tmux", "-L", g_tmux_socket, "-f", "/dev/null",
                             "new-session", "-x", "100", "-y", "30",
                             "/bin/sh", NULL};
  compat.pty =
      termo_pty_spawn(tmux_argv, "xterm-256color", 100, 30, err, sizeof(err));
  CHECK(compat.pty != NULL);
  term_update_render(t);
  term_render_clean(t);

  /* Give tmux a moment to draw its initial screen. */
  pump_until(t, compat.pty, NULL, 700);

  /* Start a shell and run a command inside tmux. Include accents to verify
   * the UTF-8 locale inherited by tmux when launched from Finder. */
  send_text(t, "printf 'TMUX_HELLO é ú\\n'");
  send_enter(t);
  CHECK(pump_until(t, compat.pty, "TMUX_HELLO é ú", 5000));

  /* Split into panes and verify output from the second pane. */
  send_text(t, "tmux split-window -h \"sh -c 'echo PANEB; sleep 60'\"");
  send_enter(t);
  CHECK(pump_until(t, compat.pty, "PANEB", 5000));

  /* Resize the outer terminal and propagate to tmux. */
  CHECK(term_resize(t, 120, 35, 10, 20));
  CHECK(termo_pty_resize(compat.pty, 120, 35) == 0);
  term_update_render(t);
  term_render_clean(t);
  uint16_t cols = 0, rows = 0;
  ghostty_render_state_get(term_render_state(t),
                           GHOSTTY_RENDER_STATE_DATA_COLS, &cols);
  ghostty_render_state_get(term_render_state(t),
                           GHOSTTY_RENDER_STATE_DATA_ROWS, &rows);
  CHECK(cols == 120 && rows == 35);
  pump_until(t, compat.pty, NULL, 400);
  CHECK(screen_contains(t, "PANEB"));

  /* Keyboard navigation with the tmux prefix (Ctrl+b) and arrow key. */
  send_key(t, GHOSTTY_KEY_B, GHOSTTY_MODS_CTRL, "b");
  send_key(t, GHOSTTY_KEY_ARROW_LEFT, 0, NULL);
  pump_until(t, compat.pty, NULL, 400);
  send_text(t, "echo NAVOK$((1+1))");
  send_enter(t);
  CHECK(pump_until(t, compat.pty, "NAVOK2", 5000));

  /* Neovim inside tmux: edit, save and quit. */
  char file[256];
  snprintf(file, sizeof(file), "/tmp/termo-compat-%ld.txt", (long)getpid());
  remove(file);
  char cmd[512];
  snprintf(cmd, sizeof(cmd), "nvim -u NONE -i NONE %s", file);
  send_text(t, cmd);
  send_enter(t);
  CHECK(pump_until(t, compat.pty, "~", 6000));
  pump_until(t, compat.pty, NULL, 400);

  send_text(t, "iHello NVIM");
  send_key(t, GHOSTTY_KEY_ESCAPE, 0, NULL);
  pump_until(t, compat.pty, NULL, 150);
  send_text(t, ":wq");
  send_enter(t);

  bool saved = false;
  uint64_t deadline = now_ms() + 5000;
  while (now_ms() < deadline) {
    pump_until(t, compat.pty, NULL, 100);
    FILE *f = fopen(file, "r");
    if (f) {
      char buf[128];
      size_t n = fread(buf, 1, sizeof(buf) - 1, f);
      fclose(f);
      buf[n] = '\0';
      if (strstr(buf, "Hello NVIM")) {
        saved = true;
        break;
      }
    }
  }
  CHECK(saved);
  remove(file);

  /* Close the tmux session and verify the child exits cleanly. */
  send_text(t, "tmux kill-server");
  send_enter(t);
  bool eof = false;
  uint64_t close_deadline = now_ms() + 5000;
  while (now_ms() < close_deadline) {
    uint8_t buf[4096];
    long n = termo_pty_read_timeout(compat.pty, buf, sizeof(buf), 50);
    if (n > 0) {
      term_write(t, buf, (size_t)n);
    } else if (n == 0) {
      eof = true;
      break;
    } else if (n == -1 || n == -2) {
      break;
    }
  }
  CHECK(eof);
  CHECK(termo_pty_wait(compat.pty, NULL, 2000) == 1);

  termo_pty_free(compat.pty);
  compat.pty = NULL;
  term_free(t);
  g_tmux_socket[0] = '\0';
  printf("test_compat: ok\n");
  return 0;
}
