#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#else
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1
#endif
#include "config.h"
#include "renderer.h"
#include "term.h"
#include "platform.h"

#include <SDL3/SDL.h>
#include <ghostty/vt.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_SAMPLES 4096

typedef struct {
  double values[MAX_SAMPLES];
  int count;
} Samples;

typedef struct {
  Term *term;
  Renderer *renderer;
  TermoPty *pty;
  GhosttyRenderStateDirty last_dirty;
  bool invalidate;
  int full_frames;
  int partial_frames;
  int presented;
  int render_calls;
  int rows, cols;
  int cell_w, cell_h;
} Bench;

typedef struct {
  char dir[1024];
  char conf[1024];
  char agent[1024];
  char self[PATH_MAX];
  char file1[1024];
  char file2[1024];
  char large[1024];
  char sock[64];
  bool created;
} Fixture;

static Fixture g_fix;
static void write_pty_cb(void *ud, const uint8_t *data, size_t len) {
  Bench *b = ud;
  if (b->pty) termo_pty_write(b->pty, data, len);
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

static double now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static double cpu_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
  return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static long peak_rss_kb(void) {
  struct rusage ru;
  if (getrusage(RUSAGE_SELF, &ru) != 0) return -1;
#ifdef __APPLE__
  return ru.ru_maxrss / 1024;
#else
  return ru.ru_maxrss;
#endif
}

static void sleep_ms(int ms) {
  struct timespec ts = {.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000L};
  nanosleep(&ts, NULL);
}

static const char *tmpdir(void) {
  const char *d = getenv("TMPDIR");
  if (!d || !d[0]) d = getenv("TEMP");
  if (!d || !d[0]) d = "/tmp";
  return d;
}

static int cmp_double(const void *a, const void *b) {
  double da = *(const double *)a, db = *(const double *)b;
  return (da > db) - (da < db);
}

static void samples_add(Samples *s, double v) {
  if (s->count < MAX_SAMPLES) s->values[s->count++] = v;
}

static void samples_report(const char *name, Samples *s, const char *unit) {
  if (s->count == 0) {
    printf("%-26s n=0\n", name);
    return;
  }
  qsort(s->values, (size_t)s->count, sizeof(double), cmp_double);
  double p50 = s->values[s->count / 2];
  double p95 = s->values[(s->count * 95) / 100];
  double sum = 0;
  for (int i = 0; i < s->count; i++) sum += s->values[i];
  printf("%-26s n=%-3d p50=%.3f p95=%.3f mean=%.3f %s\n", name, s->count,
         p50, p95, sum / s->count, unit);
}

static void cleanup_fixture(void) {
  if (!g_fix.created) return;
  if (g_fix.sock[0]) {
    pid_t pid = fork();
    if (pid == 0) {
      int devnull = open("/dev/null", O_WRONLY);
      if (devnull >= 0) {
        dup2(devnull, STDOUT_FILENO);
        dup2(devnull, STDERR_FILENO);
        close(devnull);
      }
      execlp("tmux", "tmux", "-L", g_fix.sock, "kill-server", (char *)NULL);
      _exit(127);
    }
    if (pid > 0) waitpid(pid, NULL, 0);
  }
  const char *files[] = {g_fix.agent, g_fix.conf, g_fix.file1, g_fix.file2,
                         g_fix.large};
  for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++)
    if (files[i][0]) unlink(files[i]);
  if (g_fix.dir[0]) rmdir(g_fix.dir);
  g_fix.created = false;
}

static void write_file(const char *path, const char *text, mode_t mode) {
  FILE *f = fopen(path, "wb");
  if (!f) {
    fprintf(stderr, "cannot write %s: %s\n", path, strerror(errno));
    exit(1);
  }
  if (fputs(text, f) < 0 || fclose(f) != 0) {
    fprintf(stderr, "cannot write %s\n", path);
    exit(1);
  }
  if (mode) chmod(path, mode);
}

