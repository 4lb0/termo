#include "platform.h"
#include "term.h"

#include <ghostty/vt.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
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

#define TEST_COLS 100
#define TEST_ROWS 30
#define TEST_CELL_W 10
#define TEST_CELL_H 20

typedef struct {
  TermoPty *pty;
} Ctx;

static void cb_write(void *ud, const uint8_t *data, size_t len) {
  Ctx *c = ud;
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

static const char *tmpdir(void) {
  const char *d = getenv("TMPDIR");
  if (!d || !d[0]) d = getenv("TEMP");
  if (!d || !d[0]) d = "/tmp";
  return d;
}

typedef struct {
  char dir[1024];
  char conf[1024];
  char agent[1024];
  char quick[1024];
  char fixed[1024];
  char nested_script[1024];
  char key_script[1024];
  char key_ready[1024];
  char key_out[1024];
  char file1[1024];
  char file2[1024];
  char large[1024];
  char main_sock[64];
  char nested_sock[64];
  bool created;
} Fixture;

static Fixture g_fix;

static void cleanup_fixture(void) {
  if (!g_fix.created) return;
  const char *socks[2] = {g_fix.main_sock, g_fix.nested_sock};
  for (int i = 0; i < 2; i++) {
    if (!socks[i][0]) continue;
    pid_t pid = fork();
    if (pid == 0) {
      int devnull = open("/dev/null", O_WRONLY);
      if (devnull >= 0) {
        dup2(devnull, STDERR_FILENO);
        dup2(devnull, STDOUT_FILENO);
        close(devnull);
      }
      execlp("tmux", "tmux", "-L", socks[i], "kill-server", (char *)NULL);
      _exit(127);
    }
    if (pid > 0) waitpid(pid, NULL, 0);
  }
  const char *files[] = {g_fix.agent, g_fix.quick, g_fix.fixed,
                         g_fix.nested_script, g_fix.key_script,
                         g_fix.key_ready, g_fix.key_out, g_fix.file1,
                         g_fix.file2, g_fix.large, g_fix.conf};
  for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
    if (files[i][0]) unlink(files[i]);
  }
  if (g_fix.dir[0]) rmdir(g_fix.dir);
  g_fix.created = false;
}

static void write_file(const char *path, const char *text, mode_t mode) {
  FILE *f = fopen(path, "wb");
  CHECK(f != NULL);
  CHECK(fputs(text, f) >= 0);
  CHECK(fclose(f) == 0);
  if (mode) CHECK(chmod(path, mode) == 0);
}

