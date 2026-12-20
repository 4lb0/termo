#include "term.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Term {
  GhosttyTerminal terminal;
  GhosttyRenderState render_state;
  GhosttyKeyEncoder key_encoder;
  GhosttyKeyEvent key_event;
  GhosttyMouseEncoder mouse_encoder;
  GhosttyMouseEvent mouse_event;
  TermOptions opts;
  uint16_t cols;
  uint16_t rows;
  uint32_t cell_width;
  uint32_t cell_height;
  bool render_hold;
};

typedef struct {
  uint8_t r, g, b;
} Rgb;

static GhosttyColorRgb rgb(uint8_t r, uint8_t g, uint8_t b) {
  GhosttyColorRgb c = {.r = r, .g = g, .b = b};
  return c;
}

static void apply_theme(Term *t, TermoTheme theme) {
  GhosttyColorRgb palette[256];
  ghostty_color_palette_default(palette);
  GhosttyColorRgb fg, bg, cursor;
  if (theme == TERMO_THEME_LIGHT) {
    bg = rgb(0xff, 0xff, 0xff);
    fg = rgb(0x1f, 0x23, 0x28);
    cursor = rgb(0x1f, 0x23, 0x28);
    static const Rgb ansi[16] = {
        {0x24, 0x29, 0x2f}, {0xcf, 0x22, 0x2e}, {0x11, 0x63, 0x29},
        {0x9a, 0x67, 0x00}, {0x09, 0x69, 0xda}, {0x82, 0x50, 0xdf},
        {0x1b, 0x7c, 0x83}, {0x6e, 0x77, 0x81}, {0x57, 0x60, 0x6a},
        {0xa4, 0x0e, 0x26}, {0x1a, 0x7f, 0x37}, {0x63, 0x3c, 0x01},
        {0x21, 0x8b, 0xff}, {0xa4, 0x75, 0xf9}, {0x31, 0x92, 0xaa},
        {0x8c, 0x95, 0x9f},
    };
    for (int i = 0; i < 16; i++)
      palette[i] = rgb(ansi[i].r, ansi[i].g, ansi[i].b);
  } else {
    /* Dracula palette, matching the tmux config used with termo. */
    bg = rgb(0x28, 0x2a, 0x36);
    fg = rgb(0xf8, 0xf8, 0xf2);
    cursor = rgb(0xf8, 0xf8, 0xf2);
    static const Rgb ansi[16] = {
        {0x21, 0x22, 0x2c}, {0xff, 0x55, 0x55}, {0x50, 0xfa, 0x7b},
        {0xf1, 0xfa, 0x8c}, {0xbd, 0x93, 0xf9}, {0xff, 0x79, 0xc6},
        {0x8b, 0xe9, 0xfd}, {0xf8, 0xf8, 0xf2}, {0x62, 0x72, 0xa4},
        {0xff, 0x6e, 0x6e}, {0x69, 0xff, 0x94}, {0xff, 0xff, 0xa5},
        {0xd6, 0xac, 0xff}, {0xff, 0x92, 0xdf}, {0xa4, 0xff, 0xff},
        {0xff, 0xff, 0xff},
    };
    for (int i = 0; i < 16; i++)
      palette[i] = rgb(ansi[i].r, ansi[i].g, ansi[i].b);
  }
  ghostty_terminal_set(t->terminal, GHOSTTY_TERMINAL_OPT_COLOR_FOREGROUND, &fg);
  ghostty_terminal_set(t->terminal, GHOSTTY_TERMINAL_OPT_COLOR_BACKGROUND, &bg);
  ghostty_terminal_set(t->terminal, GHOSTTY_TERMINAL_OPT_COLOR_CURSOR, &cursor);
  ghostty_terminal_set(t->terminal, GHOSTTY_TERMINAL_OPT_COLOR_PALETTE, palette);
}

static void cb_write_pty(GhosttyTerminal terminal, void *userdata,
                         const uint8_t *data, size_t len) {
  (void)terminal;
  Term *t = userdata;
  if (t->opts.callbacks.write_pty && len)
    t->opts.callbacks.write_pty(t->opts.callbacks.userdata, data, len);
}

static void cb_bell(GhosttyTerminal terminal, void *userdata) {
  (void)terminal;
  Term *t = userdata;
  if (t->opts.callbacks.bell) t->opts.callbacks.bell(t->opts.callbacks.userdata);
}