static bool tmux_run(const char *sock, const char *const argv[], char *out,
                     size_t cap) {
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
    int devnull = open("/dev/null", O_WRONLY);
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

static bool tmux_ok(const char *sock, const char *const argv[]) {
  return tmux_run(sock, argv, NULL, 0);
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

static bool screen_row_now(Term *t, int target, char *out, size_t cap) {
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
  return found;
}

static bool screen_contains_now(Term *t, int rows, const char *needle) {
  char line[2048];
  for (int r = 0; r < rows; r++) {
    if (!screen_row_now(t, r, line, sizeof(line))) continue;
    if (strstr(line, needle)) return true;
  }
  return false;
}

static bool screen_has_cell_now(Term *t, int rows, uint32_t want) {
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
    if (y < 0 || y >= rows) continue;
    GhosttyRenderStateRowCells cells = NULL;
    if (ghostty_render_state_row_cells_new(NULL, &cells) != GHOSTTY_SUCCESS)
      continue;
    if (ghostty_render_state_row_get(it, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS,
                                     &cells) == GHOSTTY_SUCCESS &&
        cells) {
      while (ghostty_render_state_row_cells_next(cells)) {
        uint32_t cp[4];
        GhosttyCodepointBuffer gb = {.ptr = cp, .cap = 4, .len = 0};
        if (ghostty_render_state_row_cells_get(
                cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_BUF,
                &gb) == GHOSTTY_SUCCESS &&
            gb.len > 0 && cp[0] == want) {
          found = true;
          break;
        }
      }
      ghostty_render_state_row_cells_free(cells);
    }
  }
  ghostty_render_state_row_iterator_free(it);
  return found;
}

static bool cursor_now(Term *t, int *x, int *y, bool *vis) {
  GhosttyRenderStateCursor cur = GHOSTTY_INIT_SIZED(GhosttyRenderStateCursor);
  bool ok = ghostty_render_state_get(term_render_state(t),
                                     GHOSTTY_RENDER_STATE_DATA_CURSOR,
                                     &cur) == GHOSTTY_SUCCESS;
  *vis = ok && cur.visible && cur.viewport_has_value;
  *x = *vis ? (int)cur.viewport_x : -1;
  *y = *vis ? (int)cur.viewport_y : -1;
  return ok;
}

static void render_now(Bench *b, Samples *frames) {
  if (term_is_render_held(b->term)) {
    b->invalidate = true;
    return;
  }
  if (b->invalidate) {
    renderer_invalidate(b->renderer);
    b->invalidate = false;
  }
  GhosttyRenderStateDirty dirty = term_update_render(b->term);
  double t0 = now_ms();
  bool presented = renderer_draw(b->renderer, term_render_state(b->term),
                                 dirty, (uint16_t)b->cols, (uint16_t)b->rows);
  double dt = now_ms() - t0;
  b->render_calls++;
  b->last_dirty = dirty;
  if (presented) {
    b->presented++;
    if (dirty == GHOSTTY_RENDER_STATE_DIRTY_FULL)
      b->full_frames++;
    else
      b->partial_frames++;
    if (frames) samples_add(frames, dt);
    term_render_clean(b->term);
  }
}

static bool pump_once(Bench *b, int timeout_ms, Samples *frames) {
  uint8_t buf[8192];
  long n = termo_pty_read_timeout(b->pty, buf, sizeof(buf), timeout_ms);
  if (n == 0 || n == -1 || n == -2) return false;
  if (n < 0) return true;
  term_write(b->term, buf, (size_t)n);
  for (;;) {
    long more = termo_pty_read_timeout(b->pty, buf, sizeof(buf), 0);
    if (more <= 0) break;
    term_write(b->term, buf, (size_t)more);
  }
  render_now(b, frames);
  return true;
}

static void pump_for(Bench *b, int ms, Samples *frames) {
  double end = now_ms() + ms;
  while (now_ms() < end) {
    if (!pump_once(b, 2, frames)) {
      double left = end - now_ms();
      if (left > 0) sleep_ms(left > 2 ? 2 : (int)left);
    }
  }
}

static bool wait_screen(Bench *b, const char *needle, int timeout_ms,
                        double start_ms, double *out_lat) {
  double deadline = now_ms() + timeout_ms;
  while (now_ms() < deadline) {
    if (needle && screen_contains_now(b->term, b->rows, needle)) {
      if (out_lat) *out_lat = now_ms() - start_ms;
      return true;
    }
    if (!pump_once(b, 2, NULL)) {
      if (needle && screen_contains_now(b->term, b->rows, needle)) {
        if (out_lat) *out_lat = now_ms() - start_ms;
        return true;
      }
    }
  }
  return false;
}

static bool wait_screen_absent(Bench *b, const char *needle, int timeout_ms) {
  double deadline = now_ms() + timeout_ms;
  while (now_ms() < deadline) {
    if (!screen_contains_now(b->term, b->rows, needle)) return true;
    (void)pump_once(b, 2, NULL);
  }
  return false;
}

static void send_text(Bench *b, const char *s) {
  term_text_input(b->term, s, strlen(s));
}

static void send_key(Bench *b, GhosttyKey key, GhosttyMods mods,
                     const char *text) {
  TermKeyInput in = {
      .key = key,
      .action = GHOSTTY_KEY_ACTION_PRESS,
      .mods = mods,
      .utf8 = text,
      .utf8_len = text ? strlen(text) : 0,
      .unshifted_codepoint =
          text && text[0] ? (uint32_t)(unsigned char)text[0] : 0,
  };
  term_key_event(b->term, &in);
}

static void send_enter(Bench *b) { send_key(b, GHOSTTY_KEY_ENTER, 0, NULL); }
static void send_escape(Bench *b) { send_key(b, GHOSTTY_KEY_ESCAPE, 0, NULL); }

static void send_prefix(Bench *b, const char *suffix) {
  send_key(b, GHOSTTY_KEY_B, GHOSTTY_MODS_CTRL, "b");
  if (suffix) send_text(b, suffix);
}

static int pane_count(const char *sock) {
  const char *q[] = {"display-message", "-p", "-t", "bench:0",
                     "#{window_panes}", NULL};
  char out[64];
  if (!tmux_run(sock, q, out, sizeof(out))) return -1;
  return atoi(out);
}

static bool wait_pane_count(Bench *b, int want, int timeout_ms) {
  double deadline = now_ms() + timeout_ms;
  while (now_ms() < deadline) {
    if (pane_count(g_fix.sock) == want) return true;
    (void)pump_once(b, 2, NULL);
  }
  return false;
}

static void setup_fixture(void) {
  memset(&g_fix, 0, sizeof(g_fix));
  snprintf(g_fix.dir, sizeof(g_fix.dir), "%s/termo-tmux-bench-%ld", tmpdir(),
           (long)getpid());
  if (mkdir(g_fix.dir, 0700) != 0) {
    fprintf(stderr, "mkdir: %s\n", strerror(errno));
    exit(1);
  }
  g_fix.created = true;
  atexit(cleanup_fixture);
  snprintf(g_fix.conf, sizeof(g_fix.conf), "%s/tmux.conf", g_fix.dir);
  snprintf(g_fix.agent, sizeof(g_fix.agent), "%s/agent.sh", g_fix.dir);
  snprintf(g_fix.file1, sizeof(g_fix.file1), "%s/file1.txt", g_fix.dir);
  snprintf(g_fix.file2, sizeof(g_fix.file2), "%s/file2.txt", g_fix.dir);
  snprintf(g_fix.large, sizeof(g_fix.large), "%s/large.txt", g_fix.dir);
  snprintf(g_fix.sock, sizeof(g_fix.sock), "termo-tmux-bench-%ld",
           (long)getpid());

  write_file(g_fix.agent,
             "#!/bin/sh\n"
             "printf '\\033[38;2;200;120;80mPOPUP_AGENT_LINE\\033[0m\\n'\n"
             "printf 'POPUP_UNICODE ✓ ✔ 中\\n'\n"
             "stty raw -echo\n"
             "dd bs=1 count=1 of=/dev/null 2>/dev/null\n"
             "exit 0\n",
             0700);
  write_file(g_fix.file1, "BENCH_FILE_ONE_MARK\nsecond line\n", 0);
  write_file(g_fix.file2, "BENCH_FILE_TWO_MARK\n", 0);
  FILE *f = fopen(g_fix.large, "wb");
  if (!f) exit(1);
  for (int i = 1; i <= 500; i++)
    fprintf(f, "NVIM_LARGE_%03d line with Unicode é 中 and text\n", i);
  fclose(f);

  f = fopen(g_fix.conf, "wb");
  if (!f) exit(1);
  fputs("set -g status-position top\n"
        "set -g status-style \"bg=#44475a,fg=#f8f8f2\"\n"
        "set -g status-left \"#[bg=#50fa7b,fg=#282a36] #S \"\n"
        "set -gw window-status-format \"#[fg=#f8f8f2]#[bg=#44475a] #I #W\"\n"
        "set -gw window-status-current-format "
        "\"#[fg=#f8f8f2,bg=#6272a4] #I #W \"\n"
        "set -g pane-border-style \"fg=#44475a\"\n"
        "set -g pane-active-border-style \"fg=#bd93f9\"\n"
        "set -g message-style \"bg=#44475a,fg=#f8f8f2\"\n"
        "set -g mouse on\n"
        "set -g allow-passthrough on\n"
        "set -s extended-keys on\n"
        "set -s extended-keys-format csi-u\n"
        "set -g terminal-features "
        "'xterm*:clipboard:ccolour:cstyle:focus:title:extkeys'\n"
        "bind % split-window -h -c \"#{pane_current_path}\" -l 40\n",
        f);
  fprintf(f,
          "bind A display-popup -E -b rounded -w 90%% -h 60%% -T agents %s\n",
          g_fix.agent);
  fclose(f);
}

static bool wait_tmux_ready(Bench *b, int timeout_ms) {
  const char *q[] = {"list-sessions", NULL};
  double deadline = now_ms() + timeout_ms;
  while (now_ms() < deadline) {
    if (tmux_ok(g_fix.sock, q)) return true;
    (void)pump_once(b, 5, NULL);
  }
  return false;
}

static void worker_mode(void) {
  const char *frame =
      "\033[48;2;68;71;90m\033[38;2;248;248;242m worker %03d "
      "\033[1m█\033[0m ✓✔ é 中 progress %03d%% \033[K\r\n";
  char line[256];
  for (int i = 0; i < 220; i++) {
    int n = snprintf(line, sizeof(line), frame, i, i % 101);
    ssize_t w = write(STDOUT_FILENO, line, (size_t)n);
    (void)w;
    sleep_ms(15);
  }
  sleep_ms(500);
  _exit(0);
}

int main(int argc, char **argv) {
  if (argc > 1 && strcmp(argv[1], "--worker") == 0) {
    worker_mode();
    return 0;
  }
  if (!getenv("SDL_VIDEODRIVER")) setenv("SDL_VIDEODRIVER", "dummy", 1);
  if (!getenv("SDL_RENDER_DRIVER")) setenv("SDL_RENDER_DRIVER", "software", 1);
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
    return 1;
  }
  SDL_Window *window = SDL_CreateWindow("termo-tmux-bench", 900, 600,
                                        SDL_WINDOW_RESIZABLE);
  if (!window) return 1;
  SDL_Renderer *sdl = SDL_CreateRenderer(window, NULL);
  if (!sdl) return 1;
  SDL_SetRenderVSync(sdl, 0);

  setup_fixture();
  if (argc > 0 && argv[0][0]) {
    char resolved[PATH_MAX];
    if (realpath(argv[0], resolved))
      snprintf(g_fix.self, sizeof(g_fix.self), "%s", resolved);
  }
  if (!g_fix.self[0]) {
    fprintf(stderr, "cannot resolve benchmark executable path\n");
    return 1;
  }

  TermoConfig cfg;
  termo_config_defaults(&cfg);
  char err[256];
  Bench b;
  memset(&b, 0, sizeof(b));
  if (!renderer_init(&b.renderer, window, sdl, &cfg, 1.0f, err, sizeof(err))) {
    fprintf(stderr, "renderer_init: %s\n", err);
    return 1;
  }
  b.cell_w = renderer_cell_width(b.renderer);
  b.cell_h = renderer_cell_height(b.renderer);
  b.cols = 900 / b.cell_w;
  b.rows = 600 / b.cell_h;

  TermCallbacks cb = {.userdata = &b, .write_pty = write_pty_cb};
  TermOptions opts = {
      .cols = (uint16_t)b.cols,
      .rows = (uint16_t)b.rows,
      .cell_width = (uint32_t)b.cell_w,
      .cell_height = (uint32_t)b.cell_h,
      .theme = TERMO_THEME_DARK,
      .option_as_alt = TERMO_OPTION_AS_ALT_FALSE,
      .scrollback_lines = 10000,
      .scrollback_bytes = 8u * 1024u * 1024u,
      .terminfo_name = "xterm-256color",
      .callbacks = cb,
  };
  if (!term_init(&b.term, &opts, err, sizeof(err))) {
    fprintf(stderr, "term_init: %s\n", err);
    return 1;
  }
  char cols_s[16], rows_s[16];
  snprintf(cols_s, sizeof(cols_s), "%d", b.cols);
  snprintf(rows_s, sizeof(rows_s), "%d", b.rows);
  const char *tmux_argv2[] = {"tmux",   "-L",         g_fix.sock, "-f",
                              g_fix.conf, "new-session", "-s",      "bench",
                              "-x",      cols_s,      "-y",         rows_s,
                              "/bin/sh", NULL};
  b.pty = termo_pty_spawn(tmux_argv2, "xterm-256color", b.cols, b.rows, err,
                          sizeof(err));
  if (!b.pty) {
    fprintf(stderr, "pty_spawn: %s\n", err);
    return 1;
  }
  if (!wait_tmux_ready(&b, 5000)) {
    fprintf(stderr, "tmux did not start\n");
    return 1;
  }
  pump_for(&b, 600, NULL);

  Samples samples = {0};

  /* Input echo latency: send chars and wait for the cursor to move. */
  for (int i = 0; i < 20; i++) {
    int x0 = -1, y0 = -1, x1 = -1, y1 = -1;
    bool vis0 = false, vis1 = false;
    cursor_now(b.term, &x0, &y0, &vis0);
    double t0 = now_ms();
    send_text(&b, "x");
    double deadline = t0 + 1000;
    bool moved = false;
    while (now_ms() < deadline) {
      if (!pump_once(&b, 1, NULL)) continue;
      cursor_now(b.term, &x1, &y1, &vis1);
      if (vis1 && (x1 != x0 || y1 != y0)) {
        samples_add(&samples, now_ms() - t0);
        moved = true;
        break;
      }
    }
    if (!moved) break;
  }
  samples_report("input_echo", &samples, "ms");
  send_key(&b, GHOSTTY_KEY_C, GHOSTTY_MODS_CTRL, "c");
  pump_for(&b, 200, NULL);

  /* Popup open latency (prefix + A binding, rounded 90%x60%). Warm up
   * lazy fonts/glyph caches once before measuring. */
  send_prefix(&b, "A");
  if (!wait_screen(&b, "POPUP_AGENT_LINE", 3000, now_ms(), NULL)) return 1;
  send_escape(&b);
  if (!wait_screen_absent(&b, "POPUP_AGENT_LINE", 3000)) return 1;
  pump_for(&b, 100, NULL);
  samples.count = 0;
  for (int i = 0; i < 20; i++) {
    pump_for(&b, 100, NULL);
    double t0 = now_ms();
    send_prefix(&b, "A");
    double lat = 0;
    if (!wait_screen(&b, "POPUP_AGENT_LINE", 3000, t0, &lat)) {
      fprintf(stderr, "popup did not open\n");
      return 1;
    }
    samples_add(&samples, lat);
    send_escape(&b);
    if (!wait_screen_absent(&b, "POPUP_AGENT_LINE", 3000)) {
      fprintf(stderr, "popup did not close\n");
      return 1;
    }
  }
  samples_report("popup_open", &samples, "ms");
  printf("%-26s peak_rss=%ld kB\n", "popup_cycles_memory", peak_rss_kb());

  /* Split latency (prefix + % binding). */
  samples.count = 0;
  for (int i = 0; i < 5; i++) {
    pump_for(&b, 80, NULL);
    if (!wait_pane_count(&b, 1, 2000)) {
      /* Close any leftover pane from a previous iteration. */
      const char *kill[] = {"kill-pane", "-t", "bench:0.1", NULL};
      (void)tmux_ok(g_fix.sock, kill);
      if (!wait_pane_count(&b, 1, 2000)) return 1;
    }
    double t0 = now_ms();
    send_prefix(&b, "%");
    double lat = 0;
    bool ok = false;
    double deadline = t0 + 3000;
    while (now_ms() < deadline) {
      (void)pump_once(&b, 1, NULL);
      if (screen_has_cell_now(b.term, b.rows, 0x2502)) {
        lat = now_ms() - t0;
        ok = true;
        break;
      }
    }
    if (!ok) {
      fprintf(stderr, "split did not complete\n");
      return 1;
    }
    samples_add(&samples, lat);
    const char *kill[] = {"kill-pane", "-t", "bench:0.1", NULL};
    (void)tmux_ok(g_fix.sock, kill);
    if (!wait_pane_count(&b, 1, 2000)) return 1;
    pump_for(&b, 80, NULL);
  }
  samples_report("split_create", &samples, "ms");

  /* Resize latency: shrink/grow the outer terminal and wait for a redraw. */
  {
    send_text(&b, "printf 'RESIZE_MARKER\\n'");
    send_enter(&b);
    if (!wait_screen(&b, "RESIZE_MARKER", 2000, now_ms(), NULL)) return 1;
    pump_for(&b, 100, NULL);
    samples.count = 0;
    int base_cols = b.cols, base_rows = b.rows;
    int small_cols = base_cols - 20;
    if (small_cols < 40) small_cols = base_cols;
    int small_rows = base_rows - 5;
    if (small_rows < 12) small_rows = base_rows;
    for (int i = 0; i < 6; i++) {
      int nc = (i & 1) ? small_cols : base_cols;
      int nr = (i & 1) ? small_rows : base_rows;
      double t0 = now_ms();
      if (!term_resize(b.term, (uint16_t)nc, (uint16_t)nr, (uint32_t)b.cell_w,
                       (uint32_t)b.cell_h)) {
        fprintf(stderr, "term_resize failed\n");
        return 1;
      }
      if (termo_pty_resize(b.pty, nc, nr) != 0) {
        fprintf(stderr, "pty_resize failed\n");
        return 1;
      }
      b.cols = nc;
      b.rows = nr;
      b.invalidate = true;
      double deadline = t0 + 3000;
      bool ok = false;
      while (now_ms() < deadline) {
        if (!pump_once(&b, 1, NULL)) render_now(&b, NULL);
        uint16_t cols = 0, rows = 0;
        ghostty_render_state_get(term_render_state(b.term),
                                 GHOSTTY_RENDER_STATE_DATA_COLS, &cols);
        ghostty_render_state_get(term_render_state(b.term),
                                 GHOSTTY_RENDER_STATE_DATA_ROWS, &rows);
        if (cols == nc && rows == nr &&
            screen_contains_now(b.term, b.rows, "RESIZE_MARKER")) {
          samples_add(&samples, now_ms() - t0);
          ok = true;
          break;
        }
      }
      if (!ok) {
        fprintf(stderr, "resize did not render\n");
        return 1;
      }
      pump_for(&b, 60, NULL);
    }
    samples_report("resize_redraw", &samples, "ms");
    if (b.cols != base_cols || b.rows != base_rows) {
      b.cols = base_cols;
      b.rows = base_rows;
      (void)term_resize(b.term, (uint16_t)b.cols, (uint16_t)b.rows,
                        (uint32_t)b.cell_w, (uint32_t)b.cell_h);
      (void)termo_pty_resize(b.pty, b.cols, b.rows);
      b.invalidate = true;
      pump_for(&b, 300, NULL);
    }
  }

  /* Active multi-pane workload: 4 panes scrolling colored Unicode output. */
  {
    char worker_cmd[PATH_MAX + 16];
    snprintf(worker_cmd, sizeof(worker_cmd), "%s --worker", g_fix.self);
    for (int i = 0; i < 3; i++) {
      const char *split[] = {"split-window", "-t", "bench:0", worker_cmd, NULL};
      (void)tmux_ok(g_fix.sock, split);
    }
    const char *tiled[] = {"select-layout", "-t", "bench:0", "tiled", NULL};
    (void)tmux_ok(g_fix.sock, tiled);
    pump_for(&b, 500, NULL);
    /* Reset counters for the measured window. */
    b.full_frames = b.partial_frames = b.presented = b.render_calls = 0;
    Samples frames = {0};
    double cpu0 = cpu_ms();
    double wall0 = now_ms();
    while (now_ms() - wall0 < 3000.0) {
      if (!pump_once(&b, 2, &frames)) sleep_ms(1);
    }
    double cpu_used = cpu_ms() - cpu0;
    double wall_used = now_ms() - wall0;
    printf("%-26s wall=%.1f ms cpu=%.1f ms frames=%d full=%d partial=%d\n",
           "active_4_panes", wall_used, cpu_used, b.presented, b.full_frames,
           b.partial_frames);
    samples_report("active_frame_draw", &frames, "ms");
    const char *kill[] = {"kill-pane", "-t", "bench:0.3", NULL};
    (void)tmux_ok(g_fix.sock, kill);
    const char *kill2[] = {"kill-pane", "-t", "bench:0.2", NULL};
    (void)tmux_ok(g_fix.sock, kill2);
    const char *kill3[] = {"kill-pane", "-t", "bench:0.1", NULL};
    (void)tmux_ok(g_fix.sock, kill3);
    (void)wait_pane_count(&b, 1, 2000);
    pump_for(&b, 300, NULL);
  }

  /* Neovim inside tmux: startup, scrolling latency, floating window. */
  if (in_path("nvim")) {
    Samples startup = {0};
    for (int i = 0; i < 3; i++) {
      char ncmd[1024];
      snprintf(ncmd, sizeof(ncmd), "nvim -u NONE -i NONE %s", g_fix.large);
      send_text(&b, ncmd);
      double t0 = now_ms();
      send_enter(&b);
      double lat = 0;
      if (!wait_screen(&b, "NVIM_LARGE_001", 10000, t0, &lat)) {
        fprintf(stderr, "nvim did not start\n");
        return 1;
      }
      samples_add(&startup, lat);
      if (i < 2) {
        send_text(&b, ":q");
        send_enter(&b);
        if (!wait_screen_absent(&b, "NVIM_LARGE_001", 5000)) {
          fprintf(stderr, "nvim did not quit\n");
          return 1;
        }
        pump_for(&b, 150, NULL);
      }
    }
    samples_report("nvim_startup", &startup, "ms");

    Samples scroll = {0};
    int targets[] = {60, 120, 180, 240, 300, 180, 120, 60};
    for (size_t i = 0; i < sizeof(targets) / sizeof(targets[0]); i++) {
      char cmd[32], marker[64];
      snprintf(cmd, sizeof(cmd), ":%d", targets[i]);
      snprintf(marker, sizeof(marker), "NVIM_LARGE_%03d", targets[i]);
      send_text(&b, cmd);
      send_enter(&b);
      double t0 = now_ms();
      double slat = 0;
      if (!wait_screen(&b, marker, 5000, t0, &slat)) {
        fprintf(stderr, "nvim scroll did not reach %s\n", marker);
        return 1;
      }
      samples_add(&scroll, slat);
    }
    samples_report("nvim_scroll", &scroll, "ms");

    Samples floating = {0};
    const char *float_cmd =
        ":lua local b=vim.api.nvim_create_buf(false,true); "
        "vim.api.nvim_buf_set_lines(b,0,-1,false,{'BENCH_FLOAT_MARK'}); "
        "vim.api.nvim_open_win(b,true,{relative='editor',row=2,col=4,"
        "width=24,height=3,style='minimal'})";
    for (int i = 0; i < 5; i++) {
      send_text(&b, float_cmd);
      send_enter(&b);
      double t0 = now_ms();
      double flat = 0;
      if (!wait_screen(&b, "BENCH_FLOAT_MARK", 4000, t0, &flat)) {
        fprintf(stderr, "nvim floating window did not open\n");
        return 1;
      }
      samples_add(&floating, flat);
      send_text(&b, ":close");
      send_enter(&b);
      if (!wait_screen_absent(&b, "BENCH_FLOAT_MARK", 4000)) {
        fprintf(stderr, "nvim floating window did not close\n");
        return 1;
      }
    }
    samples_report("nvim_float_open", &floating, "ms");
  }

  const char *kill_server[] = {"kill-server", NULL};
  printf("%-26s peak_rss=%ld kB\n", "final_memory", peak_rss_kb());
  (void)tmux_ok(g_fix.sock, kill_server);
  pump_for(&b, 200, NULL);
  termo_pty_free(b.pty);
  b.pty = NULL;
  term_free(b.term);
  renderer_free(b.renderer);
  SDL_DestroyRenderer(sdl);
  SDL_DestroyWindow(window);
  SDL_Quit();
  cleanup_fixture();
  return 0;
}
