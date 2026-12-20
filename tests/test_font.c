#include "config.h"
#include "font.h"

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
  TermoConfig cfg;
  termo_config_defaults(&cfg);
  char err[256];
  TermoFont font;
  if (!termo_font_load(&font, &cfg, 1.0f, err, sizeof(err))) {
    fprintf(stderr, "test_font: %s\n", err);
    return 1;
  }
  CHECK(font.cell_width > 0);
  CHECK(font.cell_height > 0);
  CHECK(font.cell_height >= font.cell_width);
  CHECK(font.resolved_path[0] != '\0');
  CHECK(termo_font_has_glyph(&font, TERMO_FONT_REGULAR, 'A'));
  CHECK(termo_font_has_glyph(&font, TERMO_FONT_BOLD, 'M'));
  int cw1 = font.cell_width;
  TermoGlyphBitmap bm;
  CHECK(termo_font_rasterize(&font, TERMO_FONT_REGULAR, 'M', &bm));
  CHECK(bm.bitmap != NULL);
  CHECK(bm.width > 0 && bm.height > 0);
  termo_glyph_bitmap_free(&bm);
  termo_font_free(&font);

  CHECK(termo_font_load(&font, &cfg, 2.0f, err, sizeof(err)));
  CHECK(font.cell_width > cw1);
  termo_font_free(&font);
  printf("test_font: ok\n");
  return 0;
}