static void cb_title_changed(GhosttyTerminal terminal, void *userdata) {
  Term *t = userdata;
  GhosttyString title;
  if (ghostty_terminal_get(terminal, GHOSTTY_TERMINAL_DATA_TITLE, &title) !=
      GHOSTTY_SUCCESS)
    return;
  if (t->opts.callbacks.title_changed)
    t->opts.callbacks.title_changed(t->opts.callbacks.userdata,
                                    (const char *)title.ptr, title.len);
}

static void cb_clipboard_write(GhosttyTerminal terminal, void *userdata,
                               const GhosttyClipboardWrite *write) {
  (void)terminal;
  Term *t = userdata;
  if (t->opts.callbacks.clipboard_write) {
    t->opts.callbacks.clipboard_write(t->opts.callbacks.userdata, write);
  } else {
    GhosttyClipboardWriteReply reply = GHOSTTY_INIT_SIZED(
        GhosttyClipboardWriteReply);
    reply.result = GHOSTTY_CLIPBOARD_WRITE_RESULT_UNSUPPORTED;
    write->reply(write, &reply);
  }
}

static void cb_clipboard_read(GhosttyTerminal terminal, void *userdata,
                              const GhosttyClipboardRead *read) {
  (void)terminal;
  Term *t = userdata;
  if (t->opts.callbacks.clipboard_read)
    t->opts.callbacks.clipboard_read(t->opts.callbacks.userdata, read);
}

static bool cb_size(GhosttyTerminal terminal, void *userdata,
                    GhosttySizeReportSize *out_size) {
  (void)terminal;
  Term *t = userdata;
  out_size->rows = t->rows;
  out_size->columns = t->cols;
  out_size->cell_width = t->cell_width;
  out_size->cell_height = t->cell_height;
  return true;
}

static bool cb_color_scheme(GhosttyTerminal terminal, void *userdata,
                            GhosttyColorScheme *out_scheme) {
  (void)terminal;
  Term *t = userdata;
  *out_scheme = t->opts.theme == TERMO_THEME_LIGHT ? GHOSTTY_COLOR_SCHEME_LIGHT
                                                   : GHOSTTY_COLOR_SCHEME_DARK;
  return true;
}

static void cb_render_hold(GhosttyTerminal terminal, void *userdata,
                           bool held) {
  (void)terminal;
  Term *t = userdata;
  t->render_hold = held;
}

