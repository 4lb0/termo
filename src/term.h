#ifndef TERMO_TERM_H
#define TERMO_TERM_H

#include "config.h"

#include <ghostty/vt.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct Term Term;

typedef struct {
  void *userdata;
  void (*write_pty)(void *userdata, const uint8_t *data, size_t len);
  void (*title_changed)(void *userdata, const char *title, size_t len);
  void (*bell)(void *userdata);
  void (*clipboard_write)(void *userdata, const GhosttyClipboardWrite *write);
  void (*clipboard_read)(void *userdata, const GhosttyClipboardRead *read);
} TermCallbacks;

typedef struct {
  uint16_t cols;
  uint16_t rows;
  uint32_t cell_width;
  uint32_t cell_height;
  TermoTheme theme;
  TermoOptionAsAlt option_as_alt;
  /* macOS-style Option/Ctrl+Left/Right word and line navigation. */
  bool macos_text_nav;
  size_t scrollback_lines;
  size_t scrollback_bytes;
  const char *terminfo_name;
  TermCallbacks callbacks;
} TermOptions;

typedef struct {
  GhosttyKey key;
  GhosttyKeyAction action;
  GhosttyMods mods;
  const char *utf8;
  size_t utf8_len;
  uint32_t unshifted_codepoint;
  bool composing;
} TermKeyInput;

typedef struct {
  GhosttyMouseAction action;
  GhosttyMouseButton button;
  bool has_button;
  GhosttyMods mods;
  float x;
  float y;
  bool any_button_pressed;
} TermMouseInput;

bool term_init(Term **out, const TermOptions *options, char *err,
               size_t err_cap);
void term_free(Term *term);

GhosttyTerminal term_handle(Term *term);
GhosttyRenderState term_render_state(Term *term);

bool term_resize(Term *term, uint16_t cols, uint16_t rows, uint32_t cell_width,
                 uint32_t cell_height);
void term_write(Term *term, const uint8_t *data, size_t len);
GhosttyRenderStateDirty term_update_render(Term *term);
void term_render_clean(Term *term);
bool term_is_render_held(const Term *term);

void term_key_event(Term *term, const TermKeyInput *input);
void term_text_input(Term *term, const char *utf8, size_t len);
void term_mouse_event(Term *term, const TermMouseInput *input);
void term_focus_event(Term *term, bool gained);

GhosttyResult term_paste(Term *term, const char *text, size_t len,
                         bool allow_unsafe, bool *out_pasted);

bool term_scroll(Term *term, int delta_rows);
void term_scroll_bottom(Term *term);
bool term_viewport_active(const Term *term);

bool term_set_selection_viewport(Term *term, int x0, int y0, int x1, int y1);
void term_clear_selection(Term *term);
/* Extract the active selection as a NUL-terminated UTF-8 string. Caller frees
 * with term_free_text(). Returns false if there is no selection or on error. */
bool term_selection_text(Term *term, char **out, size_t *out_len);
void term_free_text(char *text);

bool term_title(const Term *term, char *buf, size_t cap);

/* Return a malloc'd URL at the viewport cell: OSC 8 hyperlink if present,
 * otherwise a plain http(s):// or www. URL on that row. NULL if none. */
char *term_link_at(Term *term, int col, int row);

#endif
