#include "renderer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ATLAS_SIZE 1024
#define GLYPH_CACHE_SIZE 4096
#define COLOR_ATLAS_SIZE 1024
#define COLOR_GLYPH_CACHE_SIZE 1024

typedef struct {
  uint32_t cp;
  uint8_t style;
  uint8_t valid;
  int16_t x, y;
  uint16_t w, h;
  int16_t xoff, yoff;
} GlyphEntry;

typedef struct {
  uint32_t cp;
  uint8_t valid;
  int16_t x, y;
  uint16_t w, h;
} ColorGlyphEntry;

struct Renderer {
  SDL_Window *window;
  SDL_Renderer *sdl;
  TermoFont font;
  SDL_Texture *atlas;
  SDL_Texture *color_atlas;
  SDL_Texture *screen;
  GhosttyRenderStateRowIterator rows;
  GhosttyRenderStateRowCells cells;
  int screen_w;
  int screen_h;
  int atlas_x;
  int atlas_y;
  int atlas_row_h;
  int color_atlas_x;
  int color_atlas_y;
  int color_atlas_row_h;
  uint8_t *scratch;
  size_t scratch_cap;
  GlyphEntry cache[GLYPH_CACHE_SIZE];
  ColorGlyphEntry color_cache[COLOR_GLYPH_CACHE_SIZE];
  bool force_full;
  int prev_cursor_y;
  bool prev_cursor_visible;
  bool have_last_colors;
  GhosttyRenderStateColors last_colors;
  TermoTheme theme;
  uint8_t sel_r, sel_g, sel_b;
};

static void set_sel_color(Renderer *r, TermoTheme theme) {
  r->theme = theme;
  if (theme == TERMO_THEME_LIGHT) {
    r->sel_r = 0xb6;
    r->sel_g = 0xd7;
    r->sel_b = 0xff;
  } else {
    r->sel_r = 0x26;
    r->sel_g = 0x4f;
    r->sel_b = 0x78;
  }
}

static bool ensure_scratch(Renderer *r, size_t need) {
  if (need <= r->scratch_cap) return true;
  uint8_t *p = realloc(r->scratch, need);
  if (!p) return false;
  r->scratch = p;
  r->scratch_cap = need;
  return true;
}

static void clear_glyph_cache(Renderer *r) {
  memset(r->cache, 0, sizeof(r->cache));
  r->atlas_x = 1;
  r->atlas_y = 1;
  r->atlas_row_h = 0;
}

static void clear_color_glyph_cache(Renderer *r) {
  memset(r->color_cache, 0, sizeof(r->color_cache));
  r->color_atlas_x = 1;
  r->color_atlas_y = 1;
  r->color_atlas_row_h = 0;
}

static uint32_t glyph_hash(uint32_t cp, uint8_t style) {
  uint32_t h = cp * 2654435761u ^ (uint32_t)style * 0x9e3779b1u;
  return h & (GLYPH_CACHE_SIZE - 1);
}

static GlyphEntry *cache_lookup(Renderer *r, uint32_t cp, uint8_t style,
                                bool *found) {
  uint32_t idx = glyph_hash(cp, style);
  for (uint32_t probe = 0; probe < GLYPH_CACHE_SIZE; probe++) {
    GlyphEntry *e = &r->cache[(idx + probe) & (GLYPH_CACHE_SIZE - 1)];
    if (!e->valid) {
      *found = false;
      return e;
    }
    if (e->cp == cp && e->style == style) {
      *found = true;
      return e;
    }
  }
  *found = false;
  return NULL;
}

static bool is_blank_codepoint(uint32_t cp) {
  if (cp == 0x20 || cp == 0x00A0 || cp == 0x1680 || cp == 0x202F ||
      cp == 0x205F || cp == 0x3000)
    return true;
  if (cp >= 0x2000 && cp <= 0x200A) return true;
  if (cp >= 0xFE00 && cp <= 0xFE0F) return true;   /* variation selectors */
  if (cp >= 0xE0100 && cp <= 0xE01EF) return true; /* VS supplement */
  if (cp == 0x200B || cp == 0x200C || cp == 0x200D) return true;
  return false;
}

