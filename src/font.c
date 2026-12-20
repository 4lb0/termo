#include "font.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb/stb_truetype.h"

#include <ft2build.h>
#include FT_FREETYPE_H

typedef struct {
  FT_Library lib;
  FT_Face face;
  int pixel_size;
} EmojiState;

typedef struct {
  stbtt_fontinfo info;
  bool valid;
} FontInfo;

static bool file_exists(const char *path) {
  struct stat st;
  return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static bool read_file(const char *path, unsigned char **out, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  if (!f) return false;
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return false;
  }
  long size = ftell(f);
  if (size <= 0 || size > 128 * 1024 * 1024) {
    fclose(f);
    return false;
  }
  rewind(f);
  unsigned char *buf = malloc((size_t)size);
  if (!buf) {
    fclose(f);
    return false;
  }
  if (fread(buf, 1, (size_t)size, f) != (size_t)size) {
    free(buf);
    fclose(f);
    return false;
  }
  fclose(f);
  *out = buf;
  *out_len = (size_t)size;
  return true;
}

typedef struct {
  uint32_t off;
  uint32_t len;
  bool present;
} FontTable;

static uint16_t font_u16(const unsigned char *p) {
  return (uint16_t)((p[0] << 8) | p[1]);
}

static uint32_t font_u32(const unsigned char *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static bool font_tag_is(const unsigned char *p, const char tag[4]) {
  return p[0] == (unsigned char)tag[0] && p[1] == (unsigned char)tag[1] &&
         p[2] == (unsigned char)tag[2] && p[3] == (unsigned char)tag[3];
}

static bool valid_sfnt_magic(uint32_t v) {
  return v == 0x00010000u || v == 0x4f54544fu /* OTTO */ ||
         v == 0x74727565u /* true */ || v == 0x74797031u /* typ1 */;
}

static bool valid_cmap_subtable(const unsigned char *cmap, uint32_t cmap_len,
                                uint32_t sub) {
  if (sub > cmap_len || cmap_len - sub < 4) return false;
  const unsigned char *p = cmap + sub;
  uint32_t remain = cmap_len - sub;
  uint16_t format = font_u16(p);
  if (format == 0 || format == 2 || format == 4 || format == 6) {
    if (remain < 6) return false;
    uint16_t length = font_u16(p + 2);
    if (length < 6 || length > remain) return false;
    if (format == 0 && length < 262) return false;
    if (format == 2 && length < 6 + 512) return false;
    if (format == 4) {
      if (length < 16) return false;
      uint16_t seg_count_x2 = font_u16(p + 6);
      if ((seg_count_x2 & 1) || seg_count_x2 == 0) return false;
      uint32_t seg_count = seg_count_x2 / 2;
      if ((uint64_t)16 + (uint64_t)seg_count * 8 > length) return false;
    }
    if (format == 6) {
      if (length < 10) return false;
      uint16_t count = font_u16(p + 8);
      if ((uint32_t)10 + (uint32_t)count * 2 > length) return false;
    }
    return true;
  }
  if (format == 12 || format == 13) {
    if (remain < 16) return false;
    uint32_t length = font_u32(p + 4);
    if (length < 16 || length > remain) return false;
    uint32_t groups = font_u32(p + 12);
    if ((uint64_t)groups > ((uint64_t)length - 16) / 12) return false;
    return true;
  }
  if (format == 14) {
    if (remain < 10) return false;
    uint32_t length = font_u32(p + 2);
    if (length < 10 || length > remain) return false;
    uint32_t records = font_u32(p + 6);
    if ((uint64_t)records > ((uint64_t)length - 10) / 11) return false;
    return true;
  }
  return false;
}

static bool valid_name_table(const unsigned char *data, FontTable t) {
  if (t.len < 6) return false;
  const unsigned char *nt = data + t.off;
  uint16_t count = font_u16(nt + 2);
  uint16_t string_offset = font_u16(nt + 4);
  if ((size_t)count > ((size_t)t.len - 6) / 12) return false;
  if (string_offset > t.len) return false;
  for (uint16_t i = 0; i < count; i++) {
    const unsigned char *rec = nt + 6 + 12 * i;
    uint16_t len = font_u16(rec + 8);
    uint16_t off = font_u16(rec + 10);
    uint32_t pos = (uint32_t)string_offset + off;
    if (pos > t.len || len > t.len - pos) return false;
  }
  return true;
}

/* stb_truetype trusts its input. Structurally validate the SFNT directory and
 * the tables it reads on initialization so malformed files are rejected
 * instead of causing out-of-bounds reads. */
static bool validate_font_data(const unsigned char *data, size_t len,
                               int *out_offset) {
  if (!data || len < 12 || len > 0x7fffffffu) return false;
  uint32_t base = 0;
  if (font_tag_is(data, "ttcf")) {
    if (len < 16) return false;
    uint32_t version = font_u32(data + 4);
    if (version != 0x00010000u && version != 0x00020000u) return false;
    uint32_t count = font_u32(data + 8);
    if (count == 0 || count > (len - 12) / 4) return false;
    base = font_u32(data + 12);
  } else {
    if (!valid_sfnt_magic(font_u32(data))) return false;
  }
  if (base > len || len - base < 12) return false;
  const unsigned char *font = data + base;
  size_t font_len = len - base;
  if (!valid_sfnt_magic(font_u32(font))) return false;
  uint16_t num_tables = font_u16(font + 4);
  if (num_tables == 0 ||
      (size_t)num_tables > (font_len - 12) / 16)
    return false;

  FontTable head = {0}, hhea = {0}, hmtx = {0}, cmap = {0};
  FontTable maxp = {0}, glyf = {0}, loca = {0}, cff = {0}, name = {0};
  for (uint16_t i = 0; i < num_tables; i++) {
    const unsigned char *rec = font + 12 + 16 * i;
    uint32_t off = font_u32(rec + 8);
    uint32_t tlen = font_u32(rec + 12);
    if (off > len || tlen > len - off) return false;
    FontTable t = {.off = off, .len = tlen, .present = true};
    if (font_tag_is(rec, "head")) head = t;
    else if (font_tag_is(rec, "hhea")) hhea = t;
    else if (font_tag_is(rec, "hmtx")) hmtx = t;
    else if (font_tag_is(rec, "cmap")) cmap = t;
    else if (font_tag_is(rec, "maxp")) maxp = t;
    else if (font_tag_is(rec, "glyf")) glyf = t;
    else if (font_tag_is(rec, "loca")) loca = t;
    else if (font_tag_is(rec, "CFF ")) cff = t;
    else if (font_tag_is(rec, "name")) name = t;
  }

  if (!head.present || head.len < 54 || !hhea.present || hhea.len < 36 ||
      !hmtx.present || !cmap.present || !maxp.present || maxp.len < 6 ||
      !name.present)
    return false;
  uint16_t num_hmetrics = font_u16(data + hhea.off + 34);
  if (num_hmetrics == 0 || (uint32_t)num_hmetrics * 4u > hmtx.len)
    return false;
  uint16_t num_glyphs = font_u16(data + maxp.off + 4);
  if (num_glyphs == 0) return false;
  uint16_t loc_format = font_u16(data + head.off + 50);
  if (loc_format > 1) return false;

  if (cmap.len < 4) return false;
  const unsigned char *cmap_data = data + cmap.off;
  if (font_u16(cmap_data) != 0) return false;
  uint16_t cmap_tables = font_u16(cmap_data + 2);
  if (cmap_tables == 0 || (uint32_t)4 + (uint32_t)cmap_tables * 8 > cmap.len)
    return false;
  for (uint16_t i = 0; i < cmap_tables; i++) {
    uint32_t sub = font_u32(cmap_data + 4 + 8 * i + 4);
    if (!valid_cmap_subtable(cmap_data, cmap.len, sub)) return false;
  }
  if (!valid_name_table(data, name)) return false;

  if (glyf.present) {
    if (!loca.present) return false;
    uint32_t entry = loc_format ? 4u : 2u;
    if ((uint64_t)(num_glyphs + 1u) * entry > loca.len) return false;
    uint32_t prev = 0;
    for (uint32_t i = 0; i <= num_glyphs; i++) {
      uint32_t off = loc_format
                         ? font_u32(data + loca.off + i * 4)
                         : (uint32_t)font_u16(data + loca.off + i * 2) * 2u;
      if (off < prev || off > glyf.len) return false;
      prev = off;
    }
  } else if (!cff.present || cff.len < 4) {
    return false;
  }
  *out_offset = (int)base;
  return true;
}

static bool init_font_face(FontInfo *fi, unsigned char *data, size_t len) {
  fi->valid = false;
  int offset = 0;
  if (!validate_font_data(data, len, &offset)) return false;
  if (!stbtt_InitFont(&fi->info, data, offset)) return false;
  fi->valid = true;
  return true;
}

static bool join_path(char *out, size_t cap, const char *dir, const char *name) {
  int n = snprintf(out, cap, "%s/%s", dir, name);
  return n > 0 && (size_t)n < cap;
}

static void normalize_family(const char *family, char *out, size_t cap) {
  size_t j = 0;
  for (size_t i = 0; family[i] && j + 1 < cap; i++) {
    unsigned char c = (unsigned char)family[i];
    if (isalnum(c)) {
      out[j++] = (char)c;
    }
  }
  out[j] = '\0';
}

static bool family_is_jetbrains(const char *family) {
  char lower[256];
  size_t j = 0;
  for (size_t i = 0; family[i] && j + 1 < sizeof(lower); i++) {
    unsigned char c = (unsigned char)family[i];
    if (isalnum(c)) lower[j++] = (char)tolower(c);
  }
  lower[j] = '\0';
  return strstr(lower, "jetbrains") != NULL;
}

static bool name_bytes_contain_jetbrains(const unsigned char *s, int len) {
  char buf[512];
  size_t n = 0;
  for (int i = 0; i < len && n + 1 < sizeof(buf); i++) {
    unsigned char c = s[i];
    if (c == 0) continue; /* UTF-16BE ASCII has zero high bytes */
    if (c < 128) buf[n++] = (char)tolower(c);
  }
  buf[n] = '\0';
  return strstr(buf, "jetbrains") != NULL;
}

static bool font_is_jetbrains(const stbtt_fontinfo *info) {
  static const int ids[] = {16, 1, 4, 6};
  for (size_t k = 0; k < sizeof(ids) / sizeof(ids[0]); k++) {
    int len = 0;
    const char *s =
        stbtt_GetFontNameString(info, &len, 3, 1, 0x409, ids[k]);
    if (s && len > 0 && name_bytes_contain_jetbrains((const unsigned char *)s, len))
      return true;
    s = stbtt_GetFontNameString(info, &len, 1, 0, 0, ids[k]);
    if (s && len > 0 && name_bytes_contain_jetbrains((const unsigned char *)s, len))
      return true;
  }
  return false;
}

static bool find_in_dirs(const char *const *dirs, size_t ndirs,
                         const char *const *names, size_t nnames, char *out,
                         size_t out_cap) {
  char path[1024];
  for (size_t d = 0; d < ndirs; d++) {
    for (size_t n = 0; n < nnames; n++) {
      if (join_path(path, sizeof(path), dirs[d], names[n]) &&
          file_exists(path)) {
        if (snprintf(out, out_cap, "%s", path) < (int)out_cap) return true;
      }
    }
  }
  return false;
}

static size_t collect_font_dirs(const char *dirs[], size_t max_dirs) {
  size_t n = 0;
  const char *home = getenv("HOME");
  const char *userprofile = getenv("USERPROFILE");
  static char user_dirs[6][1024];
  size_t ud = 0;

  if (home && home[0]) {
    const char *sub[] = {"/Library/Fonts", "/.fonts", "/.local/share/fonts"};
    for (size_t i = 0; i < 3 && ud < 6; i++) {
      int len = snprintf(user_dirs[ud], sizeof(user_dirs[ud]), "%s%s", home,
                         sub[i]);
      if (len > 0 && (size_t)len < sizeof(user_dirs[ud])) dirs[n++] = user_dirs[ud++];
    }
  }
  if (userprofile && userprofile[0] && ud < 6) {
    int len = snprintf(user_dirs[ud], sizeof(user_dirs[ud]),
                       "%s\\AppData\\Local\\Microsoft\\Windows\\Fonts",
                       userprofile);
    if (len > 0 && (size_t)len < sizeof(user_dirs[ud])) dirs[n++] = user_dirs[ud++];
  }
  static const char *sys[] = {
      "/opt/homebrew/share/fonts",
      "/usr/local/share/fonts",
      "/Library/Fonts",
      "/System/Library/Fonts",
      "/System/Library/Fonts/Supplemental",
      "/usr/share/fonts",
      "/usr/share/fonts/truetype",
      "/usr/share/fonts/truetype/dejavu",
      "/usr/share/fonts/truetype/liberation",
      "/usr/share/fonts/truetype/jetbrains-mono",
      "/usr/share/fonts/TTF",
      "/usr/share/fonts/opentype",
      "C:\\Windows\\Fonts",
  };
  for (size_t i = 0; i < sizeof(sys) / sizeof(sys[0]) && n < max_dirs; i++)
    dirs[n++] = sys[i];
  return n;
}

static bool find_regular_font(const TermoConfig *config, const char *dirs[],
                              size_t ndirs, char *out, size_t out_cap) {
  if (config->font_path[0]) {
    if (!file_exists(config->font_path)) return false;
    return snprintf(out, out_cap, "%s", config->font_path) < (int)out_cap;
  }

  char norm[128];
  normalize_family(config->font_family, norm, sizeof(norm));
  char configured[8][256];
  size_t nc = 0;
  if (norm[0]) {
    snprintf(configured[nc++], 256, "%sNL-Regular.ttf", norm);
    snprintf(configured[nc++], 256, "%s-Regular.ttf", norm);
    snprintf(configured[nc++], 256, "%s-Regular.otf", norm);
    snprintf(configured[nc++], 256, "%s.ttf", norm);
    snprintf(configured[nc++], 256, "%s[wdth,wght].ttf", norm);
    snprintf(configured[nc++], 256, "%s[wght].ttf", norm);
  }
  const char *names[24];
  size_t nn = 0;
  for (size_t i = 0; i < nc; i++) names[nn++] = configured[i];
  static const char *fallbacks[] = {
      "JetBrainsMonoNLNerdFontMono-Regular.ttf",
      "JetBrainsMonoNerdFontMono-Regular.ttf",
      "JetBrainsMonoNLNerdFont-Regular.ttf",
      "JetBrainsMonoNerdFont-Regular.ttf",
      "JetBrainsMonoNLNerdFontPropo-Regular.ttf",
      "JetBrainsMonoNerdFontPropo-Regular.ttf",
      "JetBrainsMonoNL-Regular.ttf",
      "JetBrainsMono-Regular.ttf",
      "JetBrainsMono[wght].ttf",
      "JetBrainsMonoNL[wght].ttf",
  };
  for (size_t i = 0; i < sizeof(fallbacks) / sizeof(fallbacks[0]); i++)
    names[nn++] = fallbacks[i];
  return find_in_dirs(dirs, ndirs, names, nn, out, out_cap);
}

static bool derive_style_path(const char *regular, TermoFontStyle style,
                              char *out, size_t out_cap) {
  if (style == TERMO_FONT_REGULAR) {
    return snprintf(out, out_cap, "%s", regular) < (int)out_cap;
  }
  const char *suffix = NULL;
  switch (style) {
    case TERMO_FONT_BOLD: suffix = "Bold"; break;
    case TERMO_FONT_ITALIC: suffix = "Italic"; break;
    case TERMO_FONT_BOLD_ITALIC: suffix = "BoldItalic"; break;
    default: return false;
  }
  const char *base = strrchr(regular, '/');
  if (!base) base = strrchr(regular, '\\');
  base = base ? base + 1 : regular;
  const char *dot = strrchr(base, '.');
  if (!dot) return false;
  size_t base_len = (size_t)(dot - base);
  char stem[512];
  if (base_len >= sizeof(stem)) return false;
  memcpy(stem, base, base_len);
  stem[base_len] = '\0';

  char *style_marker = strstr(stem, "Regular");
  if (!style_marker) style_marker = strstr(stem, "NL");
  char candidate[1024];
  if (style_marker && strstr(stem, "Regular")) {
    size_t prefix = (size_t)(style_marker - stem);
    snprintf(candidate, sizeof(candidate), "%.*s%s%s", (int)prefix, stem,
             suffix, dot);
  } else {
    /* Fonts named without a Regular marker: replace trailing style or append. */
    const char *known[] = {"BoldItalic", "Italic", "Bold", "Medium", "Light"};
    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
      size_t klen = strlen(known[i]);
      if (base_len >= klen && strcmp(stem + base_len - klen, known[i]) == 0) {
        stem[base_len - klen] = '\0';
        break;
      }
    }
    snprintf(candidate, sizeof(candidate), "%s%s%s", stem, suffix, dot);
  }

  char dir_part[1024];
  size_t dir_len = (size_t)(base - regular);
  if (dir_len >= sizeof(dir_part)) return false;
  memcpy(dir_part, regular, dir_len);
  dir_part[dir_len] = '\0';
  char full[1024];
  if (dir_len > 0) {
    join_path(full, sizeof(full), dir_part, candidate);
  } else {
    snprintf(full, sizeof(full), "%s", candidate);
  }
  if (file_exists(full)) return snprintf(out, out_cap, "%s", full) < (int)out_cap;
  return false;
}