bool term_init(Term **out, const TermOptions *options, char *err,
               size_t err_cap) {
  *out = NULL;
  Term *t = calloc(1, sizeof(*t));
  if (!t) {
    snprintf(err, err_cap, "out of memory");
    return false;
  }
  t->opts = *options;
  t->cols = options->cols > 0 ? options->cols : 80;
  t->rows = options->rows > 0 ? options->rows : 24;
  t->cell_width = options->cell_width > 0 ? options->cell_width : 1;
  t->cell_height = options->cell_height > 0 ? options->cell_height : 1;

  GhosttyResult r = ghostty_terminal_new(NULL, &t->terminal, t->cols, t->rows);
  if (r != GHOSTTY_SUCCESS) {
    snprintf(err, err_cap, "ghostty_terminal_new failed (%d)", (int)r);
    goto fail;
  }
  ghostty_terminal_set(t->terminal, GHOSTTY_TERMINAL_OPT_USERDATA, t);
  ghostty_terminal_set(t->terminal, GHOSTTY_TERMINAL_OPT_WRITE_PTY,
                       (const void *)cb_write_pty);
  ghostty_terminal_set(t->terminal, GHOSTTY_TERMINAL_OPT_BELL,
                       (const void *)cb_bell);
  ghostty_terminal_set(t->terminal, GHOSTTY_TERMINAL_OPT_TITLE_CHANGED,
                       (const void *)cb_title_changed);
  ghostty_terminal_set(t->terminal, GHOSTTY_TERMINAL_OPT_CLIPBOARD_WRITE,
                       (const void *)cb_clipboard_write);
  if (t->opts.callbacks.clipboard_read) {
    ghostty_terminal_set(t->terminal, GHOSTTY_TERMINAL_OPT_CLIPBOARD_READ,
                         (const void *)cb_clipboard_read);
  }
  ghostty_terminal_set(t->terminal, GHOSTTY_TERMINAL_OPT_SIZE,
                       (const void *)cb_size);
  ghostty_terminal_set(t->terminal, GHOSTTY_TERMINAL_OPT_COLOR_SCHEME,
                       (const void *)cb_color_scheme);
  ghostty_terminal_set(t->terminal, GHOSTTY_TERMINAL_OPT_RENDER_HOLD,
                       (const void *)cb_render_hold);

  apply_theme(t, options->theme);

  GhosttyString terminfo = {
      .ptr = (const uint8_t *)(options->terminfo_name
                                   ? options->terminfo_name
                                   : "xterm-256color")};
  terminfo.len = strlen((const char *)terminfo.ptr);
  ghostty_terminal_set(t->terminal, GHOSTTY_TERMINAL_OPT_TERMINFO_NAME,
                       &terminfo);

  size_t max_bytes = options->scrollback_bytes;
  ghostty_terminal_set(t->terminal,
                       GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_BYTES, &max_bytes);
  size_t max_lines = options->scrollback_lines;
  if (max_lines == 0) max_lines = SIZE_MAX;
  ghostty_terminal_set(t->terminal,
                       GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_LINES, &max_lines);

  GhosttyCursorStyle style = GHOSTTY_CURSOR_STYLE_BLOCK;
  ghostty_terminal_set(t->terminal,
                       GHOSTTY_TERMINAL_OPT_DEFAULT_CURSOR_STYLE, &style);
  bool blink = false;
  ghostty_terminal_set(t->terminal,
                       GHOSTTY_TERMINAL_OPT_DEFAULT_CURSOR_BLINK, &blink);

  if (ghostty_render_state_new(NULL, &t->render_state) != GHOSTTY_SUCCESS ||
      ghostty_key_encoder_new(NULL, &t->key_encoder) != GHOSTTY_SUCCESS ||
      ghostty_key_event_new(NULL, &t->key_event) != GHOSTTY_SUCCESS ||
      ghostty_mouse_encoder_new(NULL, &t->mouse_encoder) != GHOSTTY_SUCCESS ||
      ghostty_mouse_event_new(NULL, &t->mouse_event) != GHOSTTY_SUCCESS) {
    snprintf(err, err_cap, "failed to allocate terminal state");
    goto fail;
  }

  if (ghostty_terminal_resize(t->terminal, t->cols, t->rows, t->cell_width,
                              t->cell_height) != GHOSTTY_SUCCESS) {
    snprintf(err, err_cap, "initial terminal resize failed");
    goto fail;
  }
  *out = t;
  return true;

fail:
  term_free(t);
  return false;
}

void term_free(Term *t) {
  if (!t) return;
  if (t->mouse_event) ghostty_mouse_event_free(t->mouse_event);
  if (t->mouse_encoder) ghostty_mouse_encoder_free(t->mouse_encoder);
  if (t->key_event) ghostty_key_event_free(t->key_event);
  if (t->key_encoder) ghostty_key_encoder_free(t->key_encoder);
  if (t->render_state) ghostty_render_state_free(t->render_state);
  if (t->terminal) ghostty_terminal_free(t->terminal);
  free(t);
}

GhosttyTerminal term_handle(Term *t) { return t ? t->terminal : NULL; }
GhosttyRenderState term_render_state(Term *t) {
  return t ? t->render_state : NULL;
}

bool term_resize(Term *t, uint16_t cols, uint16_t rows, uint32_t cell_width,
                 uint32_t cell_height) {
  if (!t) return false;
  if (cols == 0) cols = 1;
  if (rows == 0) rows = 1;
  if (cell_width == 0) cell_width = 1;
  if (cell_height == 0) cell_height = 1;
  t->cols = cols;
  t->rows = rows;
  t->cell_width = cell_width;
  t->cell_height = cell_height;
  return ghostty_terminal_resize(t->terminal, cols, rows, cell_width,
                                 cell_height) == GHOSTTY_SUCCESS;
}

void term_write(Term *t, const uint8_t *data, size_t len) {
  if (!t || !data || !len) return;
  ghostty_terminal_vt_write(t->terminal, data, len);
}

GhosttyRenderStateDirty term_update_render(Term *t) {
  if (!t || t->render_hold) return GHOSTTY_RENDER_STATE_DIRTY_FALSE;
  GhosttyResult r = ghostty_render_state_update(t->render_state, t->terminal);
  if (r != GHOSTTY_SUCCESS) return GHOSTTY_RENDER_STATE_DIRTY_FALSE;
  GhosttyRenderStateDirty dirty = GHOSTTY_RENDER_STATE_DIRTY_FALSE;
  if (ghostty_render_state_get(t->render_state,
                               GHOSTTY_RENDER_STATE_DATA_DIRTY,
                               &dirty) != GHOSTTY_SUCCESS)
    return GHOSTTY_RENDER_STATE_DIRTY_FALSE;
  return dirty;
}