static bool glyph_get(Renderer *r, TermoFontStyle style, uint32_t cp,
                      GlyphEntry *out) {
  bool found = false;
  GlyphEntry *slot = cache_lookup(r, cp, (uint8_t)style, &found);
  if (found) {
    *out = *slot;
    return true;
  }
  if (!slot) return false;

  if (is_blank_codepoint(cp)) {
    GlyphEntry blank;
    memset(&blank, 0, sizeof(blank));
    blank.cp = cp;
    blank.style = (uint8_t)style;
    blank.valid = 1;
    *slot = blank;
    *out = blank;
    return true;
  }

  TermoGlyphBitmap bm;
  if (!termo_font_rasterize(&r->font, style, cp, &bm)) {
    /* Missing glyph: fall back to U+FFFD, otherwise caller draws a box. */
    if (cp != 0xFFFDu &&
        termo_font_rasterize(&r->font, style, 0xFFFDu, &bm)) {
      cp = 0xFFFDu;
      slot->cp = cp;
    } else {
      return false;
    }
  }

  GlyphEntry g;
  memset(&g, 0, sizeof(g));
  g.cp = cp;
  g.style = (uint8_t)style;
  g.valid = 1;
  g.w = (uint16_t)bm.width;
  g.h = (uint16_t)bm.height;
  g.xoff = (int16_t)bm.xoff;
  g.yoff = (int16_t)bm.yoff;

  if (bm.width > 0 && bm.height > 0) {
    if (bm.width + 2 > ATLAS_SIZE || bm.height + 2 > ATLAS_SIZE) {
      termo_glyph_bitmap_free(&bm);
      return false;
    }
    if (r->atlas_x + bm.width + 1 > ATLAS_SIZE) {
      r->atlas_x = 1;
      r->atlas_y += r->atlas_row_h + 1;
      r->atlas_row_h = 0;
    }
    if (r->atlas_y + bm.height + 1 > ATLAS_SIZE) {
      clear_glyph_cache(r);
      slot = cache_lookup(r, cp, (uint8_t)style, &found);
      if (!slot) {
        termo_glyph_bitmap_free(&bm);
        return false;
      }
      r->atlas_x = 1;
      r->atlas_y = 1;
    }
    size_t need = (size_t)bm.width * (size_t)bm.height * 4u;
    if (!ensure_scratch(r, need)) {
      termo_glyph_bitmap_free(&bm);
      return false;
    }
    for (int i = 0; i < bm.width * bm.height; i++) {
      uint8_t *px = r->scratch + (size_t)i * 4u;
      px[0] = 255;
      px[1] = 255;
      px[2] = 255;
      px[3] = bm.bitmap[i];
    }
    SDL_Rect rect = {.x = r->atlas_x, .y = r->atlas_y, .w = bm.width, .h = bm.height};
    SDL_UpdateTexture(r->atlas, &rect, r->scratch, bm.width * 4);
    g.x = (int16_t)r->atlas_x;
    g.y = (int16_t)r->atlas_y;
    r->atlas_x += bm.width + 1;
    if (bm.height > r->atlas_row_h) r->atlas_row_h = bm.height;
  }
  termo_glyph_bitmap_free(&bm);
  *slot = g;
  *out = g;
  return true;
}

bool renderer_init(Renderer **out, SDL_Window *window, SDL_Renderer *sdl,
                   const TermoConfig *config, float pixel_scale, char *err,
                   size_t err_cap) {
  Renderer *r = calloc(1, sizeof(*r));
  if (!r) {
    snprintf(err, err_cap, "out of memory");
    return false;
  }
  r->window = window;
  r->sdl = sdl;
  r->prev_cursor_y = -1;
  r->force_full = true;
  set_sel_color(r, config->theme);
  if (!termo_font_load(&r->font, config, pixel_scale, err, err_cap)) {
    free(r);
    return false;
  }
  r->atlas = SDL_CreateTexture(sdl, SDL_PIXELFORMAT_RGBA32,
                               SDL_TEXTUREACCESS_STATIC, ATLAS_SIZE, ATLAS_SIZE);
  if (!r->atlas) {
    snprintf(err, err_cap, "failed to create glyph atlas: %s", SDL_GetError());
    termo_font_free(&r->font);
    free(r);
    return false;
  }
  SDL_SetTextureBlendMode(r->atlas, SDL_BLENDMODE_BLEND);
  SDL_SetTextureScaleMode(r->atlas, SDL_SCALEMODE_NEAREST);
  if (ghostty_render_state_row_iterator_new(NULL, &r->rows) != GHOSTTY_SUCCESS ||
      ghostty_render_state_row_cells_new(NULL, &r->cells) != GHOSTTY_SUCCESS) {
    snprintf(err, err_cap, "failed to create render state iterators");
    if (r->rows) ghostty_render_state_row_iterator_free(r->rows);
    if (r->cells) ghostty_render_state_row_cells_free(r->cells);
    SDL_DestroyTexture(r->atlas);
    termo_font_free(&r->font);
    free(r);
    return false;
  }
  clear_glyph_cache(r);
  clear_color_glyph_cache(r);
  *out = r;
  return true;
}