bool termo_font_load(TermoFont *font, const TermoConfig *config,
                     float pixel_scale, char *err, size_t err_cap) {
  memset(font, 0, sizeof(*font));
  FontInfo *infos = calloc(TERMO_FONT_STYLE_COUNT, sizeof(*infos));
  if (!infos) {
    snprintf(err, err_cap, "out of memory");
    return false;
  }
  font->info_storage = infos;

  if (!config->font_path[0] && !family_is_jetbrains(config->font_family)) {
    snprintf(err, err_cap,
             "only JetBrains Mono fonts are supported (got '%s')",
             config->font_family);
    termo_font_free(font);
    return false;
  }

  const char *dirs[64];
  size_t ndirs = collect_font_dirs(dirs, 64);
  char regular_path[1024];
  if (!find_regular_font(config, dirs, ndirs, regular_path,
                         sizeof(regular_path))) {
    snprintf(err, err_cap,
             "no JetBrains Mono font found for '%s'; install JetBrains Mono "
             "or JetBrainsMono Nerd Font Mono",
             config->font_family);
    termo_font_free(font);
    return false;
  }
  snprintf(font->resolved_path, sizeof(font->resolved_path), "%s",
           regular_path);

  unsigned char *data = NULL;
  size_t len = 0;
  if (!read_file(regular_path, &data, &len) ||
      !init_font_face(&infos[TERMO_FONT_REGULAR], data, len)) {
    free(data);
    snprintf(err, err_cap, "failed to load JetBrains Mono font %s",
             regular_path);
    termo_font_free(font);
    return false;
  }
  font->data[TERMO_FONT_REGULAR] = data;
  font->data_len[TERMO_FONT_REGULAR] = len;
  if (!font_is_jetbrains(&infos[TERMO_FONT_REGULAR].info)) {
    snprintf(err, err_cap, "font %s is not a JetBrains Mono font",
             regular_path);
    termo_font_free(font);
    return false;
  }
  font->available[TERMO_FONT_REGULAR] = true;
  font->style_loaded[TERMO_FONT_REGULAR] = true;
  for (int style = 1; style < TERMO_FONT_STYLE_COUNT; style++) {
    char path[1024];
    if (derive_style_path(regular_path, (TermoFontStyle)style, path,
                          sizeof(path)))
      snprintf(font->style_paths[style], sizeof(font->style_paths[style]),
               "%s", path);
    font->available[style] = true;
  }

  font->pixel_size = config->font_size * pixel_scale;
  if (font->pixel_size < 4.0f) font->pixel_size = 4.0f;
  stbtt_fontinfo *reg = &infos[TERMO_FONT_REGULAR].info;
  int asc = 0, desc = 0, gap = 0;
  stbtt_GetFontVMetrics(reg, &asc, &desc, &gap);
  /* Map the font's em square to the requested point size in pixels, matching
   * normal font-size semantics (JetBrains Mono's line metrics are 1.32em). */
  font->scale = stbtt_ScaleForMappingEmToPixels(reg, font->pixel_size);
  font->ascent = (int)ceilf(asc * font->scale);
  font->descent = (int)floorf(desc * font->scale);
  font->line_gap = (int)ceilf(gap * font->scale);
  if (font->line_gap < 0) font->line_gap = 0;
  font->cell_height = font->ascent - font->descent + font->line_gap;
  if (font->cell_height < (int)ceilf(font->pixel_size)) {
    font->cell_height = (int)ceilf(font->pixel_size);
  }
  font->baseline = font->ascent + font->line_gap / 2;

  int adv = 0, lsb = 0;
  stbtt_GetCodepointHMetrics(reg, 'M', &adv, &lsb);
  if (adv <= 0) stbtt_GetCodepointHMetrics(reg, '0', &adv, &lsb);
  if (adv <= 0) stbtt_GetFontVMetrics(reg, &asc, &desc, &gap);
  font->cell_width = adv > 0 ? (int)ceilf(adv * font->scale) : (int)ceilf(font->pixel_size * 0.6f);
  if (font->cell_width < 1) font->cell_width = 1;
  return true;
}

