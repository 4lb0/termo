#include "config.h"
#include "renderer.h"
#include "term.h"

#include <SDL3/SDL.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void drain_pty(void *ud, const uint8_t *data, size_t len) {
  (void)ud;
  (void)data;
  (void)len;
}

static double now_ms(void) {
  static Uint64 freq = 0;
  if (!freq) freq = SDL_GetPerformanceFrequency();
  return (double)SDL_GetPerformanceCounter() * 1000.0 / (double)freq;
}

static int cmp_double(const void *a, const void *b) {
  double da = *(const double *)a;
  double db = *(const double *)b;
  return (da > db) - (da < db);
}

static void report(const char *label, double *samples, int count,
                   const char *unit) {
  double sum = 0.0;
  for (int i = 0; i < count; i++) sum += samples[i];
  qsort(samples, (size_t)count, sizeof(double), cmp_double);
  double p50 = samples[count / 2];
  double p95 = samples[(count * 95) / 100];
  printf("%-28s n=%d min=%.3f p50=%.3f p95=%.3f max=%.3f mean=%.3f %s\n",
         label, count, samples[0], p50, p95, samples[count - 1],
         sum / count, unit);
}

int main(void) {
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
    return 1;
  }
  SDL_Window *window = SDL_CreateWindow("termo-bench", 1200, 800,
                                        SDL_WINDOW_RESIZABLE);
  if (!window) {
    fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
    return 1;
  }
  SDL_Renderer *sdl = SDL_CreateRenderer(window, NULL);
  if (!sdl) {
    fprintf(stderr, "SDL_CreateRenderer: %s\n", SDL_GetError());
    return 1;
  }
  SDL_SetRenderVSync(sdl, 0);

  TermoConfig cfg;
  termo_config_defaults(&cfg);
  char err[256];
  Renderer *r = NULL;
  if (!renderer_init(&r, window, sdl, &cfg, 1.0f, err, sizeof(err))) {
    fprintf(stderr, "renderer_init: %s\n", err);
    return 1;
  }
  int cw = renderer_cell_width(r);
  int ch = renderer_cell_height(r);
  int cols = 1200 / cw;
  int rows = 800 / ch;
  if (cols > 1000) cols = 1000;
  if (rows > 1000) rows = 1000;

  TermCallbacks cb = {.userdata = NULL, .write_pty = drain_pty};
  TermOptions opts = {
      .cols = (uint16_t)cols,
      .rows = (uint16_t)rows,
      .cell_width = (uint32_t)cw,
      .cell_height = (uint32_t)ch,
      .theme = cfg.theme,
      .option_as_alt = cfg.option_as_alt,
      .scrollback_lines = 10000,
      .scrollback_bytes = 10u * 1024u * 1024u,
      .terminfo_name = "xterm-256color",
      .callbacks = cb,
  };
  Term *term = NULL;
  if (!term_init(&term, &opts, err, sizeof(err))) {
    fprintf(stderr, "term_init: %s\n", err);
    return 1;
  }
  GhosttyRenderState state = term_render_state(term);
  GhosttyRenderStateDirty dirty = term_update_render(term);

  /* Fill the visible screen with mixed colors, styles, and text. */
  term_write(term, (const uint8_t *)"\x1b[?25l\x1b[2J\x1b[H", 15);
  const char *line =
      "\x1b[38;2;200;120;80mThe quick brown fox jumps over the lazy dog "
      "0123456789\x1b[0m \x1b[1;4mbold underline\x1b[0m "
      "\x1b[2mfaint\x1b[0m \x1b[7minverse\x1b[0m\r\n";
  for (int i = 0; i < rows; i++)
    term_write(term, (const uint8_t *)line, strlen(line));
  dirty = term_update_render(term);
  if (!renderer_draw(r, state, dirty, (uint16_t)cols, (uint16_t)rows)) {
    fprintf(stderr, "initial draw failed\n");
    return 1;
  }
  term_render_clean(term);

  enum { FULL_N = 60, PARTIAL_N = 1000, CURSOR_N = 1000, SEL_N = 300 };
  double *samples = malloc(sizeof(double) * PARTIAL_N);
  if (!samples) return 1;

  /* Full-screen redraw with a warm glyph cache. */
  for (int i = 0; i < FULL_N; i++) {
    renderer_invalidate(r);
    double t0 = now_ms();
    if (!renderer_draw(r, state, GHOSTTY_RENDER_STATE_DIRTY_FALSE,
                       (uint16_t)cols, (uint16_t)rows)) {
      fprintf(stderr, "full draw failed\n");
      return 1;
    }
    samples[i] = now_ms() - t0;
  }
  report("full_redraw", samples, FULL_N, "ms/frame");

  /* Partial redraw: update one row's text each iteration. */
  for (int i = 0; i < PARTIAL_N; i++) {
    char cmd[64];
    int n = snprintf(cmd, sizeof(cmd), "\x1b[%d;3Hpartial %c",
                     rows / 2, (char)('A' + (i % 26)));
    term_write(term, (const uint8_t *)cmd, (size_t)n);
    double t0 = now_ms();
    dirty = term_update_render(term);
    if (!renderer_draw(r, state, dirty, (uint16_t)cols, (uint16_t)rows)) {
      fprintf(stderr, "partial draw failed\n");
      return 1;
    }
    term_render_clean(term);
    samples[i] = now_ms() - t0;
  }
  report("partial_row_redraw", samples, PARTIAL_N, "ms/frame");

  /* Cursor-only movement. */
  term_write(term, (const uint8_t *)"\x1b[?25h\x1b[10;20H", 14);
  dirty = term_update_render(term);
  if (!renderer_draw(r, state, dirty, (uint16_t)cols, (uint16_t)rows)) {
    fprintf(stderr, "cursor setup draw failed\n");
    return 1;
  }
  term_render_clean(term);
  for (int i = 0; i < CURSOR_N; i++) {
    const char *move = (i & 1) ? "\x1b[1D" : "\x1b[1C";
    term_write(term, (const uint8_t *)move, 4);
    double t0 = now_ms();
    dirty = term_update_render(term);
    if (!renderer_draw(r, state, dirty, (uint16_t)cols, (uint16_t)rows)) {
      fprintf(stderr, "cursor draw failed\n");
      return 1;
    }
    term_render_clean(term);
    samples[i] = now_ms() - t0;
  }
  report("cursor_move_update", samples, CURSOR_N, "ms/frame");
  term_write(term, (const uint8_t *)"\x1b[?25l", 6);
  dirty = term_update_render(term);
  renderer_draw(r, state, dirty, (uint16_t)cols, (uint16_t)rows);
  term_render_clean(term);

  /* Selection drag with normal dirty reporting (no forced full redraw). */
  int sel_row = rows / 2;
  for (int i = 0; i < SEL_N; i++) {
    int col = (i * 7) % cols;
    term_set_selection_viewport(term, 0, sel_row, col, sel_row);
    double t0 = now_ms();
    dirty = term_update_render(term);
    if (!renderer_draw(r, state, dirty, (uint16_t)cols, (uint16_t)rows)) {
      fprintf(stderr, "selection draw failed\n");
      return 1;
    }
    term_render_clean(term);
    samples[i] = now_ms() - t0;
  }
  report("selection_drag_dirty", samples, SEL_N, "ms/frame");

  /* Selection drag with the app's forced full-frame invalidation. */
  for (int i = 0; i < SEL_N; i++) {
    int col = (i * 7) % cols;
    term_set_selection_viewport(term, 0, sel_row, col, sel_row);
    double t0 = now_ms();
    renderer_invalidate(r);
    dirty = term_update_render(term);
    if (!renderer_draw(r, state, dirty, (uint16_t)cols, (uint16_t)rows)) {
      fprintf(stderr, "selection full draw failed\n");
      return 1;
    }
    term_render_clean(term);
    samples[i] = now_ms() - t0;
  }
  report("selection_drag_forced", samples, SEL_N, "ms/frame");
  term_clear_selection(term);

  free(samples);
  renderer_free(r);
  term_free(term);
  SDL_DestroyRenderer(sdl);
  SDL_DestroyWindow(window);
  SDL_Quit();

  /* Raw VT parser throughput, separate terminal, 16 KiB chunks. */
  {
    TermCallbacks pcb = {.userdata = NULL, .write_pty = drain_pty};
    TermOptions popts = {
        .cols = 80,
        .rows = 24,
        .cell_width = 8,
        .cell_height = 16,
        .theme = TERMO_THEME_DARK,
        .option_as_alt = TERMO_OPTION_AS_ALT_FALSE,
        .scrollback_lines = 1000,
        .scrollback_bytes = 2u * 1024u * 1024u,
        .terminfo_name = "xterm-256color",
        .callbacks = pcb,
    };
    Term *pt = NULL;
    if (!term_init(&pt, &popts, err, sizeof(err))) {
      fprintf(stderr, "parse term_init: %s\n", err);
      return 1;
    }
    enum { CHUNK = 16384, PASSES = 8 };
    uint8_t *chunk = malloc(CHUNK);
    if (!chunk) return 1;
    static const char pattern[] =
        "0123456789 abcdefghijklmnopqrstuvwxyz ABCDEFGHIJKLMNOPQRSTUVWXYZ\r\n";
    for (size_t i = 0; i < CHUNK; i++) chunk[i] = (uint8_t)pattern[i % (sizeof(pattern) - 1)];
    double t0 = now_ms();
    for (int p = 0; p < PASSES; p++)
      for (size_t off = 0; off < 16u * 1024u * 1024u; off += CHUNK)
        term_write(pt, chunk, CHUNK);
    double elapsed = now_ms() - t0;
    double total_mib = (double)PASSES * 16.0;
    printf("%-28s bytes=%.1f MiB time=%.3f ms rate=%.1f MiB/s\n",
           "vt_parse_plain", total_mib, elapsed, total_mib / (elapsed / 1000.0));

    static const char sgr[] =
        "\x1b[38;2;200;120;80mformatted output\x1b[0m \x1b[1mbold\x1b[0m\r\n";
    for (size_t i = 0; i < CHUNK; i++) chunk[i] = (uint8_t)sgr[i % (sizeof(sgr) - 1)];
    t0 = now_ms();
    for (int p = 0; p < PASSES; p++)
      for (size_t off = 0; off < 16u * 1024u * 1024u; off += CHUNK)
        term_write(pt, chunk, CHUNK);
    elapsed = now_ms() - t0;
    printf("%-28s bytes=%.1f MiB time=%.3f ms rate=%.1f MiB/s\n",
           "vt_parse_sgr", total_mib, elapsed, total_mib / (elapsed / 1000.0));
    free(chunk);
    term_free(pt);
  }
  return 0;
}
