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
  CHECK(strstr(font.resolved_path, "JetBrainsMono") != NULL);
  CHECK(termo_font_has_glyph(&font, TERMO_FONT_REGULAR, 'A'));
  CHECK(termo_font_has_glyph(&font, TERMO_FONT_BOLD, 'M'));
  if (strstr(font.resolved_path, "NerdFont")) {
    /* Powerline/nerd glyphs used by prompts (branch icon and powerline arrow). */
    CHECK(termo_font_has_glyph(&font, TERMO_FONT_REGULAR, 0xE0A0));
    CHECK(termo_font_has_glyph(&font, TERMO_FONT_REGULAR, 0xE0B0));
  }
  /* Powerlevel10k git-status arrows are missing from JetBrains Mono; they map
   * to the matching solid arrows. */
  for (uint32_t cp = 0x21E0; cp <= 0x21E3; cp++) {
    CHECK(termo_font_has_glyph(&font, TERMO_FONT_REGULAR, cp));
    TermoGlyphBitmap arrow;
    CHECK(termo_font_rasterize(&font, TERMO_FONT_REGULAR, cp, &arrow));
    CHECK(arrow.width > 0 && arrow.height > 0);
    CHECK(arrow.bitmap != NULL);
    termo_glyph_bitmap_free(&arrow);
  }
  int cw1 = font.cell_width;
  TermoGlyphBitmap bm;
  CHECK(termo_font_rasterize(&font, TERMO_FONT_REGULAR, 'M', &bm));
  CHECK(bm.bitmap != NULL);
  CHECK(bm.width > 0 && bm.height > 0);
  termo_glyph_bitmap_free(&bm);

  /* Space is an empty glyph, not a missing glyph. */
  memset(&bm, 0xaa, sizeof(bm));
  CHECK(termo_font_rasterize(&font, TERMO_FONT_REGULAR, ' ', &bm));
  CHECK(bm.width == 0 && bm.height == 0);
  CHECK(bm.bitmap == NULL);
  termo_glyph_bitmap_free(&bm);

  /* Simple color emoji via the lazily loaded system emoji font. */
  const char *emoji_path = getenv("TERMO_EMOJI_FONT");
  if (!emoji_path) emoji_path = "/System/Library/Fonts/Apple Color Emoji.ttc";
  FILE *emoji_probe = fopen(emoji_path, "rb");
  if (emoji_probe) {
    fclose(emoji_probe);
    TermoColorGlyph cg;
    CHECK(termo_font_rasterize_emoji(&font, 0x1F600, font.cell_height, &cg));
    CHECK(cg.rgba != NULL);
    CHECK(cg.width > 0 && cg.height > 0);
    bool opaque_color = false;
    for (int i = 0; i < cg.width * cg.height; i++) {
      uint8_t r = cg.rgba[i * 4 + 0];
      uint8_t g = cg.rgba[i * 4 + 1];
      uint8_t b = cg.rgba[i * 4 + 2];
      uint8_t a = cg.rgba[i * 4 + 3];
      if (a > 200 && r > 150 && g > 80 && b < 120) {
        opaque_color = true;
        break;
      }
    }
    CHECK(opaque_color);
    termo_color_glyph_free(&cg);
  }
  termo_font_free(&font);

  CHECK(termo_font_load(&font, &cfg, 2.0f, err, sizeof(err)));
  CHECK(font.cell_width > cw1);
  termo_font_free(&font);

  /* Non-JetBrains families and files are rejected. */
  termo_config_defaults(&cfg);
  snprintf(cfg.font_family, sizeof(cfg.font_family), "%s", "Menlo");
  CHECK(!termo_font_load(&font, &cfg, 1.0f, err, sizeof(err)));
  CHECK(strstr(err, "JetBrains") != NULL);

  termo_config_defaults(&cfg);
  const char *other = "/System/Library/Fonts/Menlo.ttc";
  FILE *probe = fopen(other, "rb");
  if (!probe) {
    other = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf";
    probe = fopen(other, "rb");
  }
  if (probe) {
    fclose(probe);
    snprintf(cfg.font_path, sizeof(cfg.font_path), "%s", other);
    CHECK(!termo_font_load(&font, &cfg, 1.0f, err, sizeof(err)));
    CHECK(strstr(err, "JetBrains") != NULL);
  }
  printf("test_font: ok\n");
  return 0;
}