void termo_font_free(TermoFont *font) {
  if (!font) return;
  for (int i = 0; i < TERMO_FONT_STYLE_COUNT; i++) {
    free(font->data[i]);
    font->data[i] = NULL;
    font->data_len[i] = 0;
    font->available[i] = false;
    font->style_loaded[i] = false;
    font->style_paths[i][0] = '\0';
  }
  free(font->info_storage);
  font->info_storage = NULL;
  EmojiState *es = font->emoji_state;
  if (es) {
    if (es->face) FT_Done_Face(es->face);
    if (es->lib) FT_Done_FreeType(es->lib);
    free(es);
    font->emoji_state = NULL;
  }
}

static const stbtt_fontinfo *style_info(TermoFont *font,
                                        TermoFontStyle style) {
  FontInfo *infos = font->info_storage;
  if (!infos || !infos[TERMO_FONT_REGULAR].valid) return NULL;
  if (style < 0 || style >= TERMO_FONT_STYLE_COUNT) style = TERMO_FONT_REGULAR;
  if (!font->style_loaded[style]) {
    const char *path = font->style_paths[style];
    if (path[0]) {
      unsigned char *data = NULL;
      size_t len = 0;
      if (read_file(path, &data, &len) &&
          init_font_face(&infos[style], data, len)) {
        font->data[style] = data;
        font->data_len[style] = len;
        font->style_loaded[style] = true;
      } else {
        free(data);
        font->style_paths[style][0] = '\0';
      }
    }
    if (!font->style_loaded[style]) {
      /* Fall back to the regular face. */
      infos[style] = infos[TERMO_FONT_REGULAR];
      font->style_loaded[style] = true;
    }
  }
  if (!infos[style].valid) return &infos[TERMO_FONT_REGULAR].info;
  return &infos[style].info;
}

