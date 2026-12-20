#include "renderer.h"
#include "term.h"

#include <SDL3/SDL.h>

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

static void drain_pty(void *ud, const uint8_t *data, size_t len) {
  (void)ud;
  (void)data;
  (void)len;
}

#ifdef _WIN32
static void set_test_env(const char *name, const char *value) {
  _putenv_s(name, value);
}
#else
static void set_test_env(const char *name, const char *value) {
  setenv(name, value, 1);
}
#endif

static int count_color(SDL_Surface *shot, int x0, int y0, int x1, int y1,
                       uint8_t r, uint8_t g, uint8_t b) {
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > shot->w) x1 = shot->w;
  if (y1 > shot->h) y1 = shot->h;
  int count = 0;
  for (int y = y0; y < y1; y++) {
    for (int x = x0; x < x1; x++) {
      uint8_t pr = 0, pg = 0, pb = 0, pa = 0;
      if (!SDL_ReadSurfacePixel(shot, x, y, &pr, &pg, &pb, &pa)) continue;
      if (pr == r && pg == g && pb == b) count++;
    }
  }
  return count;
}

static int count_non_bg(SDL_Surface *shot, int x0, int y0, int x1, int y1) {
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > shot->w) x1 = shot->w;
  if (y1 > shot->h) y1 = shot->h;
  int count = 0;
  for (int y = y0; y < y1; y++) {
    for (int x = x0; x < x1; x++) {
      uint8_t pr = 0, pg = 0, pb = 0, pa = 0;
      if (!SDL_ReadSurfacePixel(shot, x, y, &pr, &pg, &pb, &pa)) continue;
      if (pr != 0x28 || pg != 0x2a || pb != 0x36) count++;
    }
  }
  return count;
}

