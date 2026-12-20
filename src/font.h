#ifndef TERMO_FONT_H
#define TERMO_FONT_H

#include "config.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
  TERMO_FONT_REGULAR = 0,
  TERMO_FONT_BOLD = 1,
  TERMO_FONT_ITALIC = 2,
  TERMO_FONT_BOLD_ITALIC = 3,
  TERMO_FONT_STYLE_COUNT = 4,
} TermoFontStyle;

typedef struct {
  unsigned char *bitmap;
  int width;
  int height;
  int xoff;
  int yoff;
} TermoGlyphBitmap;

typedef struct {
  uint8_t *rgba; /* straight/premultiplied RGBA as returned by the emoji font */
  int width;
  int height;
} TermoColorGlyph;

typedef struct {
  unsigned char *data[TERMO_FONT_STYLE_COUNT];
  size_t data_len[TERMO_FONT_STYLE_COUNT];
  void *info_storage; /* aligned stbtt_fontinfo array, kept opaque here */
  void *emoji_state;  /* lazily initialized FreeType emoji face */
  bool available[TERMO_FONT_STYLE_COUNT];
  bool style_loaded[TERMO_FONT_STYLE_COUNT];
  char style_paths[TERMO_FONT_STYLE_COUNT][1024];
  float pixel_size;
  float scale;
  int ascent;
  int descent;
  int line_gap;
  int cell_width;
  int cell_height;
  int baseline;
  char resolved_path[1024];
} TermoFont;

/* Load the configured font at font_size * pixel_scale pixels. Returns false
 * and fills err if no usable font is found. */
bool termo_font_load(TermoFont *font, const TermoConfig *config,
                     float pixel_scale, char *err, size_t err_cap);
void termo_font_free(TermoFont *font);

bool termo_font_has_glyph(TermoFont *font, TermoFontStyle style,
                          uint32_t codepoint);

/* Rasterize one codepoint into an 8-bit coverage bitmap (caller frees with
 * termo_glyph_bitmap_free). Returns false for missing glyphs/errors. Bold and
 * italic sibling faces are loaded lazily on first use. */
bool termo_font_rasterize(TermoFont *font, TermoFontStyle style,
                          uint32_t codepoint, TermoGlyphBitmap *out);
void termo_glyph_bitmap_free(TermoGlyphBitmap *bitmap);

/* Lazy-loaded system color emoji rasterizer (FreeType). Returns false if no
 * emoji font is available or the codepoint has no color glyph. */
bool termo_font_rasterize_emoji(TermoFont *font, uint32_t codepoint,
                                int pixel_size, TermoColorGlyph *out);
void termo_color_glyph_free(TermoColorGlyph *glyph);

#endif