/* JetBrains Mono (all variants, including Nerd Font) omits the dashed arrows
 * U+21E0-U+21E3 used by Powerlevel10k's git status. Fall back to the matching
 * solid arrow glyph U+2190-U+2193 that JetBrains Mono does include. */
static uint32_t missing_arrow_fallback(uint32_t cp) {
  switch (cp) {
    case 0x21E0: return 0x2190; /* ⇠ -> ← */
    case 0x21E1: return 0x2191; /* ⇡ -> ↑ */
    case 0x21E2: return 0x2192; /* ⇢ -> → */
    case 0x21E3: return 0x2193; /* ⇣ -> ↓ */
    default: return cp;
  }
}

bool termo_font_has_glyph(TermoFont *font, TermoFontStyle style,
                          uint32_t codepoint) {
  const stbtt_fontinfo *info = style_info(font, style);
  if (!info) return false;
  if (codepoint > 0x10FFFF) return false;
  if (stbtt_FindGlyphIndex(info, (int)codepoint) != 0) return true;
  uint32_t fallback = missing_arrow_fallback(codepoint);
  return fallback != codepoint &&
         stbtt_FindGlyphIndex(info, (int)fallback) != 0;
}

bool termo_font_rasterize(TermoFont *font, TermoFontStyle style,
                          uint32_t codepoint, TermoGlyphBitmap *out) {
  memset(out, 0, sizeof(*out));
  const stbtt_fontinfo *info = style_info(font, style);
  if (!info || codepoint > 0x10FFFF) return false;
  if (stbtt_FindGlyphIndex(info, (int)codepoint) == 0) {
    codepoint = missing_arrow_fallback(codepoint);
    if (stbtt_FindGlyphIndex(info, (int)codepoint) == 0) return false;
  }

  /* Empty glyphs such as U+0020 (space) have zero-size boxes. Treat them as
   * successfully rasterized blanks instead of falling back to U+FFFD. */
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  stbtt_GetCodepointBitmapBox(info, (int)codepoint, font->scale, font->scale,
                              &x0, &y0, &x1, &y1);
  out->width = x1 - x0;
  out->height = y1 - y0;
  out->xoff = x0;
  out->yoff = y0;
  if (out->width <= 0 || out->height <= 0) {
    out->width = 0;
    out->height = 0;
    out->bitmap = NULL;
    return true;
  }

  unsigned char *bitmap = stbtt_GetCodepointBitmap(
      info, font->scale, font->scale, (int)codepoint, &out->width, &out->height,
      &out->xoff, &out->yoff);
  if (!bitmap) return false;
  out->bitmap = bitmap;
  return true;
}