static bool is_emoji_candidate(uint32_t cp) {
  if (cp >= 0x1F000 && cp <= 0x1FAFF) return true;
  if (cp >= 0x1F1E6 && cp <= 0x1F1FF) return true;
  if (cp >= 0x2300 && cp <= 0x23FF) return true;
  if (cp >= 0x2600 && cp <= 0x27BF) return true;
  if (cp >= 0x2B00 && cp <= 0x2BFF) return true;
  if (cp == 0x203C || cp == 0x2049 || cp == 0x2139 || cp == 0x24C2 ||
      cp == 0x25AA || cp == 0x25AB || cp == 0x25B6 || cp == 0x25C0 ||
      cp == 0x25FB || cp == 0x25FC || cp == 0x25FD || cp == 0x25FE)
    return true;
  return false;
}

static uint32_t color_glyph_hash(uint32_t cp) {
  return (cp * 2654435761u) & (COLOR_GLYPH_CACHE_SIZE - 1);
}

static ColorGlyphEntry *color_cache_lookup(Renderer *r, uint32_t cp,
                                           bool *found) {
  uint32_t idx = color_glyph_hash(cp);
  for (uint32_t probe = 0; probe < COLOR_GLYPH_CACHE_SIZE; probe++) {
    ColorGlyphEntry *e =
        &r->color_cache[(idx + probe) & (COLOR_GLYPH_CACHE_SIZE - 1)];
    if (!e->valid) {
      *found = false;
      return e;
    }
    if (e->cp == cp) {
      *found = true;
      return e;
    }
  }
  *found = false;
  return NULL;
}

static bool color_glyph_get(Renderer *r, uint32_t cp, ColorGlyphEntry *out) {
  bool found = false;
  ColorGlyphEntry *slot = color_cache_lookup(r, cp, &found);
  if (found) {
    *out = *slot;
    return true;
  }
  if (!slot) return false;
  TermoColorGlyph cg;
  if (!termo_font_rasterize_emoji(&r->font, cp, r->font.cell_height, &cg))
    return false;
  if (cg.width + 2 > COLOR_ATLAS_SIZE || cg.height + 2 > COLOR_ATLAS_SIZE) {
    termo_color_glyph_free(&cg);
    return false;
  }
  if (!r->color_atlas) {
    r->color_atlas = SDL_CreateTexture(r->sdl, SDL_PIXELFORMAT_RGBA32,
                                       SDL_TEXTUREACCESS_STATIC,
                                       COLOR_ATLAS_SIZE, COLOR_ATLAS_SIZE);
    if (!r->color_atlas) {
      termo_color_glyph_free(&cg);
      return false;
    }
    SDL_SetTextureBlendMode(r->color_atlas,
                            SDL_BLENDMODE_BLEND_PREMULTIPLIED);
    SDL_SetTextureScaleMode(r->color_atlas, SDL_SCALEMODE_LINEAR);
  }
  if (r->color_atlas_x + cg.width + 1 > COLOR_ATLAS_SIZE) {
    r->color_atlas_x = 1;
    r->color_atlas_y += r->color_atlas_row_h + 1;
    r->color_atlas_row_h = 0;
  }
  if (r->color_atlas_y + cg.height + 1 > COLOR_ATLAS_SIZE) {
    clear_color_glyph_cache(r);
    slot = color_cache_lookup(r, cp, &found);
    if (!slot) {
      termo_color_glyph_free(&cg);
      return false;
    }
  }
  size_t need = (size_t)cg.width * (size_t)cg.height * 4u;
  if (!ensure_scratch(r, need)) {
    termo_color_glyph_free(&cg);
    return false;
  }
  memcpy(r->scratch, cg.rgba, need);
  SDL_Rect rect = {.x = r->color_atlas_x,
                   .y = r->color_atlas_y,
                   .w = cg.width,
                   .h = cg.height};
  SDL_UpdateTexture(r->color_atlas, &rect, r->scratch, cg.width * 4);
  ColorGlyphEntry entry;
  memset(&entry, 0, sizeof(entry));
  entry.cp = cp;
  entry.valid = 1;
  entry.x = (int16_t)r->color_atlas_x;
  entry.y = (int16_t)r->color_atlas_y;
  entry.w = (uint16_t)cg.width;
  entry.h = (uint16_t)cg.height;
  r->color_atlas_x += cg.width + 1;
  if (cg.height > r->color_atlas_row_h) r->color_atlas_row_h = cg.height;
  termo_color_glyph_free(&cg);
  *slot = entry;
  *out = entry;
  return true;
}