void term_render_clean(Term *t) {
  if (t) ghostty_render_state_clean(t->render_state);
}

bool term_is_render_held(const Term *t) { return t && t->render_hold; }

static void emit_key_bytes(Term *t, const uint8_t *buf, size_t len) {
  if (len && t->opts.callbacks.write_pty)
    t->opts.callbacks.write_pty(t->opts.callbacks.userdata, buf, len);
}

void term_key_event(Term *t, const TermKeyInput *in) {
  if (!t || !in) return;

  if (t->opts.macos_text_nav) {
    GhosttyMods mods = in->mods;
    bool alt = (mods & GHOSTTY_MODS_ALT) != 0;
    bool ctrl = (mods & GHOSTTY_MODS_CTRL) != 0;
    bool shift = (mods & GHOSTTY_MODS_SHIFT) != 0;
    bool gui = (mods & GHOSTTY_MODS_SUPER) != 0;
    const uint8_t *seq = NULL;
    size_t seq_len = 0;
    if (!shift && !gui) {
      if (alt && !ctrl) {
        if (in->key == GHOSTTY_KEY_ARROW_LEFT) {
          seq = (const uint8_t *)"\x1b" "b";
          seq_len = 2;
        } else if (in->key == GHOSTTY_KEY_ARROW_RIGHT) {
          seq = (const uint8_t *)"\x1b" "f";
          seq_len = 2;
        }
      } else if (ctrl && !alt) {
        if (in->key == GHOSTTY_KEY_ARROW_LEFT) {
          seq = (const uint8_t *)"\x01";
          seq_len = 1;
        } else if (in->key == GHOSTTY_KEY_ARROW_RIGHT) {
          seq = (const uint8_t *)"\x05";
          seq_len = 1;
        }
      }
    }
    if (seq) {
      if (in->action != GHOSTTY_KEY_ACTION_RELEASE)
        emit_key_bytes(t, seq, seq_len);
      return;
    }
  }

  ghostty_key_encoder_set_from_terminal(t->key_encoder, t->terminal);
  GhosttyOptionAsAlt oa = (GhosttyOptionAsAlt)t->opts.option_as_alt;
  ghostty_key_encoder_set(t->key_encoder,
                          GHOSTTY_KEY_ENCODER_OPT_MACOS_OPTION_AS_ALT, &oa);

  ghostty_key_event_set_action(t->key_event, in->action);
  ghostty_key_event_set_key(t->key_event, in->key);
  ghostty_key_event_set_mods(t->key_event, in->mods);
  GhosttyString utf8 = {
      .ptr = (const uint8_t *)(in->utf8 ? in->utf8 : ""),
      .len = in->utf8 ? in->utf8_len : 0,
  };
  ghostty_key_event_set_utf8(t->key_event, utf8);
  ghostty_key_event_set_unshifted_codepoint(t->key_event,
                                            in->unshifted_codepoint);
  ghostty_key_event_set_composing(t->key_event, in->composing);

  uint8_t stack[128];
  size_t written = 0;
  GhosttyResult r = ghostty_key_encoder_encode(t->key_encoder, t->key_event,
                                               stack, sizeof(stack), &written);
  if (r == GHOSTTY_SUCCESS) {
    emit_key_bytes(t, stack, written);
  } else if (r == GHOSTTY_OUT_OF_SPACE && written > 0) {
    uint8_t *heap = malloc(written);
    if (heap) {
      size_t heap_written = 0;
      if (ghostty_key_encoder_encode(t->key_encoder, t->key_event, heap,
                                     written,
                                     &heap_written) == GHOSTTY_SUCCESS)
        emit_key_bytes(t, heap, heap_written);
      free(heap);
    }
  }
}

void term_text_input(Term *t, const char *utf8, size_t len) {
  if (!t || !utf8 || !len) return;
  emit_key_bytes(t, (const uint8_t *)utf8, len);
}