static bool tmux_run(const char *sock, const char *const argv[],
                     char *out, size_t cap) {
  int fds[2];
  if (pipe(fds) != 0) return false;
  pid_t pid = fork();
  if (pid < 0) {
    close(fds[0]);
    close(fds[1]);
    return false;
  }
  if (pid == 0) {
    close(fds[0]);
    dup2(fds[1], STDOUT_FILENO);
    close(fds[1]);
    int devnull = open("/dev/null", 1 /* O_WRONLY */);
    if (devnull >= 0) {
      dup2(devnull, STDERR_FILENO);
      close(devnull);
    }
    const char *args[40];
    size_t n = 0;
    args[n++] = "tmux";
    args[n++] = "-L";
    args[n++] = sock;
    for (size_t i = 0; argv[i] && n + 1 < sizeof(args) / sizeof(args[0]); i++)
      args[n++] = argv[i];
    args[n] = NULL;
    execvp("tmux", (char *const *)args);
    _exit(127);
  }
  close(fds[1]);
  size_t total = 0;
  char buf[1024];
  for (;;) {
    ssize_t r = read(fds[0], buf, sizeof(buf));
    if (r <= 0) break;
    if (out && total + 1 < cap) {
      size_t copy = (size_t)r;
      if (copy > cap - 1 - total) copy = cap - 1 - total;
      memcpy(out + total, buf, copy);
      total += copy;
    }
  }
  if (out && cap) out[total] = '\0';
  close(fds[0]);
  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static bool tmux_query(const char *sock, const char *const argv[], char *out,
                       size_t cap) {
  return tmux_run(sock, argv, out, cap);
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

static bool row_text(Term *t, int target, char *out, size_t cap) {
  term_update_render(t);
  GhosttyRenderState state = term_render_state(t);
  GhosttyRenderStateRowIterator it = NULL;
  if (ghostty_render_state_row_iterator_new(NULL, &it) != GHOSTTY_SUCCESS)
    return false;
  ghostty_render_state_get(state, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &it);
  size_t n = 0;
  bool found = false;
  if (cap) out[0] = '\0';
  while (ghostty_render_state_row_iterator_next(it)) {
    int32_t y = -1;
    ghostty_render_state_row_get(it, GHOSTTY_RENDER_STATE_ROW_DATA_VIEWPORT_Y,
                                 &y);
    if (y != target) continue;
    GhosttyRenderStateRowCells cells = NULL;
    if (ghostty_render_state_row_cells_new(NULL, &cells) != GHOSTTY_SUCCESS)
      break;
    if (ghostty_render_state_row_get(it, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS,
                                     &cells) == GHOSTTY_SUCCESS &&
        cells) {
      while (ghostty_render_state_row_cells_next(cells)) {
        uint32_t cp[4];
        GhosttyCodepointBuffer gb = {.ptr = cp, .cap = 4, .len = 0};
        uint32_t ch = ' ';
        if (ghostty_render_state_row_cells_get(
                cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_BUF,
                &gb) == GHOSTTY_SUCCESS &&
            gb.len > 0)
          ch = cp[0];
        if (cap) n = append_utf8(out, cap, n, ch);
      }
      ghostty_render_state_row_cells_free(cells);
    }
    found = true;
    break;
  }
  ghostty_render_state_row_iterator_free(it);
  if (cap) out[n] = '\0';
  term_render_clean(t);
  return found;
}

static void trim_right(char *s) {
  size_t n = strlen(s);
  while (n > 0 && s[n - 1] == ' ') s[--n] = '\0';
}

static bool screen_contains(Term *t, const char *needle) {
  char line[2048];
  for (int r = 0; r < TEST_ROWS; r++) {
    if (!row_text(t, r, line, sizeof(line))) continue;
    if (strstr(line, needle)) return true;
  }
  return false;
}

static int find_row_with(Term *t, const char *needle) {
  char line[2048];
  for (int r = 0; r < TEST_ROWS; r++) {
    if (!row_text(t, r, line, sizeof(line))) continue;
    if (strstr(line, needle)) return r;
  }
  return -1;
}

static bool find_cell_cp(Term *t, uint32_t cp, int *out_row, int *out_col) {
  term_update_render(t);
  GhosttyRenderState state = term_render_state(t);
  GhosttyRenderStateRowIterator it = NULL;
  if (ghostty_render_state_row_iterator_new(NULL, &it) != GHOSTTY_SUCCESS)
    return false;
  ghostty_render_state_get(state, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &it);
  bool found = false;
  while (!found && ghostty_render_state_row_iterator_next(it)) {
    int32_t y = -1;
    ghostty_render_state_row_get(it, GHOSTTY_RENDER_STATE_ROW_DATA_VIEWPORT_Y,
                                 &y);
    GhosttyRenderStateRowCells cells = NULL;
    if (ghostty_render_state_row_cells_new(NULL, &cells) != GHOSTTY_SUCCESS)
      continue;
    if (ghostty_render_state_row_get(it, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS,
                                     &cells) == GHOSTTY_SUCCESS &&
        cells) {
      int col = 0;
      while (ghostty_render_state_row_cells_next(cells)) {
        uint32_t cps[4];
        GhosttyCodepointBuffer gb = {.ptr = cps, .cap = 4, .len = 0};
        if (ghostty_render_state_row_cells_get(
                cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_BUF,
                &gb) == GHOSTTY_SUCCESS &&
            gb.len > 0 && cps[0] == cp) {
          *out_row = (int)y;
          *out_col = col;
          found = true;
          break;
        }
        col++;
      }
      ghostty_render_state_row_cells_free(cells);
    }
  }
  ghostty_render_state_row_iterator_free(it);
  term_render_clean(t);
  return found;
}

static bool get_cursor(Term *t, int *x, int *y, bool *visible) {
  term_update_render(t);
  GhosttyRenderStateCursor cur = GHOSTTY_INIT_SIZED(GhosttyRenderStateCursor);
  bool ok = ghostty_render_state_get(term_render_state(t),
                                     GHOSTTY_RENDER_STATE_DATA_CURSOR,
                                     &cur) == GHOSTTY_SUCCESS;
  *visible = ok && cur.visible && cur.viewport_has_value;
  *x = *visible ? (int)cur.viewport_x : -1;
  *y = *visible ? (int)cur.viewport_y : -1;
  term_render_clean(t);
  return ok;
}

typedef struct {
  char rows[TEST_ROWS][1024];
  int cursor_x;
  int cursor_y;
  bool cursor_vis;
} Snap;

static void take_snapshot(Term *t, Snap *snap) {
  memset(snap, 0, sizeof(*snap));
  for (int r = 0; r < TEST_ROWS; r++) {
    row_text(t, r, snap->rows[r], sizeof(snap->rows[r]));
    trim_right(snap->rows[r]);
  }
  get_cursor(t, &snap->cursor_x, &snap->cursor_y, &snap->cursor_vis);
}

static void check_same_snapshot(const Snap *a, const Snap *b) {
  for (int r = 0; r < TEST_ROWS; r++) {
    if (strcmp(a->rows[r], b->rows[r]) != 0) {
      fprintf(stderr, "snapshot row %d differs:\n  before: |%s|\n  after:  |%s|\n",
              r, a->rows[r], b->rows[r]);
      CHECK(false);
    }
  }
  CHECK(a->cursor_vis == b->cursor_vis);
  CHECK(a->cursor_x == b->cursor_x);
  CHECK(a->cursor_y == b->cursor_y);
}

static bool pump_for(Term *t, TermoPty *pty, int ms) {
  uint64_t deadline = now_ms() + (uint64_t)ms;
  uint8_t buf[8192];
  while (now_ms() < deadline) {
    long n = termo_pty_read_timeout(pty, buf, sizeof(buf), 5);
    if (n > 0) {
      term_write(t, buf, (size_t)n);
    } else if (n == 0 || n == -2) {
      return false;
    } else if (n == -1) {
      return false;
    }
  }
  return true;
}

static bool wait_screen(Term *t, TermoPty *pty, const char *needle,
                        int timeout_ms) {
  uint8_t buf[8192];
  uint64_t deadline = now_ms() + (uint64_t)timeout_ms;
  for (;;) {
    long n = termo_pty_read_timeout(pty, buf, sizeof(buf), 10);
    if (n > 0)
      term_write(t, buf, (size_t)n);
    else if (n == 0 || n == -1 || n == -2)
      return false;
    if (screen_contains(t, needle)) return true;
    if (now_ms() >= deadline) return false;
  }
}

static bool wait_screen_absent(Term *t, TermoPty *pty, const char *needle,
                               int timeout_ms) {
  uint8_t buf[8192];
  uint64_t deadline = now_ms() + (uint64_t)timeout_ms;
  for (;;) {
    long n = termo_pty_read_timeout(pty, buf, sizeof(buf), 10);
    if (n > 0)
      term_write(t, buf, (size_t)n);
    else if (n == 0 || n == -1 || n == -2)
      return false;
    if (!screen_contains(t, needle)) return true;
    if (now_ms() >= deadline) return false;
  }
}

static void send_text(Term *t, const char *s) {
  term_text_input(t, s, strlen(s));
}

static void send_key_full(Term *t, GhosttyKey key, GhosttyMods mods,
                          const char *utf8, uint32_t unshifted) {
  TermKeyInput in = {
      .key = key,
      .action = GHOSTTY_KEY_ACTION_PRESS,
      .mods = mods,
      .utf8 = utf8,
      .utf8_len = utf8 ? strlen(utf8) : 0,
      .unshifted_codepoint = unshifted,
  };
  term_key_event(t, &in);
}

static void send_key(Term *t, GhosttyKey key, GhosttyMods mods,
                     const char *text) {
  send_key_full(t, key, mods, text,
                text && text[0] ? (uint32_t)(unsigned char)text[0] : 0);
}

static void send_escape(Term *t) { send_key(t, GHOSTTY_KEY_ESCAPE, 0, NULL); }
static void send_enter(Term *t) { send_key(t, GHOSTTY_KEY_ENTER, 0, NULL); }

static void send_prefix(Term *t, const char *suffix) {
  send_key(t, GHOSTTY_KEY_B, GHOSTTY_MODS_CTRL, "b");
  if (suffix) send_text(t, suffix);
}

static void send_prefix_arrow(Term *t, GhosttyKey arrow) {
  send_key(t, GHOSTTY_KEY_B, GHOSTTY_MODS_CTRL, "b");
  send_key(t, arrow, 0, NULL);
}

static void send_shell_cmd(Term *t, const char *cmd) {
  send_text(t, cmd);
  send_enter(t);
}

static bool wait_tmux_ready(Term *t, TermoPty *pty, const char *sock,
                            int timeout_ms) {
  const char *q[] = {"list-sessions", NULL};
  uint64_t deadline = now_ms() + (uint64_t)timeout_ms;
  char out[256];
  while (now_ms() < deadline) {
    if (tmux_query(sock, q, out, sizeof(out))) return true;
    pump_for(t, pty, 25);
  }
  return false;
}

static bool tmux_ok(const char *sock, const char *const argv[]) {
  return tmux_run(sock, argv, NULL, 0);
}

static int tmux_pane_count(const char *sock, const char *target) {
  const char *q[] = {"display-message", "-p", "-t", target, "#{window_panes}",
                     NULL};
  char out[64];
  if (!tmux_query(sock, q, out, sizeof(out))) return -1;
  return atoi(out);
}

static void tmux_active_pane(const char *sock, char *out, size_t cap) {
  const char *q[] = {"display-message", "-p", "-t", "main:0", "#{pane_id}",
                     NULL};
  if (!tmux_query(sock, q, out, cap)) out[0] = '\0';
  for (size_t i = 0; out[i]; i++) {
    if (out[i] == '\n' || out[i] == '\r') {
      out[i] = '\0';
      break;
    }
  }
}

static void wait_pane_count(Term *t, TermoPty *pty, const char *sock,
                            const char *target, int expected) {
  uint64_t deadline = now_ms() + 5000;
  while (now_ms() < deadline) {
    if (tmux_pane_count(sock, target) == expected) return;
    pump_for(t, pty, 20);
  }
  CHECK(tmux_pane_count(sock, target) == expected);
}

static bool check_popup_geometry(Term *t, int min_w, int max_w, int min_h,
                                 int max_h, int *out_w, int *out_h) {
  int r_tl = -1, c_tl = -1, r_tr = -1, c_tr = -1;
  int r_bl = -1, c_bl = -1, r_br = -1, c_br = -1;
  bool found_tl = find_cell_cp(t, 0x256d, &r_tl, &c_tl);
  bool found_tr = find_cell_cp(t, 0x256e, &r_tr, &c_tr);
  bool found_bl = find_cell_cp(t, 0x2570, &r_bl, &c_bl);
  bool found_br = find_cell_cp(t, 0x256f, &r_br, &c_br);
  if (!found_tl || !found_tr || !found_bl || !found_br) return false;
  int w = c_tr - c_tl + 1;
  int h = r_bl - r_tl + 1;
  if (r_tl != r_tr || r_bl != r_br || c_tl != c_bl || c_tr != c_br)
    return false;
  if (w < min_w || w > max_w || h < min_h || h > max_h) return false;
  if (out_w) *out_w = w;
  if (out_h) *out_h = h;
  return true;
}

static void setup_fixture(void) {
  memset(&g_fix, 0, sizeof(g_fix));
  snprintf(g_fix.dir, sizeof(g_fix.dir), "%s/termo-tmux-test-%ld", tmpdir(),
           (long)getpid());
  CHECK(mkdir(g_fix.dir, 0700) == 0);
  g_fix.created = true;
  atexit(cleanup_fixture);
  snprintf(g_fix.conf, sizeof(g_fix.conf), "%s/tmux.conf", g_fix.dir);
  snprintf(g_fix.agent, sizeof(g_fix.agent), "%s/agent.sh", g_fix.dir);
  snprintf(g_fix.quick, sizeof(g_fix.quick), "%s/quick.sh", g_fix.dir);
  snprintf(g_fix.fixed, sizeof(g_fix.fixed), "%s/fixed.sh", g_fix.dir);
  snprintf(g_fix.nested_script, sizeof(g_fix.nested_script), "%s/nested.sh",
           g_fix.dir);
  snprintf(g_fix.key_script, sizeof(g_fix.key_script), "%s/keyread.sh",
           g_fix.dir);
  snprintf(g_fix.key_ready, sizeof(g_fix.key_ready), "%s/keyready", g_fix.dir);
  snprintf(g_fix.key_out, sizeof(g_fix.key_out), "%s/keyout.bin", g_fix.dir);
  snprintf(g_fix.file1, sizeof(g_fix.file1), "%s/file1.txt", g_fix.dir);
  snprintf(g_fix.file2, sizeof(g_fix.file2), "%s/file2.txt", g_fix.dir);
  snprintf(g_fix.large, sizeof(g_fix.large), "%s/large.txt", g_fix.dir);
  snprintf(g_fix.main_sock, sizeof(g_fix.main_sock), "termo-tmux-main-%ld",
           (long)getpid());
  snprintf(g_fix.nested_sock, sizeof(g_fix.nested_sock),
           "termo-tmux-nested-%ld", (long)getpid());

  write_file(g_fix.agent,
             "#!/bin/sh\n"
             "printf '\\033[38;2;200;120;80mPOPUP_AGENT_LINE\\033[0m\\n'\n"
             "printf 'POPUP_UNICODE ✓ ✔ 中\\n'\n"
             "stty raw -echo\n"
             "dd bs=1 count=1 of=/dev/null 2>/dev/null\n"
             "exit 0\n",
             0700);
  write_file(g_fix.quick,
             "#!/bin/sh\n"
             "printf 'QUICK_JUMP_HEADER\\n'\n"
             "IFS= read -r line\n"
             "printf 'QUICK_JUMP_GOT:%s\\n' \"$line\"\n",
             0700);
  write_file(g_fix.fixed,
             "#!/bin/sh\n"
             "printf 'FIXED_POPUP_CONTENT\\n'\n"
             "stty raw -echo\n"
             "dd bs=1 count=1 of=/dev/null 2>/dev/null\n"
             "exit 0\n",
             0700);

  FILE *f = fopen(g_fix.nested_script, "wb");
  CHECK(f != NULL);
  CHECK(fprintf(f,
                "#!/bin/sh\n"
                "exec env -u TMUX tmux -L %s -f /dev/null new-session "
                "'/bin/sh -c \"printf NESTED_POPUP_MARK; read x\"'\n",
                g_fix.nested_sock) > 0);
  CHECK(fclose(f) == 0);
  CHECK(chmod(g_fix.nested_script, 0700) == 0);

  f = fopen(g_fix.key_script, "wb");
  CHECK(f != NULL);
  CHECK(fprintf(f,
                "#!/bin/sh\n"
                "stty raw -echo\n"
                "printf '\\033[>4;2m'\n"
                ": > '%s'\n"
                "dd bs=1 count=14 of='%s' 2>/dev/null\n"
                "printf '\\033[>4;0m'\n"
                "stty sane\n",
                g_fix.key_ready, g_fix.key_out) > 0);
  CHECK(fclose(f) == 0);
  CHECK(chmod(g_fix.key_script, 0700) == 0);

  write_file(g_fix.file1, "NVIM_POPUP_LINE_1\nNVIM_POPUP_LINE_2\n", 0);
  write_file(g_fix.file2, "NVIM_SECOND_FILE_MARK\n", 0);
  f = fopen(g_fix.large, "wb");
  CHECK(f != NULL);
  for (int i = 1; i <= 320; i++) {
    if (i == 250)
      CHECK(fprintf(f, "NVIM_LARGE_%03d COMPLETION_UNIQUE_TARGET\n", i) > 0);
    else
      CHECK(fprintf(f, "NVIM_LARGE_%03d line with Unicode é 中\n", i) > 0);
  }
  CHECK(fclose(f) == 0);

  f = fopen(g_fix.conf, "wb");
  CHECK(f != NULL);
  fputs("set -g status-position top\n"
        "set -g status-style \"bg=#44475a,fg=#f8f8f2\"\n"
        "set -g status-left \"#[bg=#50fa7b,fg=#282a36] #S \"\n"
        "set -gw window-status-format \"#[fg=#f8f8f2]#[bg=#44475a] #I #W\"\n"
        "set -gw window-status-current-format "
        "\"#[fg=#f8f8f2,bg=#6272a4] #I #W \"\n"
        "set -gw window-status-activity-style bold\n"
        "set -gw window-status-bell-style bold\n"
        "set -g pane-border-style \"fg=#44475a\"\n"
        "set -g pane-active-border-style \"fg=#bd93f9\"\n"
        "set -g message-style \"bg=#44475a,fg=#f8f8f2\"\n"
        "set -g mouse on\n"
        "set-option -g set-titles on\n"
        "set-option -g set-titles-string \"#{session_name} | #{pane_title}\"\n"
        "set -g allow-passthrough on\n"
        "set -s extended-keys on\n"
        "set -s extended-keys-format csi-u\n"
        "set -g terminal-features "
        "'xterm*:clipboard:ccolour:cstyle:focus:title:extkeys,screen*:title,"
        "rxvt*:ignorefkeys'\n"
        "set -g bell-action any\n"
        "set -g monitor-bell on\n"
        "set -g status-left-length 100\n"
        "set -g status-right-length 200\n"
        "set -g status-right \"\"\n"
        "set -ga status-right \"#[bg=#44475a]  #(/bin/echo STATUS_OK)\"\n"
        "set -g status-interval 30\n"
        "bind '\"' split-window -c \"#{pane_current_path}\"\n"
        "bind % split-window -h -c \"#{pane_current_path}\" -l 40\n",
        f);
  CHECK(fprintf(f,
                "bind -n C-Space if-shell -F '#{m:*vim,#{pane_current_command}}' "
                "'send-keys -H 00' 'display-popup -E -b rounded -w 90%% -h 60%% "
                "-T agents %s'\n",
                g_fix.agent) > 0);
  CHECK(fprintf(f,
                "bind A display-popup -E -b rounded -w 90%% -h 60%% -T agents "
                "%s\n",
                g_fix.agent) > 0);
  CHECK(fprintf(f,
                "bind -n C-Tab display-popup -E -b rounded -w 70%% -h 70%% "
                "-T 'quick jump' %s\n",
                g_fix.quick) > 0);
  CHECK(fprintf(f,
                "bind F display-popup -E -b rounded -w 40 -h 8 -x C -y C "
                "-T fixed %s\n",
                g_fix.fixed) > 0);
  fputs("bind S display-popup -E -b rounded -w 50% -h 50% -T shell /bin/sh\n",
        f);
  CHECK(fprintf(f,
                "bind N display-popup -E -b rounded -w 80%% -h 70%% -T nested "
                "%s\n",
                g_fix.nested_script) > 0);
  CHECK(fprintf(f,
                "bind V display-popup -E -b rounded -w 70%% -h 60%% "
                "-T editor 'nvim -u NONE -i NONE %s'\n",
                g_fix.file1) > 0);
  fputs("bind K display-menu -T 'menu title' -x C -y C -t main:0.0 "
        "'Menu One' a 'display-message MENU_ONE_OK' "
        "'Menu Two' b 'display-message MENU_TWO_OK'\n",
        f);
  CHECK(fclose(f) == 0);
}

static Term *make_term(const Fixture *fix, Ctx *ctx, TermoPty **out_pty,
                       const char *const extra_argv[]) {
  TermCallbacks callbacks = {
      .userdata = ctx,
      .write_pty = cb_write,
      .title_changed = cb_title,
  };
  TermOptions opts = {
      .cols = TEST_COLS,
      .rows = TEST_ROWS,
      .cell_width = TEST_CELL_W,
      .cell_height = TEST_CELL_H,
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
  const char *argv[24];
  size_t n = 0;
  argv[n++] = "tmux";
  argv[n++] = "-L";
  argv[n++] = fix->main_sock;
  argv[n++] = "-f";
  argv[n++] = fix->conf;
  for (size_t i = 0; extra_argv[i] && n + 1 < sizeof(argv) / sizeof(argv[0]);
       i++)
    argv[n++] = extra_argv[i];
  argv[n] = NULL;
  ctx->pty =
      termo_pty_spawn(argv, "xterm-256color", TEST_COLS, TEST_ROWS, err,
                      sizeof(err));
  CHECK(ctx->pty != NULL);
  *out_pty = ctx->pty;
  term_update_render(t);
  term_render_clean(t);
  CHECK(wait_tmux_ready(t, ctx->pty, fix->main_sock, 5000));
  return t;
}

static void test_popups(Term *t, TermoPty *pty, const Fixture *fix,
                        bool has_nvim) {
  pump_for(t, pty, 300);
  /* Put distinctive content in rows outside the popup for restoration. */
  send_shell_cmd(t,
                 "printf '\\033[2J\\033[HUNDERLAY_MARKER é 中 ✓\\r\\n"
                 "\\033[48;2;68;71;90mCOLORED_UNDERLAY\\033[0m\\r\\n'");
  CHECK(wait_screen(t, pty, "UNDERLAY_MARKER", 4000));
  CHECK(wait_screen(t, pty, "COLORED_UNDERLAY", 4000));
  pump_for(t, pty, 150);
  Snap base;
  take_snapshot(t, &base);

  /* Actual user binding A: 90%x60% rounded popup with title and script. */
  send_prefix(t, "A");
  CHECK(wait_screen(t, pty, "POPUP_AGENT_LINE", 5000));
  CHECK(wait_screen(t, pty, "POPUP_UNICODE", 5000));
  int popup_w = 0, popup_h = 0;
  bool geom = false;
  for (int i = 0; i < 20 && !geom; i++) {
    geom = check_popup_geometry(t, 84, 94, 14, 21, &popup_w, &popup_h);
    if (!geom) pump_for(t, pty, 25);
  }
  CHECK(geom);
  int title_row = find_row_with(t, "agents");
  CHECK(title_row >= 0);
  CHECK(screen_contains(t, "UNDERLAY_MARKER"));
  send_escape(t);
  CHECK(wait_screen_absent(t, pty, "POPUP_AGENT_LINE", 4000));
  pump_for(t, pty, 100);
  Snap after;
  take_snapshot(t, &after);
  check_same_snapshot(&base, &after);

  /* C-Space binding uses the same user popup command (no vim in pane). */
  send_key_full(t, GHOSTTY_KEY_SPACE, GHOSTTY_MODS_CTRL, " ", ' ');
  CHECK(wait_screen(t, pty, "POPUP_AGENT_LINE", 5000));
  send_escape(t);
  CHECK(wait_screen_absent(t, pty, "POPUP_AGENT_LINE", 4000));
  pump_for(t, pty, 100);
  take_snapshot(t, &after);
  check_same_snapshot(&base, &after);

  /* Fixed-size centered popup with title and rounded border. */
  send_prefix(t, "F");
  CHECK(wait_screen(t, pty, "FIXED_POPUP_CONTENT", 5000));
  int fw = 0, fh = 0;
  CHECK(check_popup_geometry(t, 38, 42, 7, 10, &fw, &fh));
  CHECK(fw >= 38 && fw <= 42);
  CHECK(fh >= 7 && fh <= 10);
  CHECK(find_row_with(t, "fixed") >= 0);
  send_escape(t);
  CHECK(wait_screen_absent(t, pty, "FIXED_POPUP_CONTENT", 4000));
  pump_for(t, pty, 100);
  take_snapshot(t, &after);
  check_same_snapshot(&base, &after);

  /* Repeated open/close cycles leave no stale content. */
  for (int cycle = 0; cycle < 3; cycle++) {
    send_prefix(t, "A");
    CHECK(wait_screen(t, pty, "POPUP_AGENT_LINE", 5000));
    send_escape(t);
    CHECK(wait_screen_absent(t, pty, "POPUP_AGENT_LINE", 4000));
  }
  pump_for(t, pty, 120);
  take_snapshot(t, &after);
  check_same_snapshot(&base, &after);

  /* C-Tab interactive popup: type input, get response, auto-close with -E. */
  send_key(t, GHOSTTY_KEY_TAB, GHOSTTY_MODS_CTRL, NULL);
  CHECK(wait_screen(t, pty, "QUICK_JUMP_HEADER", 5000));
  CHECK(find_row_with(t, "quick jump") >= 0);
  send_text(t, "filter42");
  send_enter(t);
  CHECK(wait_screen(t, pty, "QUICK_JUMP_GOT:filter42", 5000));
  CHECK(wait_screen_absent(t, pty, "QUICK_JUMP_HEADER", 4000));
  pump_for(t, pty, 150);
  take_snapshot(t, &after);
  check_same_snapshot(&base, &after);

  /* Interactive shell popup input routing and exit restoration. */
  send_prefix(t, "S");
  pump_for(t, pty, 350);
  CHECK(check_popup_geometry(t, 48, 54, 13, 17, NULL, NULL));
  send_shell_cmd(t, "printf 'POPUP_SHELL_OK\\n'");
  CHECK(wait_screen(t, pty, "POPUP_SHELL_OK", 5000));
  send_shell_cmd(t, "exit");
  CHECK(wait_screen_absent(t, pty, "POPUP_SHELL_OK", 4000));
  pump_for(t, pty, 150);
  take_snapshot(t, &after);
  check_same_snapshot(&base, &after);

  /* Nested tmux inside a popup. */
  send_prefix(t, "N");
  CHECK(wait_screen(t, pty, "NESTED_POPUP_MARK", 6000));
  CHECK(find_row_with(t, "nested") >= 0);
  send_enter(t);
  CHECK(wait_screen_absent(t, pty, "NESTED_POPUP_MARK", 5000));
  const char *kill_nested[] = {"kill-server", NULL};
  (void)tmux_ok(fix->nested_sock, kill_nested);
  pump_for(t, pty, 120);
  take_snapshot(t, &after);
  check_same_snapshot(&base, &after);

  /* Neovim inside a popup: render, insert text, save and auto-close. */
  if (has_nvim) {
    send_prefix(t, "V");
    CHECK(wait_screen(t, pty, "NVIM_POPUP_LINE_1", 8000));
    CHECK(find_row_with(t, "editor") >= 0);
    send_text(t, "GoPOPUP_EDIT");
    send_enter(t);
    send_escape(t);
    send_text(t, ":wq");
    send_enter(t);
    bool saved = false;
    uint64_t deadline = now_ms() + 5000;
    while (now_ms() < deadline) {
      pump_for(t, pty, 50);
      FILE *vf = fopen(fix->file1, "rb");
      if (vf) {
        char buf[256];
        size_t n = fread(buf, 1, sizeof(buf) - 1, vf);
        fclose(vf);
        buf[n] = '\0';
        if (strstr(buf, "POPUP_EDIT")) {
          saved = true;
          break;
        }
      }
    }
    CHECK(saved);
    CHECK(wait_screen_absent(t, pty, "NVIM_POPUP_LINE_1", 5000));
    pump_for(t, pty, 150);
    take_snapshot(t, &after);
    /* The edited buffer content is allowed to differ only outside the
     * popup; underlying terminal rows must still be restored. */
    for (int r = 0; r < TEST_ROWS; r++) {
      if (strstr(base.rows[r], "UNDERLAY_MARKER") ||
          strstr(base.rows[r], "COLORED_UNDERLAY") ||
          r == 0) {
        CHECK(strcmp(base.rows[r], after.rows[r]) == 0);
      }
    }
  }

  /* Terminal resize while a popup is open keeps rendering valid; a popup
   * opened after the resize uses the new geometry. */
  send_prefix(t, "A");
  CHECK(wait_screen(t, pty, "POPUP_AGENT_LINE", 5000));
  CHECK(term_resize(t, 120, 35, TEST_CELL_W, TEST_CELL_H));
  CHECK(termo_pty_resize(pty, 120, 35) == 0);
  pump_for(t, pty, 500);
  CHECK(wait_screen(t, pty, "POPUP_AGENT_LINE", 4000));
  CHECK(check_popup_geometry(t, 84, 94, 14, 21, NULL, NULL));
  send_escape(t);
  CHECK(wait_screen_absent(t, pty, "POPUP_AGENT_LINE", 4000));
  pump_for(t, pty, 150);
  send_prefix(t, "A");
  CHECK(wait_screen(t, pty, "POPUP_AGENT_LINE", 5000));
  CHECK(check_popup_geometry(t, 100, 114, 17, 25, NULL, NULL));
  send_escape(t);
  CHECK(wait_screen_absent(t, pty, "POPUP_AGENT_LINE", 4000));
  CHECK(term_resize(t, TEST_COLS, TEST_ROWS, TEST_CELL_W, TEST_CELL_H));
  CHECK(termo_pty_resize(pty, TEST_COLS, TEST_ROWS) == 0);
  pump_for(t, pty, 500);
  CHECK(wait_screen(t, pty, "UNDERLAY_MARKER", 4000));
  CHECK(!screen_contains(t, "POPUP_AGENT_LINE"));

  /* Display-menu popup and selection. */
  send_prefix(t, "K");
  CHECK(wait_screen(t, pty, "Menu One", 4000));
  CHECK(wait_screen(t, pty, "Menu Two", 4000));
  send_text(t, "a");
  CHECK(wait_screen(t, pty, "MENU_ONE_OK", 4000));
  pump_for(t, pty, 100);

  /* Command prompt via prefix :. */
  send_prefix(t, ":");
  pump_for(t, pty, 100);
  send_text(t, "display-message CMD_PROMPT_OK");
  send_enter(t);
  CHECK(wait_screen(t, pty, "CMD_PROMPT_OK", 4000));

  /* Choose-tree session/window picker opens and dismisses. */
  send_prefix(t, "s");
  CHECK(wait_screen(t, pty, "main", 4000));
  pump_for(t, pty, 150);
  send_escape(t);
  pump_for(t, pty, 150);
}

static void test_splits_and_windows(Term *t, TermoPty *pty,
                                    const Fixture *fix) {
  send_shell_cmd(t, "printf 'PANE0_START\\n'");
  CHECK(wait_screen(t, pty, "PANE0_START", 4000));

  /* Prefix % splits right (user binding with -l 40). */
  send_prefix(t, "%");
  wait_pane_count(t, pty, fix->main_sock, "main:0", 2);
  pump_for(t, pty, 250);
  send_shell_cmd(t, "printf 'VPANE_MARK\\n'");
  CHECK(wait_screen(t, pty, "VPANE_MARK", 4000));

  /* Prefix " splits down (user binding). */
  send_prefix(t, "\"");
  wait_pane_count(t, pty, fix->main_sock, "main:0", 3);
  pump_for(t, pty, 250);
  send_shell_cmd(t, "printf 'HPANE_MARK\\n'");
  CHECK(wait_screen(t, pty, "HPANE_MARK", 4000));

  /* Nested splits with marker commands from tmux itself. */
  char marker_cmd[256];
  snprintf(marker_cmd, sizeof(marker_cmd),
           "/bin/sh -c 'printf APP_FOUR_MARK; sleep 60'");
  const char *split4[] = {"split-window", "-t", "main:0", marker_cmd, NULL};
  CHECK(tmux_ok(fix->main_sock, split4));
  wait_pane_count(t, pty, fix->main_sock, "main:0", 4);
  CHECK(wait_screen(t, pty, "APP_FOUR_MARK", 5000));

  /* Layout changes and repeated resizes while panes are active. */
  const char *layouts[] = {"tiled", "main-vertical", "even-horizontal",
                           "main-horizontal"};
  for (size_t i = 0; i < sizeof(layouts) / sizeof(layouts[0]); i++) {
    const char *args[] = {"select-layout", "-t", "main:0", layouts[i], NULL};
    CHECK(tmux_ok(fix->main_sock, args));
    pump_for(t, pty, 200);
    CHECK(screen_contains(t, "APP_FOUR_MARK"));
  }
  const char *const sizes[4][6] = {
      {"resize-pane", "-t", "main:0.0", "-L", "3", NULL},
      {"resize-pane", "-t", "main:0.0", "-R", "5", NULL},
      {"resize-pane", "-t", "main:0.0", "-U", "2", NULL},
      {"resize-pane", "-t", "main:0.0", "-D", "4", NULL},
  };
  for (int round = 0; round < 4; round++) {
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
      CHECK(tmux_ok(fix->main_sock, sizes[i]));
      pump_for(t, pty, 80);
    }
  }
  const char *tiled[] = {"select-layout", "-t", "main:0", "tiled", NULL};
  CHECK(tmux_ok(fix->main_sock, tiled));
  pump_for(t, pty, 150);
  const char *fixed_w[] = {"resize-pane", "-t", "main:0.0", "-x", "40", NULL};
  CHECK(tmux_ok(fix->main_sock, fixed_w));
  pump_for(t, pty, 300);
  {
    const char *q[] = {"list-panes", "-t", "main:0", "-F",
                       "#{pane_index}:#{pane_width}:#{pane_height}", NULL};
    char out[512];
    CHECK(tmux_query(fix->main_sock, q, out, sizeof(out)));
    CHECK(strstr(out, "0:40:") != NULL);
  }

  /* Pane navigation with prefix + arrow keys. */
  char before_pane[16], after_pane[16];
  tmux_active_pane(fix->main_sock, before_pane, sizeof(before_pane));
  CHECK(before_pane[0] != '\0');
  send_prefix_arrow(t, GHOSTTY_KEY_ARROW_LEFT);
  pump_for(t, pty, 250);
  tmux_active_pane(fix->main_sock, after_pane, sizeof(after_pane));
  CHECK(after_pane[0] != '\0');
  CHECK(strcmp(before_pane, after_pane) != 0);
  send_prefix_arrow(t, GHOSTTY_KEY_ARROW_RIGHT);
  pump_for(t, pty, 250);
  tmux_active_pane(fix->main_sock, before_pane, sizeof(before_pane));
  CHECK(strcmp(before_pane, after_pane) != 0);


  /* Mouse click selects the pane under the pointer. */
  {
    const char *q[] = {"list-panes", "-t", "main:0", "-F",
                       "#{pane_id} #{pane_left} #{pane_top} #{pane_width} "
                       "#{pane_height} #{pane_active}",
                       NULL};
    char out[1024];
    CHECK(tmux_query(fix->main_sock, q, out, sizeof(out)));
    char active_before[16];
    tmux_active_pane(fix->main_sock, active_before, sizeof(active_before));
    char target_id[16] = {0};
    int left = 0, top = 0, pw = 0, ph = 0;
    char *line = out;
    while (*line) {
      char *nl = strchr(line, '\n');
      if (nl) *nl = '\0';
      char id[16];
      int l = 0, py_top = 0, w = 0, h = 0, active = 0;
      if (sscanf(line, "%15s %d %d %d %d %d", id, &l, &py_top, &w, &h,
                 &active) == 6 &&
          active == 0 && strcmp(id, active_before) != 0) {
        snprintf(target_id, sizeof(target_id), "%s", id);
        left = l;
        top = py_top;
        pw = w;
        ph = h;
        break;
      }
      if (!nl) break;
      line = nl + 1;
    }
    CHECK(target_id[0] != '\0');
    float px = (float)(left + pw / 2) * TEST_CELL_W + 0.5f;
    float py = (float)(top + ph / 2) * TEST_CELL_H + 0.5f;
    TermMouseInput press = {
        .action = GHOSTTY_MOUSE_ACTION_PRESS,
        .button = GHOSTTY_MOUSE_BUTTON_LEFT,
        .has_button = true,
        .mods = 0,
        .x = px,
        .y = py,
        .any_button_pressed = true,
    };
    term_mouse_event(t, &press);
    pump_for(t, pty, 100);
    TermMouseInput release = press;
    release.action = GHOSTTY_MOUSE_ACTION_RELEASE;
    release.any_button_pressed = false;
    term_mouse_event(t, &release);
    pump_for(t, pty, 250);
    char active_after[16];
    tmux_active_pane(fix->main_sock, active_after, sizeof(active_after));
    CHECK(strcmp(active_after, target_id) == 0);
  }

  /* Close and recreate panes. */
  const char *kill1[] = {"kill-pane", "-t", "main:0.1", NULL};
  CHECK(tmux_ok(fix->main_sock, kill1));
  wait_pane_count(t, pty, fix->main_sock, "main:0", 3);
  pump_for(t, pty, 250);
  const char *recreate[] = {"split-window", "-t", "main:0",
                            "/bin/sh -c 'printf RECREATED_PANE_MARK; sleep 60'",
                            NULL};
  CHECK(tmux_ok(fix->main_sock, recreate));
  wait_pane_count(t, pty, fix->main_sock, "main:0", 4);
  CHECK(wait_screen(t, pty, "RECREATED_PANE_MARK", 5000));

  /* Scenario A: multiple windows, rename/switch, new session/switch. */
  const char *win2[] = {"new-window", "-n", "win2",
                        "/bin/sh -c 'printf WIN2_MARK; sleep 60'", NULL};
  CHECK(tmux_ok(fix->main_sock, win2));
  CHECK(wait_screen(t, pty, "WIN2_MARK", 5000));
  const char *rename2[] = {"rename-window", "-t", "main:win2",
                           "win2renamed", NULL};
  CHECK(tmux_ok(fix->main_sock, rename2));
  CHECK(wait_screen(t, pty, "win2renamed", 4000));
  const char *win3[] = {"new-window", "-n", "win3",
                        "/bin/sh -c 'printf WIN3_MARK; sleep 60'", NULL};
  CHECK(tmux_ok(fix->main_sock, win3));
  CHECK(wait_screen(t, pty, "WIN3_MARK", 5000));
  const char *sel_main[] = {"select-window", "-t", "main:0", NULL};
  CHECK(tmux_ok(fix->main_sock, sel_main));
  pump_for(t, pty, 300);
  CHECK(screen_contains(t, "PANE0_START"));
  const char *sel_win2[] = {"select-window", "-t", "main:win2renamed", NULL};
  CHECK(tmux_ok(fix->main_sock, sel_win2));
  pump_for(t, pty, 300);
  CHECK(screen_contains(t, "WIN2_MARK"));

  const char *new_sess[] = {"new-session", "-d", "-s", "second",
                            "/bin/sh -c 'printf SESSION2_MARK; sleep 60'",
                            NULL};
  CHECK(tmux_ok(fix->main_sock, new_sess));
  const char *clients[] = {"list-clients", "-F", "#{client_name}", NULL};
  char client[128];
  CHECK(tmux_query(fix->main_sock, clients, client, sizeof(client)));
  for (size_t i = 0; client[i]; i++) {
    if (client[i] == '\n' || client[i] == '\r') {
      client[i] = '\0';
      break;
    }
  }
  CHECK(client[0] != '\0');
  const char *switch2[] = {"switch-client", "-c", client, "-t", "second",
                           NULL};
  CHECK(tmux_ok(fix->main_sock, switch2));
  CHECK(wait_screen(t, pty, "SESSION2_MARK", 5000));
  const char *switch_main[] = {"switch-client", "-c", client, "-t", "main",
                               NULL};
  CHECK(tmux_ok(fix->main_sock, switch_main));
  pump_for(t, pty, 300);
  CHECK(screen_contains(t, "WIN2_MARK"));
}

static void test_editor_and_unicode(Term *t, TermoPty *pty,
                                    const Fixture *fix, bool has_nvim) {
  /* Shell with truecolor, Unicode, Nerd Font and emoji-heavy output. */
  send_text(t, "printf 'UNICODE_é_中_✓_✔_\\xf0\\x9f\\x98\\x80 "
               "\\xee\\x82\\xa0\\n'\n");
  CHECK(wait_screen(t, pty, "UNICODE_é_中", 5000));
  send_shell_cmd(t, "printf '\\033[38;2;200;120;80mTRUECOLOR_MARK\\033[0m\\n'");
  CHECK(wait_screen(t, pty, "TRUECOLOR_MARK", 4000));

  if (!has_nvim) return;

  /* Neovim in a window with a large Unicode-heavy buffer. */
  char cmd[512];
  snprintf(cmd, sizeof(cmd), "nvim -u NONE -i NONE %s", fix->large);
  const char *nvim_win[] = {"new-window", "-n", "editor", cmd, NULL};
  CHECK(tmux_ok(fix->main_sock, nvim_win));
  CHECK(wait_screen(t, pty, "NVIM_LARGE_001", 10000));

  /* Rapid movement, line numbers, vertical split, buffer/tab switching. */
  send_shell_cmd(t, ":set number");
  pump_for(t, pty, 200);
  send_shell_cmd(t, "160");
  CHECK(wait_screen(t, pty, "NVIM_LARGE_160", 5000));
  send_shell_cmd(t, ":vsplit");
  pump_for(t, pty, 300);
  CHECK(screen_contains(t, "NVIM_LARGE_160"));
  send_shell_cmd(t, ":close");
  pump_for(t, pty, 200);
  char edit2[512];
  snprintf(edit2, sizeof(edit2), ":edit %s", fix->file2);
  send_shell_cmd(t, edit2);
  CHECK(wait_screen(t, pty, "NVIM_SECOND_FILE_MARK", 5000));
  send_shell_cmd(t, ":b#");
  CHECK(wait_screen(t, pty, "NVIM_LARGE_160", 5000));

  /* Insert mode editing and undo, then a floating window. */
  send_key(t, GHOSTTY_KEY_G, 0, "g");
  send_key(t, GHOSTTY_KEY_G, 0, "g");
  pump_for(t, pty, 200);
  send_key(t, GHOSTTY_KEY_I, 0, "i");
  send_text(t, "EDITED_NVIM");
  pump_for(t, pty, 200);
  CHECK(screen_contains(t, "EDITED_NVIM"));
  send_escape(t);
  pump_for(t, pty, 150);
  send_shell_cmd(t, ":undo");
  pump_for(t, pty, 150);
  const char *float_cmd =
      ":lua local b=vim.api.nvim_create_buf(false,true); "
      "vim.api.nvim_buf_set_lines(b,0,-1,false,{'FLOAT_WINDOW_MARK'}); "
      "vim.api.nvim_open_win(b,true,{relative='editor',row=2,col=4,"
      "width=24,height=3,style='minimal'})";
  send_shell_cmd(t, float_cmd);
  CHECK(wait_screen(t, pty, "FLOAT_WINDOW_MARK", 5000));
  send_shell_cmd(t, ":close");
  CHECK(wait_screen_absent(t, pty, "FLOAT_WINDOW_MARK", 4000));

  /* Insert-mode completion menu (Ctrl+N) finds a buffer word off-screen. */
  send_text(t, "GoCOMPLETION_UNIQ");
  pump_for(t, pty, 120);
  send_key(t, GHOSTTY_KEY_N, GHOSTTY_MODS_CTRL, "n");
  CHECK(wait_screen(t, pty, "COMPLETION_UNIQUE_TARGET", 4000));
  send_escape(t);
  pump_for(t, pty, 120);

  /* Second Neovim instance in another window while the first remains alive. */
  char cmd2[512];
  snprintf(cmd2, sizeof(cmd2), "nvim -u NONE -i NONE %s", fix->file2);
  const char *nvim_win2[] = {"new-window", "-n", "editor2", cmd2, NULL};
  CHECK(tmux_ok(fix->main_sock, nvim_win2));
  CHECK(wait_screen(t, pty, "NVIM_SECOND_FILE_MARK", 10000));

  /* Resize while Neovim is active. */
  CHECK(term_resize(t, 120, 35, TEST_CELL_W, TEST_CELL_H));
  CHECK(termo_pty_resize(pty, 120, 35) == 0);
  pump_for(t, pty, 500);
  CHECK(screen_contains(t, "NVIM_SECOND_FILE_MARK"));
  CHECK(term_resize(t, TEST_COLS, TEST_ROWS, TEST_CELL_W, TEST_CELL_H));
  CHECK(termo_pty_resize(pty, TEST_COLS, TEST_ROWS) == 0);
  pump_for(t, pty, 500);
  CHECK(screen_contains(t, "NVIM_SECOND_FILE_MARK"));

  /* Switch back to the first editor window: still alive and rendering. */
  const char *sel_editor[] = {"select-window", "-t", "main:editor", NULL};
  CHECK(tmux_ok(fix->main_sock, sel_editor));
  pump_for(t, pty, 400);
  CHECK(screen_contains(t, "NVIM_LARGE_001") ||
        screen_contains(t, "NVIM_LARGE_160") ||
        screen_contains(t, "COMPLETION_UNIQUE_TARGET") ||
        screen_contains(t, "NVIM_LARGE_320"));
}

static void test_extended_keys(Term *t, TermoPty *pty, const Fixture *fix) {
  unlink(fix->key_ready);
  unlink(fix->key_out);
  send_shell_cmd(t, fix->key_script);
  uint64_t deadline = now_ms() + 5000;
  while (now_ms() < deadline && access(fix->key_ready, F_OK) != 0)
    pump_for(t, pty, 20);
  CHECK(access(fix->key_ready, F_OK) == 0);
  send_key_full(t, GHOSTTY_KEY_ENTER, GHOSTTY_MODS_SHIFT, NULL, 0);
  pump_for(t, pty, 80);
  send_key_full(t, GHOSTTY_KEY_ENTER, GHOSTTY_MODS_CTRL, NULL, 0);
  deadline = now_ms() + 5000;
  unsigned char got[32] = {0};
  size_t got_len = 0;
  while (now_ms() < deadline) {
    pump_for(t, pty, 30);
    FILE *kf = fopen(fix->key_out, "rb");
    if (kf) {
      got_len = fread(got, 1, sizeof(got), kf);
      fclose(kf);
      if (got_len >= 14) break;
    }
  }
  CHECK(got_len == 14);
  const unsigned char expect[14] = {0x1b, '[', '1', '3', ';', '2', 'u',
                                    0x1b, '[', '1', '3', ';', '5', 'u'};
  CHECK(memcmp(got, expect, sizeof(expect)) == 0);
  pump_for(t, pty, 250);
  unlink(fix->key_ready);
  unlink(fix->key_out);
}

static void test_detach_reattach(bool has_nvim) {
  char sock[64];
  snprintf(sock, sizeof(sock), "termo-tmux-detach-%ld", (long)getpid());
  Ctx ctx = {0};
  TermCallbacks callbacks = {
      .userdata = &ctx,
      .write_pty = cb_write,
      .title_changed = cb_title,
  };
  TermOptions opts = {
      .cols = TEST_COLS,
      .rows = TEST_ROWS,
      .cell_width = TEST_CELL_W,
      .cell_height = TEST_CELL_H,
      .theme = TERMO_THEME_DARK,
      .option_as_alt = TERMO_OPTION_AS_ALT_FALSE,
      .scrollback_lines = 1000,
      .scrollback_bytes = 2u * 1024u * 1024u,
      .terminfo_name = "xterm-256color",
      .callbacks = callbacks,
  };
  char err[256];
  Term *t = NULL;
  CHECK(term_init(&t, &opts, err, sizeof(err)));
  const char *shell_argv[] = {"/bin/sh", NULL};
  ctx.pty = termo_pty_spawn(shell_argv, "xterm-256color", TEST_COLS,
                            TEST_ROWS, err, sizeof(err));
  CHECK(ctx.pty != NULL);
  pump_for(t, ctx.pty, 300);

  char attach_cmd[512];
  snprintf(attach_cmd, sizeof(attach_cmd),
           "tmux -L %s -f %s new-session -s detached /bin/sh", sock,
           g_fix.conf);
  send_shell_cmd(t, attach_cmd);
  CHECK(wait_tmux_ready(t, ctx.pty, sock, 5000));
  pump_for(t, ctx.pty, 500);

  if (has_nvim) {
    char ncmd[512];
    snprintf(ncmd, sizeof(ncmd), "nvim -u NONE -i NONE %s", g_fix.file1);
    send_shell_cmd(t, ncmd);
    CHECK(wait_screen(t, ctx.pty, "NVIM_POPUP_LINE_1", 10000));
  } else {
    send_shell_cmd(t, "printf 'DETACH_MARK\\n'");
    CHECK(wait_screen(t, ctx.pty, "DETACH_MARK", 5000));
  }

  /* Detach with the prefix binding; back to the outer shell. */
  send_prefix(t, "d");
  const char *clients_q[] = {"list-clients", "-F", "#{client_name}", NULL};
  uint64_t deadline = now_ms() + 5000;
  char clients[128] = {0};
  while (now_ms() < deadline) {
    pump_for(t, ctx.pty, 50);
    if (tmux_query(sock, clients_q, clients, sizeof(clients)) &&
        clients[0] == '\0') {
      break;
    }
    clients[0] = '\0';
  }
  pump_for(t, ctx.pty, 250);
  send_shell_cmd(t, "printf 'OUTER_AFTER_DETACH\\n'");
  CHECK(wait_screen(t, ctx.pty, "OUTER_AFTER_DETACH", 5000));

  /* Reattach to the still-running session. */
  snprintf(attach_cmd, sizeof(attach_cmd), "tmux -L %s -f %s attach -t detached",
           sock, g_fix.conf);
  send_shell_cmd(t, attach_cmd);
  deadline = now_ms() + 5000;
  while (now_ms() < deadline) {
    pump_for(t, ctx.pty, 50);
    if (tmux_query(sock, clients_q, clients, sizeof(clients)) &&
        clients[0] != '\0') {
      break;
    }
    clients[0] = '\0';
  }
  if (has_nvim)
    CHECK(wait_screen(t, ctx.pty, "NVIM_POPUP_LINE_1", 8000));
  else
    CHECK(wait_screen(t, ctx.pty, "DETACH_MARK", 5000));

  const char *kill[] = {"kill-server", NULL};
  (void)tmux_ok(sock, kill);
  pump_for(t, ctx.pty, 300);
  termo_pty_free(ctx.pty);
  ctx.pty = NULL;
  term_free(t);
}

int main(void) {
  if (!in_path("tmux")) {
    printf("test_tmux: skipped (tmux not available)\n");
    return 77;
  }
  bool has_nvim = in_path("nvim");
  setup_fixture();

  Ctx ctx = {0};
  const char *start_argv[] = {"new-session", "-s", "main", "-x", "100", "-y",
                              "30", "/bin/sh", NULL};
  TermoPty *pty = NULL;
  Term *t = make_term(&g_fix, &ctx, &pty, start_argv);
  pump_for(t, pty, 500);

  /* Basic terminal capabilities inside tmux. */
  send_shell_cmd(t, "printf 'TERM=%s COLORTERM=%s\\n' \"$TERM\" \"$COLORTERM\"");
  CHECK(wait_screen(t, pty, "TERM=tmux-256color", 5000));
  CHECK(wait_screen(t, pty, "COLORTERM=truecolor", 5000));
  const char *info_q[] = {"display-message", "-p", "-t", "main", "#{client_termname}", NULL};
  char info[128];
  CHECK(tmux_query(g_fix.main_sock, info_q, info, sizeof(info)));
  CHECK(strstr(info, "xterm-256color") != NULL);
  send_shell_cmd(t, "printf 'BELL_TEST\\n'");
  CHECK(wait_screen(t, pty, "BELL_TEST", 4000));

  test_extended_keys(t, pty, &g_fix);
  send_shell_cmd(t, "clear");
  pump_for(t, pty, 300);
  test_popups(t, pty, &g_fix, has_nvim);
  test_splits_and_windows(t, pty, &g_fix);
  test_editor_and_unicode(t, pty, &g_fix, has_nvim);

  /* Cleanup main tmux server and term. */
  const char *kill[] = {"kill-server", NULL};
  (void)tmux_ok(g_fix.main_sock, kill);
  pump_for(t, pty, 300);
  termo_pty_free(pty);
  pty = NULL;
  term_free(t);

  test_detach_reattach(has_nvim);

  cleanup_fixture();
  printf("test_tmux: ok\n");
  return 0;
}
