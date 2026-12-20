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
      if (pr != 0x0d || pg != 0x11 || pb != 0x17) text_pixels++;
      if (pr > 180 && pg < 130 && pb < 130) red_pixels++;
    }
  }
  CHECK(text_pixels > 100);
  CHECK(red_pixels > 30);
  uint8_t br = 0, bg = 0, bb = 0, ba = 0;
  CHECK(SDL_ReadSurfacePixel(shot, shot->w - 1, shot->h - 1, &br, &bg, &bb,
                             &ba));
  CHECK(br == 0x0d && bg == 0x11 && bb == 0x17);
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
      if (pr != 0x0d || pg != 0x11 || pb != 0x17) non_bg++;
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
      if (pr != 0x0d || pg != 0x11 || pb != 0x17) {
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

  /* Changing default background (e.g. OSC 11 from a TUI) must repaint empty
   * rows too, even when libghostty-vt reports dirty == FALSE. */
  term_write(term, (const uint8_t *)"\x1b]11;#303030\x1b\\", 14);
  (void)term_update_render(term);
  CHECK(renderer_draw(r, term_render_state(term),
                      GHOSTTY_RENDER_STATE_DIRTY_FALSE, (uint16_t)cols,
                      (uint16_t)rows));
  term_render_clean(term);
  shot = NULL;
  CHECK(renderer_readback(r, &shot));
  uint8_t br2 = 0, bg2 = 0, bb2 = 0, ba2 = 0;
  CHECK(SDL_ReadSurfacePixel(shot, shot->w - 1, shot->h - 1, &br2, &bg2, &bb2,
                             &ba2));
  SDL_DestroySurface(shot);
  CHECK(br2 == 0x30 && bg2 == 0x30 && bb2 == 0x30);

  renderer_free(r);
  term_free(term);
  SDL_DestroyRenderer(sdl);
  SDL_DestroyWindow(window);
  SDL_Quit();
  printf("test_render: ok (%d text pixels, %d red pixels)\n", text_pixels,
         red_pixels);
  return 0;
}