void termo_glyph_bitmap_free(TermoGlyphBitmap *bitmap) {
  if (!bitmap) return;
  free(bitmap->bitmap);
  bitmap->bitmap = NULL;
}

static EmojiState *emoji_state_init(TermoFont *font) {
  EmojiState *es = calloc(1, sizeof(*es));
  if (!es) return NULL;
  if (FT_Init_FreeType(&es->lib) != 0) {
    free(es);
    return NULL;
  }
  const char *env_path = getenv("TERMO_EMOJI_FONT");
  const char *paths[10];
  size_t np = 0;
  if (env_path && env_path[0]) paths[np++] = env_path;
  paths[np++] = "/System/Library/Fonts/Apple Color Emoji.ttc";
  paths[np++] = "/System/Library/Fonts/Supplemental/Apple Color Emoji.ttc";
  paths[np++] = "/usr/share/fonts/truetype/noto/NotoColorEmoji.ttf";
  paths[np++] = "/usr/share/fonts/noto/NotoColorEmoji.ttf";
  paths[np++] = "/usr/share/fonts/truetype/noto/NotoColorEmoji-Regular.ttf";
  paths[np++] = "/usr/share/fonts/google-noto-emoji/NotoColorEmoji.ttf";
  paths[np++] = "C:\\Windows\\Fonts\\seguiemj.ttf";
  paths[np++] = "C:\\Windows\\Fonts\\seguisym.ttf";
  for (size_t i = 0; i < np; i++) {
    if (!paths[i] || !paths[i][0]) continue;
    if (FT_New_Face(es->lib, paths[i], 0, &es->face) == 0) break;
  }
  if (!es->face) {
    FT_Done_FreeType(es->lib);
    free(es);
    return NULL;
  }
  es->pixel_size = 0;
  font->emoji_state = es;
  return es;
}