int main(void) {
  if (!getenv("TERMO_TEST_REAL_DISPLAY")) {
    set_test_env("SDL_VIDEODRIVER", "dummy");
    set_test_env("SDL_RENDER_DRIVER", "software");
  }
  CHECK(SDL_Init(SDL_INIT_VIDEO));
  SDL_Window *window = SDL_CreateWindow("termo-test", 320, 240,
                                        SDL_WINDOW_RESIZABLE);
  CHECK(window != NULL);
  SDL_Renderer *sdl = SDL_CreateRenderer(window, NULL);
  CHECK(sdl != NULL);

  renderer_free(NULL);
  renderer_invalidate(NULL);
  SDL_Surface *none = NULL;
  CHECK(!renderer_readback(NULL, &none));
  CHECK(none == NULL);
  {
    TermoConfig badcfg;
    termo_config_defaults(&badcfg);
    snprintf(badcfg.font_path, sizeof(badcfg.font_path), "%s",
             "/nonexistent/termo-render-font.ttf");
    Renderer *bad = NULL;
    char berr[256] = {0};
    CHECK(!renderer_init(&bad, window, sdl, &badcfg, 1.0f, berr,
                         sizeof(berr)));
    CHECK(berr[0] != '\0');
  }

  TermoConfig cfg;
  termo_config_defaults(&cfg);
  char err[256];
  Renderer *r = NULL;
  CHECK(renderer_init(&r, window, sdl, &cfg, 1.0f, err, sizeof(err)));
  int cw = renderer_cell_width(r);
  int ch = renderer_cell_height(r);
  CHECK(cw > 0 && ch > 0);
  int cols = 320 / cw;
  int rows = 240 / ch;
  CHECK(cols > 10 && rows > 2);
  /* No retained screen texture exists until the first frame is drawn. */
  SDL_Surface *pre = NULL;
  CHECK(!renderer_readback(r, &pre));
  CHECK(pre == NULL);

  TermCallbacks cb = {.userdata = NULL, .write_pty = drain_pty};
  TermOptions opts = {
      .cols = (uint16_t)cols,
      .rows = (uint16_t)rows,
      .cell_width = (uint32_t)cw,
      .cell_height = (uint32_t)ch,
      .theme = cfg.theme,
      .option_as_alt = cfg.option_as_alt,
      .scrollback_lines = 1000,
      .scrollback_bytes = 1024 * 1024,
      .terminfo_name = "xterm-256color",
      .callbacks = cb,
  };
  Term *term = NULL;
  CHECK(term_init(&term, &opts, err, sizeof err));
  const char *text = "Hello \x1b[38;2;255;64;64mRED\x1b[0m";
  term_write(term, (const uint8_t *)text, strlen(text));
  GhosttyRenderStateDirty dirty = term_update_render(term);
  CHECK(dirty != GHOSTTY_RENDER_STATE_DIRTY_FALSE);
  CHECK(renderer_draw(r, term_render_state(term), dirty, (uint16_t)cols,
                      (uint16_t)rows));
  term_render_clean(term);

  SDL_Surface *shot = NULL;
  if (!renderer_readback(r, &shot)) {
    fprintf(stderr, "test_render: renderer_readback failed: %s\n",
            SDL_GetError());
    return 1;
  }
  int text_pixels = 0;
  int red_pixels = 0;
  for (int y = 0; y < shot->h; y++) {
    for (int x = 0; x < shot->w; x++) {
      uint8_t pr = 0, pg = 0, pb = 0, pa = 0;
      if (!SDL_ReadSurfacePixel(shot, x, y, &pr, &pg, &pb, &pa)) continue;
      if (pr != 0x28 || pg != 0x2a || pb != 0x36) text_pixels++;
      if (pr > 180 && pg < 130 && pb < 130) red_pixels++;
    }
  }
  CHECK(text_pixels > 100);
  CHECK(red_pixels > 30);
  uint8_t br = 0, bg = 0, bb = 0, ba = 0;
  CHECK(SDL_ReadSurfacePixel(shot, shot->w - 1, shot->h - 1, &br, &bg, &bb,
                             &ba));
  CHECK(br == 0x28 && bg == 0x2a && bb == 0x36);
  SDL_DestroySurface(shot);

  /* Four spaces must render as four blank cells, not replacement glyphs. */
  term_write(term, (const uint8_t *)"\x1b[?25l\x1b[2J\x1b[H    ", 17);
  dirty = term_update_render(term);
  renderer_invalidate(r);
  CHECK(renderer_draw(r, term_render_state(term), dirty, (uint16_t)cols,
                      (uint16_t)rows));
  term_render_clean(term);
  shot = NULL;
  CHECK(renderer_readback(r, &shot));
  int non_bg = 0;
  for (int y = 0; y < shot->h; y++) {
    for (int x = 0; x < shot->w; x++) {
      uint8_t pr = 0, pg = 0, pb = 0, pa = 0;
      if (!SDL_ReadSurfacePixel(shot, x, y, &pr, &pg, &pb, &pa)) continue;
      if (pr != 0x28 || pg != 0x2a || pb != 0x36) non_bg++;
    }
  }
  SDL_DestroySurface(shot);
  CHECK(non_bg == 0);

  /* Decomposed accent at column 1 must stay in column 1, not leak into the
   * blank column 0 to its left. */
  term_write(term, (const uint8_t *)"\x1b[2J\x1b[H" " e\xcc\x81", 11);
  dirty = term_update_render(term);
  renderer_invalidate(r);
  CHECK(renderer_draw(r, term_render_state(term), dirty, (uint16_t)cols,
                      (uint16_t)rows));
  term_render_clean(term);
  shot = NULL;
  CHECK(renderer_readback(r, &shot));
  int base_non_bg = 0;
  int prev_non_bg = 0;
  for (int y = 0; y < shot->h; y++) {
    for (int x = 0; x < 2 * cw && x < shot->w; x++) {
      uint8_t pr = 0, pg = 0, pb = 0, pa = 0;
      if (!SDL_ReadSurfacePixel(shot, x, y, &pr, &pg, &pb, &pa)) continue;
      if (pr != 0x28 || pg != 0x2a || pb != 0x36) {
        if (x < cw)
          prev_non_bg++;
        else
          base_non_bg++;
      }
    }
  }
  SDL_DestroySurface(shot);
  CHECK(base_non_bg > 0);
  CHECK(prev_non_bg == 0);

  /* Simple color emoji renders in two-cell width with real colors. */
  term_write(term,
             (const uint8_t *)"\x1b[2J\x1b[H\x1b[?25l" "\xf0\x9f\x98\x80", 17);
  dirty = term_update_render(term);
  renderer_invalidate(r);
  CHECK(renderer_draw(r, term_render_state(term), dirty, (uint16_t)cols,
                      (uint16_t)rows));
  term_render_clean(term);
  shot = NULL;
  CHECK(renderer_readback(r, &shot));
  int colorful = 0;
  for (int y = 0; y < shot->h; y++) {
    for (int x = 0; x < shot->w; x++) {
      uint8_t pr = 0, pg = 0, pb = 0, pa = 0;
      if (!SDL_ReadSurfacePixel(shot, x, y, &pr, &pg, &pb, &pa)) continue;
      if (pr > 120 && pg > 60 && pb < 120 && (int)pr - (int)pb > 50)
        colorful++;
    }
  }
  SDL_DestroySurface(shot);
  CHECK(colorful > 30);

  /* Horizontal cursor-only movement must repaint the cursor even when the
   * render state reports no dirty rows. */
  const char *cursor_text = "\x1b[?25h\x1b[2J\x1b[H" "ab";
  term_write(term, (const uint8_t *)cursor_text, strlen(cursor_text));
  dirty = term_update_render(term);
  CHECK(renderer_draw(r, term_render_state(term), dirty, (uint16_t)cols,
                      (uint16_t)rows));
  term_render_clean(term);
  shot = NULL;
  CHECK(renderer_readback(r, &shot));
  CHECK(count_color(shot, 2 * cw, 0, 3 * cw, ch, 0xf8, 0xf8, 0xf2) > 20);
  SDL_DestroySurface(shot);
  term_write(term, (const uint8_t *)"\x1b[1D", 4);
  dirty = term_update_render(term);
  CHECK(dirty == GHOSTTY_RENDER_STATE_DIRTY_FALSE);
  CHECK(renderer_draw(r, term_render_state(term), dirty, (uint16_t)cols,
                      (uint16_t)rows));
  term_render_clean(term);
  shot = NULL;
  CHECK(renderer_readback(r, &shot));
  CHECK(count_color(shot, cw, 0, 2 * cw, ch, 0xf8, 0xf8, 0xf2) > 20);
  CHECK(count_color(shot, 2 * cw, 0, 3 * cw, ch, 0xf8, 0xf8, 0xf2) == 0);
  SDL_DestroySurface(shot);

  /* Partial redraw for a dirty row preserves untouched rows and cells. */
  const char *partial_start = "\x1b[?25l\x1b[2J\x1b[H" "AB";
  term_write(term, (const uint8_t *)partial_start, strlen(partial_start));
  dirty = term_update_render(term);
  renderer_invalidate(r);
  CHECK(renderer_draw(r, term_render_state(term), dirty, (uint16_t)cols,
                      (uint16_t)rows));
  term_render_clean(term);
  shot = NULL;
  CHECK(renderer_readback(r, &shot));
  CHECK(count_non_bg(shot, 0, 0, cw, ch) > 10);
  SDL_DestroySurface(shot);
  const char *partial_more = "\x1b[1;10HCD";
  term_write(term, (const uint8_t *)partial_more, strlen(partial_more));
  dirty = term_update_render(term);
  CHECK(renderer_draw(r, term_render_state(term), dirty, (uint16_t)cols,
                      (uint16_t)rows));
  term_render_clean(term);
  shot = NULL;
  CHECK(renderer_readback(r, &shot));
  CHECK(count_non_bg(shot, 0, 0, cw, ch) > 10);
  CHECK(count_non_bg(shot, 9 * cw, 0, 10 * cw, ch) > 10);
  CHECK(count_color(shot, 5 * cw, 0, 6 * cw, ch, 0x28, 0x2a, 0x36) ==
        cw * ch);
  SDL_DestroySurface(shot);

  /* Selection highlight and styled underline colors are rendered. */
  const char *sel_cmd = "\x1b[?25l\x1b[2J\x1b[H" "abc";
  term_write(term, (const uint8_t *)sel_cmd, strlen(sel_cmd));
  dirty = term_update_render(term);
  renderer_invalidate(r);
  CHECK(renderer_draw(r, term_render_state(term), dirty, (uint16_t)cols,
                      (uint16_t)rows));
  term_render_clean(term);
  CHECK(term_set_selection_viewport(term, 0, 0, 1, 0));
  dirty = term_update_render(term);
  CHECK(renderer_draw(r, term_render_state(term), dirty, (uint16_t)cols,
                      (uint16_t)rows));
  term_render_clean(term);
  shot = NULL;
  CHECK(renderer_readback(r, &shot));
  CHECK(count_color(shot, 0, 0, 2 * cw, ch, 0x44, 0x47, 0x5a) > 50);
  SDL_DestroySurface(shot);
  term_clear_selection(term);
  term_update_render(term);
  term_render_clean(term);

  const char *under_cmd =
      "\x1b[2J\x1b[H\x1b[?25l\x1b[4;58;2;64;128;255mA";
  term_write(term, (const uint8_t *)under_cmd, strlen(under_cmd));
  dirty = term_update_render(term);
  renderer_invalidate(r);
  CHECK(renderer_draw(r, term_render_state(term), dirty, (uint16_t)cols,
                      (uint16_t)rows));
  term_render_clean(term);
  shot = NULL;
  CHECK(renderer_readback(r, &shot));
  CHECK(count_color(shot, 0, 0, cw, ch, 64, 128, 255) > 5);
  SDL_DestroySurface(shot);

  /* Bar and underline cursor shapes draw in the expected cell regions. */
  const char *bar_cursor = "\x1b[?25h\x1b[2J\x1b[H\x1b[6 q";
  term_write(term, (const uint8_t *)bar_cursor, strlen(bar_cursor));
  dirty = term_update_render(term);
  renderer_invalidate(r);
  CHECK(renderer_draw(r, term_render_state(term), dirty, (uint16_t)cols,
                      (uint16_t)rows));
  term_render_clean(term);
  shot = NULL;
  CHECK(renderer_readback(r, &shot));
  CHECK(count_color(shot, 0, 0, cw, ch, 0xf8, 0xf8, 0xf2) > 0);
  {
    uint8_t pr = 0, pg = 0, pb = 0, pa = 0;
    CHECK(SDL_ReadSurfacePixel(shot, cw - 1, ch / 2, &pr, &pg, &pb, &pa));
    CHECK(pr == 0x28 && pg == 0x2a && pb == 0x36);
  }
  SDL_DestroySurface(shot);

  const char *under_cursor = "\x1b[2J\x1b[H\x1b[4 q";
  term_write(term, (const uint8_t *)under_cursor, strlen(under_cursor));
  dirty = term_update_render(term);
  renderer_invalidate(r);
  CHECK(renderer_draw(r, term_render_state(term), dirty, (uint16_t)cols,
                      (uint16_t)rows));
  term_render_clean(term);
  shot = NULL;
  CHECK(renderer_readback(r, &shot));
  {
    uint8_t pr = 0, pg = 0, pb = 0, pa = 0;
    CHECK(SDL_ReadSurfacePixel(shot, 0, ch - 1, &pr, &pg, &pb, &pa));
    CHECK(pr == 0xf8 && pg == 0xf8 && pb == 0xf2);
    CHECK(SDL_ReadSurfacePixel(shot, 0, 0, &pr, &pg, &pb, &pa));
    CHECK(pr == 0x28 && pg == 0x2a && pb == 0x36);
  }
  SDL_DestroySurface(shot);

  /* Window resize recreates the retained screen texture at the new size. */
  CHECK(SDL_SetWindowSize(window, 400, 300));
  SDL_PumpEvents();
  SDL_Event pump;
  while (SDL_PollEvent(&pump)) {
  }
  renderer_invalidate(r);
  dirty = term_update_render(term);
  CHECK(renderer_draw(r, term_render_state(term), dirty, (uint16_t)cols,
                      (uint16_t)rows));
  term_render_clean(term);
  shot = NULL;
  CHECK(renderer_readback(r, &shot));
  CHECK(shot->w == 400 && shot->h == 300);
  {
    uint8_t pr = 0, pg = 0, pb = 0, pa = 0;
    CHECK(SDL_ReadSurfacePixel(shot, shot->w - 1, shot->h - 1, &pr, &pg, &pb,
                               &pa));
    CHECK(pr == 0x28 && pg == 0x2a && pb == 0x36);
  }
  SDL_DestroySurface(shot);
  CHECK(SDL_SetWindowSize(window, 320, 240));
  SDL_PumpEvents();
  while (SDL_PollEvent(&pump)) {
  }
  renderer_invalidate(r);
  dirty = term_update_render(term);
  CHECK(renderer_draw(r, term_render_state(term), dirty, (uint16_t)cols,
                      (uint16_t)rows));
  term_render_clean(term);
  shot = NULL;
  CHECK(renderer_readback(r, &shot));
  CHECK(shot->w == 320 && shot->h == 240);
  SDL_DestroySurface(shot);

  /* A failed font reload leaves the previous font usable. */
  {
    TermoConfig bad = cfg;
    snprintf(bad.font_path, sizeof(bad.font_path), "%s",
             "/nonexistent/termo-reload-font.ttf");
    CHECK(!renderer_reload_font(r, &bad, 1.0f, err, sizeof(err)));
    CHECK(err[0] != '\0');
    CHECK(renderer_cell_width(r) == cw);
    CHECK(renderer_cell_height(r) == ch);
  }

  /* Display scale changes reload metrics and force a complete redraw. */
  CHECK(renderer_reload_font(r, &cfg, 2.0f, err, sizeof(err)));
  int cw2 = renderer_cell_width(r);
  int ch2 = renderer_cell_height(r);
  CHECK(cw2 > cw && ch2 > ch);
  const char *scale_text = "\x1b[?25l\x1b[2J\x1b[HHi";
  term_write(term, (const uint8_t *)scale_text, strlen(scale_text));
  dirty = term_update_render(term);
  CHECK(renderer_draw(r, term_render_state(term), dirty, (uint16_t)cols,
                      (uint16_t)rows));
  term_render_clean(term);
  shot = NULL;
  CHECK(renderer_readback(r, &shot));
  CHECK(count_non_bg(shot, 0, 0, shot->w, shot->h) > 10);
  SDL_DestroySurface(shot);
  CHECK(renderer_reload_font(r, &cfg, 1.0f, err, sizeof(err)));
  CHECK(renderer_cell_width(r) == cw);
  CHECK(renderer_cell_height(r) == ch);

  /* Large-scale glyph and emoji atlas exhaustion resets caches cleanly. */
  CHECK(renderer_reload_font(r, &cfg, 4.0f, err, sizeof(err)));
  int cw4 = renderer_cell_width(r);
  int ch4 = renderer_cell_height(r);
  CHECK(cw4 > cw && ch4 > ch);
  CHECK(term_resize(term, 200, 20, (uint32_t)cw4, (uint32_t)ch4));
  {
    const size_t glyph_count = 1500;
    size_t cap = 64 + glyph_count * 4;
    char *payload = malloc(cap);
    CHECK(payload != NULL);
    size_t off = 0;
    off += (size_t)snprintf(payload + off, cap - off,
                            "\x1b[?25l\x1b[2J\x1b[H");
    for (size_t i = 0; i < glyph_count; i++) {
      uint32_t cp = 0x100000u + (uint32_t)i;
      payload[off++] = (char)(0xf0 | (cp >> 18));
      payload[off++] = (char)(0x80 | ((cp >> 12) & 0x3f));
      payload[off++] = (char)(0x80 | ((cp >> 6) & 0x3f));
      payload[off++] = (char)(0x80 | (cp & 0x3f));
    }
    term_write(term, (const uint8_t *)payload, off);
    free(payload);
    dirty = term_update_render(term);
    renderer_invalidate(r);
    CHECK(renderer_draw(r, term_render_state(term), dirty, 200, 20));
    term_render_clean(term);
    shot = NULL;
    CHECK(renderer_readback(r, &shot));
    CHECK(count_non_bg(shot, 0, 0, shot->w, shot->h) > 10);
    SDL_DestroySurface(shot);

    const size_t emoji_count = 768;
    cap = 64 + emoji_count * 4;
    payload = malloc(cap);
    CHECK(payload != NULL);
    off = 0;
    off += (size_t)snprintf(payload + off, cap - off,
                            "\x1b[?25l\x1b[2J\x1b[H");
    for (size_t i = 0; i < emoji_count; i++) {
      uint32_t cp = 0x1F300u + (uint32_t)i;
      payload[off++] = (char)(0xf0 | (cp >> 18));
      payload[off++] = (char)(0x80 | ((cp >> 12) & 0x3f));
      payload[off++] = (char)(0x80 | ((cp >> 6) & 0x3f));
      payload[off++] = (char)(0x80 | (cp & 0x3f));
    }
    term_write(term, (const uint8_t *)payload, off);
    free(payload);
    dirty = term_update_render(term);
    renderer_invalidate(r);
    CHECK(renderer_draw(r, term_render_state(term), dirty, 200, 20));
    term_render_clean(term);
    shot = NULL;
    CHECK(renderer_readback(r, &shot));
    CHECK(count_non_bg(shot, 0, 0, shot->w, shot->h) > 100);
    SDL_DestroySurface(shot);
  }
  CHECK(renderer_reload_font(r, &cfg, 1.0f, err, sizeof(err)));
  CHECK(renderer_cell_width(r) == cw);
  CHECK(renderer_cell_height(r) == ch);

  renderer_free(r);
  term_free(term);
  SDL_DestroyRenderer(sdl);
  SDL_DestroyWindow(window);
  SDL_Quit();
  printf("test_render: ok (%d text pixels, %d red pixels)\n", text_pixels,
         red_pixels);
  return 0;
}