void term_mouse_event(Term *t, const TermMouseInput *in) {
  if (!t || !in) return;
  GhosttyMouseEvent ev = t->mouse_event;
  ghostty_mouse_event_set_action(ev, in->action);
  if (in->has_button)
    ghostty_mouse_event_set_button(ev, in->button);
  else
    ghostty_mouse_event_clear_button(ev);
  ghostty_mouse_event_set_mods(ev, in->mods);
  GhosttyMousePosition pos = {.x = in->x, .y = in->y};
  ghostty_mouse_event_set_position(ev, pos);

  bool track = true;
  ghostty_mouse_encoder_set(t->mouse_encoder,
                            GHOSTTY_MOUSE_ENCODER_OPT_TRACK_LAST_CELL, &track);
  ghostty_mouse_encoder_set_from_terminal(t->mouse_encoder, t->terminal);
  GhosttyMouseEncoderSize size = GHOSTTY_INIT_SIZED(GhosttyMouseEncoderSize);
  size.screen_width = (uint32_t)t->cols * t->cell_width;
  size.screen_height = (uint32_t)t->rows * t->cell_height;
  size.cell_width = t->cell_width;
  size.cell_height = t->cell_height;
  ghostty_mouse_encoder_set(t->mouse_encoder, GHOSTTY_MOUSE_ENCODER_OPT_SIZE,
                            &size);
  bool pressed = in->any_button_pressed;
  ghostty_mouse_encoder_set(t->mouse_encoder,
                            GHOSTTY_MOUSE_ENCODER_OPT_ANY_BUTTON_PRESSED,
                            &pressed);

  uint8_t stack[128];
  size_t written = 0;
  GhosttyResult r = ghostty_mouse_encoder_encode(t->mouse_encoder, ev, stack,
                                                 sizeof(stack), &written);
  if (r == GHOSTTY_SUCCESS) {
    emit_key_bytes(t, stack, written);
  } else if (r == GHOSTTY_OUT_OF_SPACE && written > 0) {
    uint8_t *heap = malloc(written);
    if (heap) {
      size_t heap_written = 0;
      if (ghostty_mouse_encoder_encode(t->mouse_encoder, ev, heap, written,
                                       &heap_written) == GHOSTTY_SUCCESS)
        emit_key_bytes(t, heap, heap_written);
      free(heap);
    }
  }
}

void term_focus_event(Term *t, bool gained) {
  if (!t) return;
  GhosttyTerminalModeConfig mc = {.mode = GHOSTTY_MODE_FOCUS_EVENT};
  if (ghostty_terminal_get(t->terminal, GHOSTTY_TERMINAL_DATA_MODE, &mc) !=
          GHOSTTY_SUCCESS ||
      !mc.value)
    return;
  uint8_t buf[8];
  size_t written = 0;
  if (ghostty_focus_encode(gained ? GHOSTTY_FOCUS_GAINED : GHOSTTY_FOCUS_LOST,
                           buf, sizeof(buf), &written) == GHOSTTY_SUCCESS)
    emit_key_bytes(t, buf, written);
}

typedef struct {
  const char *text;
  size_t len;
} PasteReader;

static bool paste_mime_read(void *userdata, GhosttyString mime,
                            GhosttyWriter writer) {
  (void)mime;
  PasteReader *r = userdata;
  if (r->len == 0) return true;
  return writer.write(writer.userdata, (const uint8_t *)r->text, r->len);
}

GhosttyResult term_paste(Term *t, const char *text, size_t len,
                         bool allow_unsafe, bool *out_pasted) {
  if (out_pasted) *out_pasted = false;
  if (!t || !text || len == 0) return GHOSTTY_SUCCESS;
  GhosttyString mime = {.ptr = (const uint8_t *)"text/plain", .len = 10};
  PasteReader reader_ctx = {.text = text, .len = len};
  GhosttyPaste paste = GHOSTTY_INIT_SIZED(GhosttyPaste);
  paste.location = GHOSTTY_CLIPBOARD_LOCATION_STANDARD;
  paste.source = GHOSTTY_PASTE_SOURCE_CLIPBOARD;
  paste.mimes = &mime;
  paste.mimes_len = 1;
  paste.reader.read = paste_mime_read;
  paste.reader.userdata = &reader_ctx;
  paste.allow_unsafe = allow_unsafe;
  bool pasted = false;
  GhosttyResult r = ghostty_terminal_paste(t->terminal, &paste, &pasted);
  if (out_pasted) *out_pasted = pasted;
  return r;
}