bool termo_font_rasterize_emoji(TermoFont *font, uint32_t codepoint,
                                int pixel_size, TermoColorGlyph *out) {
  memset(out, 0, sizeof(*out));
  if (!font || pixel_size < 4) return false;
  EmojiState *es = font->emoji_state;
  if (!es) es = emoji_state_init(font);
  if (!es || !es->face) return false;
  FT_UInt glyph = FT_Get_Char_Index(es->face, (FT_ULong)codepoint);
  if (glyph == 0) return false;
  if (es->pixel_size != pixel_size) {
    if (es->face->num_fixed_sizes > 0) {
      /* Bitmap-only color fonts (Apple Color Emoji, CBDT/sbix) only accept
       * discrete strikes. Pick the strike whose line height best matches the
       * requested pixel size (bitmap sides are roughly 0.75 * line height). */
      int best = 0;
      int best_diff = 0x7fffffff;
      int want = pixel_size * 4 / 3;
      for (int i = 0; i < es->face->num_fixed_sizes; i++) {
        int h = es->face->available_sizes[i].height;
        int diff = h > want ? h - want : want - h;
        if (diff < best_diff) {
          best_diff = diff;
          best = i;
        }
      }
      if (FT_Select_Size(es->face, best) != 0) return false;
    } else if (FT_Set_Pixel_Sizes(es->face, 0, (FT_UInt)pixel_size) != 0) {
      return false;
    }
    es->pixel_size = pixel_size;
  }
  if (FT_Load_Glyph(es->face, glyph, FT_LOAD_COLOR | FT_LOAD_RENDER) != 0)
    return false;
  FT_Bitmap *b = &es->face->glyph->bitmap;
  if (b->width == 0 || b->rows == 0) return false;
  if (b->pixel_mode != FT_PIXEL_MODE_BGRA) return false;
  int w = (int)b->width;
  int h = (int)b->rows;
  uint8_t *rgba = malloc((size_t)w * (size_t)h * 4u);
  if (!rgba) return false;
  for (int y = 0; y < h; y++) {
    const uint8_t *src;
    if (b->pitch >= 0)
      src = b->buffer + (size_t)y * (size_t)b->pitch;
    else
      src = b->buffer + (size_t)(h - 1 - y) * (size_t)(-b->pitch);
    uint8_t *dst = rgba + (size_t)y * (size_t)w * 4u;
    for (int x = 0; x < w; x++) {
      dst[x * 4 + 0] = src[x * 4 + 2];
      dst[x * 4 + 1] = src[x * 4 + 1];
      dst[x * 4 + 2] = src[x * 4 + 0];
      dst[x * 4 + 3] = src[x * 4 + 3];
    }
  }
  out->rgba = rgba;
  out->width = w;
  out->height = h;
  return true;
}

void termo_color_glyph_free(TermoColorGlyph *glyph) {
  if (!glyph) return;
  free(glyph->rgba);
  glyph->rgba = NULL;
}