static void draw_color_emoji(Renderer *r, const ColorGlyphEntry *g, float x,
                             float y, int cell_w, int cell_h, int span) {
  if (g->w == 0 || g->h == 0) return;
  int total_w = cell_w * span;
  int side = cell_h < total_w ? cell_h : total_w;
  if (side <= 0) return;
  float dx = x + (float)(total_w - side) / 2.0f;
  float dy = y + (float)(cell_h - side) / 2.0f;
  SDL_FRect src = {.x = (float)g->x,
                   .y = (float)g->y,
                   .w = (float)g->w,
                   .h = (float)g->h};
  SDL_FRect dst = {.x = dx, .y = dy, .w = (float)side, .h = (float)side};
  SDL_RenderTexture(r->sdl, r->color_atlas, &src, &dst);
}

void renderer_free(Renderer *r) {
  if (!r) return;
  if (r->rows) ghostty_render_state_row_iterator_free(r->rows);
  if (r->cells) ghostty_render_state_row_cells_free(r->cells);
  if (r->atlas) SDL_DestroyTexture(r->atlas);
  if (r->color_atlas) SDL_DestroyTexture(r->color_atlas);
  if (r->screen) SDL_DestroyTexture(r->screen);
  free(r->scratch);
  termo_font_free(&r->font);
  free(r);
}

bool renderer_reload_font(Renderer *r, const TermoConfig *config,
                          float pixel_scale, char *err, size_t err_cap) {
  TermoFont next;
  if (!termo_font_load(&next, config, pixel_scale, err, err_cap)) return false;
  termo_font_free(&r->font);
  r->font = next;
  clear_glyph_cache(r);
  clear_color_glyph_cache(r);
  set_sel_color(r, config->theme);
  r->force_full = true;
  r->prev_cursor_y = -1;
  r->have_last_colors = false;
  return true;
}

static bool rgb_equal(GhosttyColorRgb a, GhosttyColorRgb b) {
  return a.r == b.r && a.g == b.g && a.b == b.b;
}

static bool colors_equal(const GhosttyRenderStateColors *a,
                         const GhosttyRenderStateColors *b) {
  return rgb_equal(a->background, b->background) &&
         rgb_equal(a->foreground, b->foreground) &&
         rgb_equal(a->cursor, b->cursor) &&
         a->cursor_has_value == b->cursor_has_value &&
         memcmp(a->palette, b->palette, sizeof(a->palette)) == 0;
}

int renderer_cell_width(const Renderer *r) { return r->font.cell_width; }
int renderer_cell_height(const Renderer *r) { return r->font.cell_height; }

void renderer_invalidate(Renderer *r) {
  if (r) r->force_full = true;
}

static SDL_Color rgb_to_sdl(GhosttyColorRgb c) {
  SDL_Color out = {.r = c.r, .g = c.g, .b = c.b, .a = 255};
  return out;
}

static GhosttyColorRgb selection_rgb(const Renderer *r) {
  GhosttyColorRgb c = {.r = r->sel_r, .g = r->sel_g, .b = r->sel_b};
  return c;
}

static void draw_glyph(Renderer *r, const GlyphEntry *g, float x, float baseline,
                       SDL_Color fg, SDL_Color *last_fg) {
  if (g->w == 0 || g->h == 0) return;
  if (fg.r != last_fg->r || fg.g != last_fg->g || fg.b != last_fg->b ||
      fg.a != last_fg->a) {
    SDL_SetTextureColorMod(r->atlas, fg.r, fg.g, fg.b);
    SDL_SetTextureAlphaMod(r->atlas, fg.a);
    *last_fg = fg;
  }
  SDL_FRect src = {.x = (float)g->x,
                   .y = (float)g->y,
                   .w = (float)g->w,
                   .h = (float)g->h};
  SDL_FRect dst = {.x = x + (float)g->xoff,
                   .y = baseline + (float)g->yoff,
                   .w = (float)g->w,
                   .h = (float)g->h};
  SDL_RenderTexture(r->sdl, r->atlas, &src, &dst);
}