bool term_scroll(Term *t, int delta_rows) {
  if (!t) return false;
  GhosttyTerminalScrollViewport v = {
      .tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA,
      .value = {.delta = (intptr_t)delta_rows},
  };
  return ghostty_terminal_scroll_viewport(t->terminal, v) == GHOSTTY_SUCCESS;
}

void term_scroll_bottom(Term *t) {
  if (!t) return;
  GhosttyTerminalScrollViewport v = {
      .tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM,
  };
  ghostty_terminal_scroll_viewport(t->terminal, v);
}

bool term_viewport_active(const Term *t) {
  if (!t) return true;
  bool active = true;
  if (ghostty_terminal_get(t->terminal, GHOSTTY_TERMINAL_DATA_VIEWPORT_ACTIVE,
                           &active) != GHOSTTY_SUCCESS)
    return true;
  return active;
}

bool term_set_selection_viewport(Term *t, int x0, int y0, int x1, int y1) {
  if (!t) return false;
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 < 0) x1 = 0;
  if (y1 < 0) y1 = 0;
  if (x0 >= t->cols) x0 = t->cols - 1;
  if (x1 >= t->cols) x1 = t->cols - 1;
  if (y0 >= t->rows) y0 = t->rows - 1;
  if (y1 >= t->rows) y1 = t->rows - 1;

  GhosttyPoint p0 = {.tag = GHOSTTY_POINT_TAG_VIEWPORT,
                     .value = {.coordinate = {.x = (uint16_t)x0,
                                              .y = (uint32_t)y0}}};
  GhosttyPoint p1 = {.tag = GHOSTTY_POINT_TAG_VIEWPORT,
                     .value = {.coordinate = {.x = (uint16_t)x1,
                                              .y = (uint32_t)y1}}};
  GhosttySelection selection;
  memset(&selection, 0, sizeof(selection));
  if (ghostty_terminal_grid_ref(t->terminal, p0, &selection.start) !=
          GHOSTTY_SUCCESS ||
      ghostty_terminal_grid_ref(t->terminal, p1, &selection.end) !=
          GHOSTTY_SUCCESS)
    return false;
  return ghostty_terminal_set(t->terminal, GHOSTTY_TERMINAL_OPT_SELECTION,
                              &selection) == GHOSTTY_SUCCESS;
}

void term_clear_selection(Term *t) {
  if (!t) return;
  ghostty_terminal_set(t->terminal, GHOSTTY_TERMINAL_OPT_SELECTION, NULL);
}

bool term_selection_text(Term *t, char **out, size_t *out_len) {
  *out = NULL;
  *out_len = 0;
  if (!t) return false;
  GhosttySelection selection;
  if (ghostty_terminal_get(t->terminal, GHOSTTY_TERMINAL_DATA_SELECTION,
                           &selection) != GHOSTTY_SUCCESS)
    return false;
  GhosttyFormatter formatter = NULL;
  if (ghostty_formatter_terminal_new(NULL, &formatter, t->terminal) !=
      GHOSTTY_SUCCESS)
    return false;
  GhosttyFormatterFormat fmt = GHOSTTY_FORMATTER_FORMAT_PLAIN;
  bool unwrap = true;
  bool trim = true;
  ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_EMIT, &fmt);
  ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_UNWRAP, &unwrap);
  ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_TRIM, &trim);
  ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_SELECTION, &selection);
  uint8_t *buf = NULL;
  size_t len = 0;
  GhosttyResult r = ghostty_formatter_format_alloc(formatter, NULL, &buf, &len);
  ghostty_formatter_free(formatter);
  if (r != GHOSTTY_SUCCESS) return false;
  char *copy = malloc(len + 1);
  if (!copy) {
    if (buf) ghostty_free(NULL, buf, len);
    return false;
  }
  if (len && buf) memcpy(copy, buf, len);
  copy[len] = '\0';
  if (buf) ghostty_free(NULL, buf, len);
  *out = copy;
  *out_len = len;
  return true;
}

void term_free_text(char *text) { free(text); }

bool term_title(const Term *t, char *buf, size_t cap) {
  if (!t || !buf || cap == 0) return false;
  GhosttyString title;
  if (ghostty_terminal_get(t->terminal, GHOSTTY_TERMINAL_DATA_TITLE, &title) !=
      GHOSTTY_SUCCESS) {
    buf[0] = '\0';
    return false;
  }
  size_t n = title.len < cap - 1 ? title.len : cap - 1;
  if (n) memcpy(buf, title.ptr, n);
  buf[n] = '\0';
  return true;
}

