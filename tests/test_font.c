#include "config.h"
#include "font.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#include <process.h>
#define TERMO_MKDIR(d) _mkdir(d)
#define TERMO_RMDIR(d) _rmdir(d)
#else
#include <sys/stat.h>
#include <unistd.h>
#define TERMO_MKDIR(d) mkdir(d, 0700)
#define TERMO_RMDIR(d) rmdir(d)
#endif

#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
      exit(1);                                                               \
    }                                                                        \
  } while (0)

static bool copy_file(const char *src, const char *dst) {
  FILE *in = fopen(src, "rb");
  if (!in) return false;
  FILE *out = fopen(dst, "wb");
  if (!out) {
    fclose(in);
    return false;
  }
  unsigned char buf[16384];
  size_t n = 0;
  bool ok = true;
  while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
    if (fwrite(buf, 1, n, out) != n) {
      ok = false;
      break;
    }
  }
  if (ferror(in)) ok = false;
  if (fclose(out) != 0) ok = false;
  fclose(in);
  return ok;
}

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
  char test_font_path[1024];
  snprintf(test_font_path, sizeof(test_font_path), "%s", font.resolved_path);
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

  /* All styles are available (falling back to regular when siblings are
   * absent) and rasterize. */
  {
    TermoFont styled;
    termo_config_defaults(&cfg);
    CHECK(termo_font_load(&styled, &cfg, 1.0f, err, sizeof(err)));
    for (int s = 0; s < TERMO_FONT_STYLE_COUNT; s++) {
      CHECK(styled.available[s]);
      CHECK(termo_font_has_glyph(&styled, (TermoFontStyle)s, 'M'));
      TermoGlyphBitmap glyph;
      CHECK(termo_font_rasterize(&styled, (TermoFontStyle)s, 'M', &glyph));
      CHECK(glyph.bitmap != NULL && glyph.width > 0 && glyph.height > 0);
      termo_glyph_bitmap_free(&glyph);
    }
    CHECK(!termo_font_has_glyph(&styled, TERMO_FONT_REGULAR, 0x0378));
    CHECK(!termo_font_rasterize(&styled, TERMO_FONT_REGULAR, 0x0378, &bm));
    CHECK(bm.bitmap == NULL && bm.width == 0 && bm.height == 0);
    CHECK(!termo_font_has_glyph(&styled, TERMO_FONT_REGULAR, 0x110000));
    CHECK(!termo_font_rasterize(&styled, TERMO_FONT_REGULAR, 0x110000, &bm));
    termo_font_free(&styled);
  }

  /* Explicit valid font path and family validation failures. */
  {
    char valid_path[1024];
    snprintf(valid_path, sizeof(valid_path), "%s", font.resolved_path);
    TermoFont explicit_font;
    termo_config_defaults(&cfg);
    snprintf(cfg.font_path, sizeof(cfg.font_path), "%s", valid_path);
    CHECK(termo_font_load(&explicit_font, &cfg, 1.0f, err, sizeof(err)));
    CHECK(strcmp(explicit_font.resolved_path, valid_path) == 0);
    termo_font_free(&explicit_font);

    termo_config_defaults(&cfg);
    snprintf(cfg.font_path, sizeof(cfg.font_path), "%s",
             "/nonexistent/termo-test-font.ttf");
    CHECK(!termo_font_load(&explicit_font, &cfg, 1.0f, err, sizeof(err)));
    CHECK(strstr(err, "no JetBrains Mono font found") != NULL);

    termo_config_defaults(&cfg);
    snprintf(cfg.font_family, sizeof(cfg.font_family), "%s",
             "DefinitelyNotInstalledMono");
    CHECK(!termo_font_load(&explicit_font, &cfg, 1.0f, err, sizeof(err)));
    CHECK(strstr(err, "JetBrains") != NULL);

    termo_config_defaults(&cfg);
    const char *dir = getenv("TMPDIR");
    if (!dir || !dir[0]) dir = getenv("TEMP");
    if (!dir || !dir[0]) dir = "/tmp";
#ifdef _WIN32
    int pid = _getpid();
#else
    int pid = (int)getpid();
#endif
    char bad[1024];
    snprintf(bad, sizeof(bad), "%s/termo-test-bad-%d.ttf", dir, pid);
    FILE *f = fopen(bad, "wb");
    if (f) {
      const char garbage[] = "not a font file";
      fwrite(garbage, 1, sizeof(garbage) - 1, f);
      fclose(f);
      termo_config_defaults(&cfg);
      snprintf(cfg.font_path, sizeof(cfg.font_path), "%s", bad);
      CHECK(!termo_font_load(&explicit_font, &cfg, 1.0f, err, sizeof(err)));
      CHECK(strstr(err, "failed to load JetBrains Mono font") != NULL);

      /* Truncated valid font data is rejected without reading out of bounds. */
      FILE *src = fopen(valid_path, "rb");
      if (src) {
        unsigned char prefix[200];
        size_t got = fread(prefix, 1, sizeof(prefix), src);
        fclose(src);
        if (got > 0) {
          f = fopen(bad, "wb");
          if (f) {
            fwrite(prefix, 1, got, f);
            fclose(f);
            CHECK(!termo_font_load(&explicit_font, &cfg, 1.0f, err,
                                   sizeof(err)));
          }
        }
      }

      /* A plausible SFNT header with out-of-range tables is also rejected. */
      unsigned char fake[12 + 16] = {0};
      fake[0] = 0x00;
      fake[1] = 0x01;
      fake[2] = 0x00;
      fake[3] = 0x00;
      fake[5] = 1; /* one table record */
      memcpy(fake + 12, "head", 4);
      fake[12 + 8 + 3] = 0x10; /* table offset 4096, past EOF */
      fake[12 + 12 + 3] = 54;
      f = fopen(bad, "wb");
      if (f) {
        fwrite(fake, 1, sizeof(fake), f);
        fclose(f);
        CHECK(!termo_font_load(&explicit_font, &cfg, 1.0f, err, sizeof(err)));
      }
      remove(bad);
    }
  }

  /* Missing or corrupt bold/italic siblings fall back lazily to regular. */
  {
    const char *dir = getenv("TMPDIR");
    if (!dir || !dir[0]) dir = getenv("TEMP");
    if (!dir || !dir[0]) dir = "/tmp";
#ifdef _WIN32
    int pid = _getpid();
#else
    int pid = (int)getpid();
#endif
    char famdir[1024], reg[1024], bold[1024];
    snprintf(famdir, sizeof(famdir), "%s/termo-font-family-%d", dir, pid);
    CHECK(TERMO_MKDIR(famdir) == 0);
    snprintf(reg, sizeof(reg), "%s/JetBrainsMonoNL-Regular.ttf", famdir);
    snprintf(bold, sizeof(bold), "%s/JetBrainsMonoNL-Bold.ttf", famdir);
    CHECK(copy_file(test_font_path, reg));
    TermoFont partial;
    TermoConfig pcfg;
    termo_config_defaults(&pcfg);
    snprintf(pcfg.font_path, sizeof(pcfg.font_path), "%s", reg);
    CHECK(termo_font_load(&partial, &pcfg, 1.0f, err, sizeof(err)));
    for (int s = 0; s < TERMO_FONT_STYLE_COUNT; s++)
      CHECK(partial.available[s]);
    CHECK(termo_font_has_glyph(&partial, TERMO_FONT_BOLD, 'M'));
    TermoGlyphBitmap glyph;
    CHECK(termo_font_rasterize(&partial, TERMO_FONT_BOLD, 'M', &glyph));
    termo_glyph_bitmap_free(&glyph);
    termo_font_free(&partial);

    FILE *bf = fopen(bold, "wb");
    CHECK(bf != NULL);
    fputs("not a font", bf);
    fclose(bf);
    CHECK(termo_font_load(&partial, &pcfg, 1.0f, err, sizeof(err)));
    CHECK(termo_font_rasterize(&partial, TERMO_FONT_BOLD, 'M', &glyph));
    CHECK(glyph.bitmap != NULL);
    termo_glyph_bitmap_free(&glyph);
    CHECK(termo_font_rasterize(&partial, TERMO_FONT_ITALIC, 'M', &glyph));
    CHECK(glyph.bitmap != NULL);
    termo_glyph_bitmap_free(&glyph);
    termo_font_free(&partial);
    remove(reg);
    remove(bold);
    CHECK(TERMO_RMDIR(famdir) == 0);
  }

  /* Invalid emoji inputs fail cleanly without allocating. */
  {
    TermoFont emoji_font;
    termo_config_defaults(&cfg);
    CHECK(termo_font_load(&emoji_font, &cfg, 1.0f, err, sizeof(err)));
    TermoColorGlyph cg;
    memset(&cg, 0xaa, sizeof(cg));
    CHECK(!termo_font_rasterize_emoji(&emoji_font, 0x1F600, 0, &cg));
    CHECK(cg.rgba == NULL && cg.width == 0 && cg.height == 0);
    CHECK(!termo_font_rasterize_emoji(&emoji_font, 0x1F600, 3, &cg));
    CHECK(!termo_font_rasterize_emoji(&emoji_font, 0x0378,
                                      emoji_font.cell_height, &cg));
    CHECK(!termo_font_rasterize_emoji(NULL, 0x1F600, 20, &cg));
    if (emoji_path) {
      FILE *emoji_probe2 = fopen(emoji_path, "rb");
      if (emoji_probe2) {
        fclose(emoji_probe2);
        CHECK(termo_font_rasterize_emoji(&emoji_font, 0x1F600,
                                         emoji_font.cell_height + 5, &cg));
        CHECK(cg.rgba != NULL && cg.width > 0 && cg.height > 0);
        termo_color_glyph_free(&cg);
      }
    }
    termo_font_free(&emoji_font);
  }
  termo_font_free(NULL);
  termo_glyph_bitmap_free(NULL);
  termo_color_glyph_free(NULL);
  termo_font_free(&font);

  /* Scaling the pixel density scales cell metrics. */
  termo_config_defaults(&cfg);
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