static void fill_rect(SDL_Renderer *sdl, float x, float y, float w, float h,
                      SDL_Color color) {
  if (w <= 0 || h <= 0) return;
  SDL_SetRenderDrawColor(sdl, color.r, color.g, color.b, color.a);
  SDL_FRect rect = {.x = x, .y = y, .w = w, .h = h};
  SDL_RenderFillRect(sdl, &rect);
}

static void draw_cell(Renderer *r, GhosttyRenderStateRowCells cells,
                      const GhosttyRenderStateColors *colors,
                      GhosttyStyle *style, bool has_style, uint32_t *cps,
                      size_t cp_len, int col, int row, int cell_w, int cell_h,
                      bool selected, bool cursor_block, GhosttyColorRgb cursor_rgb,
                      SDL_Color *last_fg) {
  GhosttyColorRgb fg = colors->foreground;
  GhosttyColorRgb bg = colors->background;
  bool explicit_bg = false;
  if (has_style) {
    GhosttyColorRgb cell_fg, cell_bg;
    if (ghostty_render_state_row_cells_get(
            cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_FG_COLOR,
            &cell_fg) == GHOSTTY_SUCCESS)
      fg = cell_fg;
    if (ghostty_render_state_row_cells_get(
            cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_BG_COLOR,
            &cell_bg) == GHOSTTY_SUCCESS) {
      bg = cell_bg;
      explicit_bg = true;
    }
  }

  if (selected && !explicit_bg) bg = selection_rgb(r);
  if (has_style && (style->flags & GHOSTTY_STYLE_FLAG_INVERSE)) {
    GhosttyColorRgb tmp = fg;
    fg = bg;
    bg = tmp;
    explicit_bg = true;
  }
  if (has_style && (style->flags & GHOSTTY_STYLE_FLAG_FAINT)) {
    /* Blend fg toward bg by ~35%. */
    fg.r = (uint8_t)((fg.r * 65 + bg.r * 35) / 100);
    fg.g = (uint8_t)((fg.g * 65 + bg.g * 35) / 100);
    fg.b = (uint8_t)((fg.b * 65 + bg.b * 35) / 100);
  }

  float x = (float)(col * cell_w);
  float y = (float)(row * cell_h);
  if (cursor_block) {
    bg = cursor_rgb;
    fg = colors->background;
  }

  if (cursor_block || explicit_bg) {
    fill_rect(r->sdl, x, y, (float)cell_w, (float)cell_h, rgb_to_sdl(bg));
  }

  if (cp_len > 0 && !(has_style && (style->flags & GHOSTTY_STYLE_FLAG_INVISIBLE))) {
    GhosttyCell raw_cell = 0;
    GhosttyCellWide wide = GHOSTTY_CELL_WIDE_NARROW;
    if (ghostty_render_state_row_cells_get(
            cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_RAW,
            &raw_cell) == GHOSTTY_SUCCESS) {
      ghostty_cell_get(raw_cell, GHOSTTY_CELL_DATA_WIDE, &wide);
    }
    int span_cells = wide == GHOSTTY_CELL_WIDE_WIDE ? 2 : 1;

    bool drew_color_emoji = false;
    if ((is_emoji_candidate(cps[0]) ||
         (cp_len > 1 && cps[1] == 0xFE0Fu)) &&
        !(has_style && (style->flags & GHOSTTY_STYLE_FLAG_INVISIBLE))) {
      ColorGlyphEntry cg;
      if (color_glyph_get(r, cps[0], &cg)) {
        draw_color_emoji(r, &cg, x, y, cell_w, cell_h, span_cells);
        drew_color_emoji = true;
      }
    }

    if (!drew_color_emoji) {
      TermoFontStyle fs = TERMO_FONT_REGULAR;
      bool bold = has_style && (style->flags & GHOSTTY_STYLE_FLAG_BOLD);
      bool italic = has_style && (style->flags & GHOSTTY_STYLE_FLAG_ITALIC);
      if (bold && italic) fs = TERMO_FONT_BOLD_ITALIC;
      else if (bold) fs = TERMO_FONT_BOLD;
      else if (italic) fs = TERMO_FONT_ITALIC;

      SDL_Color fg_sdl = rgb_to_sdl(fg);
      float baseline = y + (float)r->font.baseline;
      for (size_t i = 0; i < cp_len; i++) {
        if (cps[i] == 0) continue;
        GlyphEntry g;
        /* Combining marks in a grapheme are positioned relative to the pen after
         * the base cell. Without this shift, negative xoff puts accents in the
         * previous cell (decomposed é/ú from macOS/tmux). */
        float gx = i == 0 ? x : x + (float)cell_w;
        if (glyph_get(r, fs, cps[i], &g)) {
          draw_glyph(r, &g, gx, baseline, fg_sdl, last_fg);
        } else if (i == 0) {
          SDL_Color box = fg_sdl;
          box.a = 160;
          fill_rect(r->sdl, x + 1, y + 1, (float)cell_w - 2, 2, box);
          fill_rect(r->sdl, x + 1, y + (float)cell_h - 3, (float)cell_w - 2, 2, box);
          fill_rect(r->sdl, x + 1, y + 1, 2, (float)cell_h - 2, box);
          fill_rect(r->sdl, x + (float)cell_w - 3, y + 1, 2,
                    (float)cell_h - 2, box);
        }
      }
    }
  }

  if (has_style) {
    GhosttyStyleFlags flags = style->flags;
    int ul = GHOSTTY_STYLE_UNDERLINE(*style);
    if (ul != GHOSTTY_SGR_UNDERLINE_NONE) {
      GhosttyColorRgb uc = fg;
      if (style->underline_color.tag == GHOSTTY_STYLE_COLOR_RGB) {
        uc = style->underline_color.value.rgb;
      } else if (style->underline_color.tag == GHOSTTY_STYLE_COLOR_PALETTE) {
        uc = colors->palette[style->underline_color.value.palette];
      }
      SDL_Color u = rgb_to_sdl(uc);
      float th = 2.0f;
      if (ul == GHOSTTY_SGR_UNDERLINE_DOUBLE) {
        fill_rect(r->sdl, x, y + (float)cell_h - 4, (float)cell_w, 1, u);
        fill_rect(r->sdl, x, y + (float)cell_h - 2, (float)cell_w, 1, u);
      } else {
        fill_rect(r->sdl, x, y + (float)cell_h - 2, (float)cell_w, th, u);
      }
    }
    if (flags & GHOSTTY_STYLE_FLAG_STRIKETHROUGH) {
      fill_rect(r->sdl, x, y + (float)cell_h * 0.5f, (float)cell_w, 1.5f,
                rgb_to_sdl(fg));
    }
    if (flags & GHOSTTY_STYLE_FLAG_OVERLINE) {
      fill_rect(r->sdl, x, y, (float)cell_w, 1.5f, rgb_to_sdl(fg));
    }
  }
}