static char *hyperlink_uri_at(Term *t, int col, int row) {
  GhosttyPoint pt = {.tag = GHOSTTY_POINT_TAG_VIEWPORT,
                     .value = {.coordinate = {.x = (uint16_t)col,
                                              .y = (uint32_t)row}}};
  GhosttyGridRef ref;
  if (ghostty_terminal_grid_ref(t->terminal, pt, &ref) != GHOSTTY_SUCCESS)
    return NULL;
  size_t len = 0;
  GhosttyResult r = ghostty_grid_ref_hyperlink_uri(&ref, NULL, 0, &len);
  if (r != GHOSTTY_OUT_OF_SPACE || len == 0) return NULL;
  char *uri = malloc(len + 1);
  if (!uri) return NULL;
  size_t written = 0;
  r = ghostty_grid_ref_hyperlink_uri(&ref, (uint8_t *)uri, len, &written);
  if (r != GHOSTTY_SUCCESS || written == 0) {
    free(uri);
    return NULL;
  }
  uri[written] = '\0';
  return uri;
}

static bool is_url_trailing(char c) {
  return c == '.' || c == ',' || c == ';' || c == ':' || c == '!' ||
         c == '?' || c == ')' || c == ']' || c == '}' || c == '\'' ||
         c == '"' || c == '>';
}

char *term_link_at(Term *t, int col, int row) {
  if (!t || t->cols == 0 || t->rows == 0) return NULL;
  if (col < 0) col = 0;
  if (row < 0) row = 0;
  if (col >= t->cols) col = t->cols - 1;
  if (row >= t->rows) row = t->rows - 1;

  char *uri = hyperlink_uri_at(t, col, row);
  if (uri) return uri;

  size_t cols = t->cols;
  if (cols == 0 || cols > 4096) cols = cols > 4096 ? 4096 : cols;
  char *text = malloc(cols + 1);
  if (!text) return NULL;
  for (size_t x = 0; x < cols; x++) {
    GhosttyPoint pt = {.tag = GHOSTTY_POINT_TAG_VIEWPORT,
                       .value = {.coordinate = {.x = (uint16_t)x,
                                                .y = (uint32_t)row}}};
    GhosttyGridRef ref;
    char ch = ' ';
    if (ghostty_terminal_grid_ref(t->terminal, pt, &ref) == GHOSTTY_SUCCESS) {
      uint32_t cps[8];
      size_t n = 0;
      if (ghostty_grid_ref_graphemes(&ref, cps, 8, &n) == GHOSTTY_SUCCESS &&
          n > 0 && cps[0] >= 0x21 && cps[0] < 0x7f) {
        ch = (char)cps[0];
      }
    }
    text[x] = ch;
  }
  text[cols] = '\0';

  for (size_t i = 0; i < cols;) {
    size_t prefix = 0;
    bool www = false;
    if (cols - i >= 8 && strncmp(text + i, "https://", 8) == 0)
      prefix = 8;
    else if (cols - i >= 7 && strncmp(text + i, "http://", 7) == 0)
      prefix = 7;
    else if (cols - i >= 4 && strncmp(text + i, "www.", 4) == 0) {
      prefix = 4;
      www = true;
    }
    if (prefix == 0 ||
        (i > 0 && (isalnum((unsigned char)text[i - 1]) ||
                   text[i - 1] == '_'))) {
      i++;
      continue;
    }
    size_t end = i + prefix;
    while (end < cols && text[end] > 0x20 && text[end] < 0x7f) end++;
    while (end > i + prefix && is_url_trailing(text[end - 1])) end--;
    if (end > i + prefix && (size_t)col >= i && (size_t)col < end) {
      size_t host_len = end - (i + prefix);
      if (host_len == 0) {
        free(text);
        return NULL;
      }
      size_t out_len = (end - i) + (www ? 8 : 0);
      char *url = malloc(out_len + 1);
      if (!url) {
        free(text);
        return NULL;
      }
      size_t off = 0;
      if (www) {
        memcpy(url, "https://", 8);
        off = 8;
      }
      memcpy(url + off, text + i, end - i);
      url[out_len] = '\0';
      free(text);
      return url;
    }
    i = end > i ? end : i + 1;
  }
  free(text);
  return NULL;
}