static bool recreate_screen(Renderer *r, int w, int h) {
  if (r->screen) {
    SDL_DestroyTexture(r->screen);
    r->screen = NULL;
  }
  r->screen = SDL_CreateTexture(r->sdl, SDL_PIXELFORMAT_RGBA32,
                                SDL_TEXTUREACCESS_TARGET, w, h);
  if (!r->screen) return false;
  SDL_SetTextureBlendMode(r->screen, SDL_BLENDMODE_NONE);
  SDL_SetTextureScaleMode(r->screen, SDL_SCALEMODE_NEAREST);
  r->screen_w = w;
  r->screen_h = h;
  r->force_full = true;
  r->prev_cursor_y = -1;
  return true;
}

bool renderer_readback(Renderer *r, SDL_Surface **out) {
  *out = NULL;
  if (!r || !r->screen) return false;
  if (!SDL_SetRenderTarget(r->sdl, r->screen)) return false;
  SDL_Surface *surface = SDL_RenderReadPixels(r->sdl, NULL);
  SDL_SetRenderTarget(r->sdl, NULL);
  if (!surface) return false;
  *out = surface;
  return true;
}

bool renderer_draw(Renderer *r, GhosttyRenderState state,
                   GhosttyRenderStateDirty dirty, uint16_t cols,
                   uint16_t rows) {
  int out_w = 0, out_h = 0;
  if (!SDL_GetRenderOutputSize(r->sdl, &out_w, &out_h) || out_w <= 0 || out_h <= 0)
    return false;
  if (!r->screen || r->screen_w != out_w || r->screen_h != out_h) {
    if (!recreate_screen(r, out_w, out_h)) return false;
  }

  GhosttyRenderStateColors colors = GHOSTTY_INIT_SIZED(GhosttyRenderStateColors);
  ghostty_render_state_get(state, GHOSTTY_RENDER_STATE_DATA_COLORS, &colors);
  /* libghostty-vt updates the render-state colors on OSC 4/10/11 but does not
   * always mark the grid dirty. Treat any color/palette change as a full
   * redraw so empty rows and written rows never show different backgrounds. */
  if (!r->have_last_colors || !colors_equal(&colors, &r->last_colors)) {
    r->force_full = true;
    r->last_colors = colors;
    r->have_last_colors = true;
  }
  GhosttyRenderStateCursor cursor = GHOSTTY_INIT_SIZED(GhosttyRenderStateCursor);
  ghostty_render_state_get(state, GHOSTTY_RENDER_STATE_DATA_CURSOR, &cursor);

  uint16_t rs_cols = 0, rs_rows = 0;
  ghostty_render_state_get(state, GHOSTTY_RENDER_STATE_DATA_COLS, &rs_cols);
  ghostty_render_state_get(state, GHOSTTY_RENDER_STATE_DATA_ROWS, &rs_rows);
  if (rs_cols > 0 && rs_cols != cols) cols = rs_cols;
  if (rs_rows > 0 && rs_rows != rows) rows = rs_rows;

  bool full = r->force_full || dirty == GHOSTTY_RENDER_STATE_DIRTY_FULL;
  int cur_y = cursor.viewport_has_value ? (int)cursor.viewport_y : -1;
  bool cur_vis = cursor.visible && cursor.viewport_has_value;
  int prev_y = r->prev_cursor_y;

  if (!full && dirty == GHOSTTY_RENDER_STATE_DIRTY_FALSE) {
    bool cursor_changed = (cur_vis != r->prev_cursor_visible) ||
                          (cur_vis && cur_y != prev_y);
    if (!cursor_changed) return false;
  }

  int cell_w = r->font.cell_width;
  int cell_h = r->font.cell_height;
  SDL_Color bg_sdl = rgb_to_sdl(colors.background);
  GhosttyColorRgb cursor_rgb =
      colors.cursor_has_value ? colors.cursor : colors.foreground;

  if (!SDL_SetRenderTarget(r->sdl, r->screen)) return false;
  SDL_SetRenderDrawBlendMode(r->sdl, SDL_BLENDMODE_BLEND);
  if (full) {
    SDL_SetRenderDrawColor(r->sdl, bg_sdl.r, bg_sdl.g, bg_sdl.b, 255);
    SDL_RenderClear(r->sdl);
  }

  GhosttyRenderStateRowIterator iter = r->rows;
  ghostty_render_state_get(state, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &iter);
  SDL_Color last_fg = {.r = 0, .g = 0, .b = 0, .a = 0};
  bool drew_any_row = false;

  if (iter) {
    while (ghostty_render_state_row_iterator_next(iter)) {
      int32_t vy = -1;
      if (ghostty_render_state_row_get(
              iter, GHOSTTY_RENDER_STATE_ROW_DATA_VIEWPORT_Y, &vy) !=
          GHOSTTY_SUCCESS)
        continue;
      if (vy < 0 || vy >= (int32_t)rows) continue;
      bool row_dirty = false;
      ghostty_render_state_row_get(
          iter, GHOSTTY_RENDER_STATE_ROW_DATA_DIRTY, &row_dirty);
      bool force_this_row = (vy == cur_y && cur_vis) ||
                            (vy == prev_y && r->prev_cursor_visible);
      if (!full && !row_dirty && !force_this_row) continue;

      drew_any_row = true;
      float row_y = (float)(vy * cell_h);
      fill_rect(r->sdl, 0, row_y, (float)(cols * cell_w), (float)cell_h, bg_sdl);

      GhosttyRenderStateRowSelection sel = GHOSTTY_INIT_SIZED(
          GhosttyRenderStateRowSelection);
      bool has_sel = ghostty_render_state_row_get(
                         iter, GHOSTTY_RENDER_STATE_ROW_DATA_SELECTION,
                         &sel) == GHOSTTY_SUCCESS;
      if (has_sel && sel.end_x >= sel.start_x) {
        GhosttyColorRgb sc = selection_rgb(r);
        fill_rect(r->sdl, (float)(sel.start_x * cell_w), row_y,
                  (float)((sel.end_x - sel.start_x + 1) * cell_w),
                  (float)cell_h, rgb_to_sdl(sc));
      }

      GhosttyRenderStateRowCells row_cells = r->cells;
      if (ghostty_render_state_row_get(iter,
                                       GHOSTTY_RENDER_STATE_ROW_DATA_CELLS,
                                       &row_cells) != GHOSTTY_SUCCESS ||
          !row_cells)
        continue;

      int col = 0;
      while (ghostty_render_state_row_cells_next(row_cells)) {
        if (col >= (int)cols) break;
        bool has_style = false;
        ghostty_render_state_row_cells_get(
            row_cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_HAS_STYLING,
            &has_style);
        GhosttyStyle style;
        memset(&style, 0, sizeof(style));
        if (has_style) {
          ghostty_render_state_row_cells_get(
              row_cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE, &style);
        }
        uint32_t cps_stack[32];
        GhosttyCodepointBuffer gb = {.ptr = cps_stack,
                                     .cap = sizeof(cps_stack) / sizeof(cps_stack[0]),
                                     .len = 0};
        GhosttyResult gr = ghostty_render_state_row_cells_get(
            row_cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_BUF, &gb);
        uint32_t *cps = cps_stack;
        size_t cp_len = gb.len;
        uint32_t *heap = NULL;
        if (gr == GHOSTTY_OUT_OF_SPACE && gb.len > gb.cap) {
          heap = malloc(gb.len * sizeof(uint32_t));
          if (heap) {
            GhosttyCodepointBuffer gb2 = {.ptr = heap, .cap = gb.len, .len = 0};
            if (ghostty_render_state_row_cells_get(
                    row_cells,
                    GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_BUF,
                    &gb2) == GHOSTTY_SUCCESS) {
              cps = heap;
              cp_len = gb2.len;
            } else {
              cp_len = gb.cap;
            }
          } else {
            cp_len = gb.cap;
          }
        }
        bool selected = has_sel && col >= sel.start_x && col <= sel.end_x;
        bool cursor_block =
            cur_vis && cursor.visual_style == GHOSTTY_CURSOR_STYLE_BLOCK &&
            vy == cur_y && col == (int)cursor.viewport_x;
        draw_cell(r, row_cells, &colors, &style, has_style, cps, cp_len, col,
                  (int)vy, cell_w, cell_h, selected, cursor_block, cursor_rgb,
                  &last_fg);
        free(heap);
        col++;
      }
    }
  }

  if (cur_vis) {
    float cx = (float)((int)cursor.viewport_x * cell_w);
    float cy = (float)((int)cursor.viewport_y * cell_h);
    SDL_Color cur_sdl = rgb_to_sdl(cursor_rgb);
    if (cursor.visual_style == GHOSTTY_CURSOR_STYLE_BAR) {
      float w = (float)(cell_w / 8 > 1 ? cell_w / 8 : 2);
      fill_rect(r->sdl, cx, cy, w, (float)cell_h, cur_sdl);
    } else if (cursor.visual_style == GHOSTTY_CURSOR_STYLE_UNDERLINE) {
      float h = (float)(cell_h / 10 > 1 ? cell_h / 10 : 2);
      fill_rect(r->sdl, cx, cy + (float)cell_h - h, (float)cell_w, h, cur_sdl);
    } else if (cursor.visual_style == GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW) {
      float t = 2.0f;
      fill_rect(r->sdl, cx, cy, (float)cell_w, t, cur_sdl);
      fill_rect(r->sdl, cx, cy + (float)cell_h - t, (float)cell_w, t, cur_sdl);
      fill_rect(r->sdl, cx, cy, t, (float)cell_h, cur_sdl);
      fill_rect(r->sdl, cx + (float)cell_w - t, cy, t, (float)cell_h, cur_sdl);
    }
  }

  SDL_SetRenderTarget(r->sdl, NULL);
  SDL_SetRenderDrawColor(r->sdl, bg_sdl.r, bg_sdl.g, bg_sdl.b, 255);
  SDL_RenderClear(r->sdl);
  SDL_RenderTexture(r->sdl, r->screen, NULL, NULL);
  SDL_RenderPresent(r->sdl);

  r->prev_cursor_y = cur_y;
  r->prev_cursor_visible = cur_vis;
  r->force_full = false;
  (void)drew_any_row;
  return true;
}
