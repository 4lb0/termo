#include "term.h"

#include <ghostty/vt.h>

#include <stdint.h>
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

typedef struct {
  uint8_t *data;
  size_t len;
  size_t cap;
  char title[256];
  int bells;
  int clip_writes;
  int clip_reads;
  char clip_text[256];
} Capture;

static void cap_append(Capture *c, const uint8_t *data, size_t len) {
  if (len == 0) return;
  if (c->len + len + 1 > c->cap) {
    size_t ncap = c->cap ? c->cap * 2 : 1024;
    while (ncap < c->len + len + 1) ncap *= 2;
    uint8_t *p = realloc(c->data, ncap);
    if (!p) abort();
    c->data = p;
    c->cap = ncap;
  }
  memcpy(c->data + c->len, data, len);
  c->len += len;
  c->data[c->len] = '\0';
}

static void cap_reset(Capture *c) {
  c->len = 0;
  if (c->data) c->data[0] = '\0';
}

static bool cap_contains(Capture *c, const char *needle) {
  if (!c->data) return false;
  return strstr((const char *)c->data, needle) != NULL;
}

static void cb_write(void *ud, const uint8_t *data, size_t len) {
  cap_append((Capture *)ud, data, len);
}

static void cb_title(void *ud, const char *title, size_t len) {
  Capture *c = ud;
  size_t n = len < sizeof(c->title) - 1 ? len : sizeof(c->title) - 1;
  memcpy(c->title, title, n);
  c->title[n] = '\0';
}

static void cb_bell(void *ud) { ((Capture *)ud)->bells++; }

static void cb_clip_write(void *ud, const GhosttyClipboardWrite *write) {
  Capture *c = ud;
  c->clip_writes++;
  c->clip_text[0] = '\0';
  for (size_t i = 0; i < write->contents_len; i++) {
    const GhosttyClipboardContent *content = &write->contents[i];
    if (content->mime.len == 10 &&
        memcmp(content->mime.ptr, "text/plain", 10) == 0) {
      size_t n = content->data.len < sizeof(c->clip_text) - 1
                     ? content->data.len
                     : sizeof(c->clip_text) - 1;
      memcpy(c->clip_text, content->data.ptr, n);
      c->clip_text[n] = '\0';
      break;
    }
  }
  GhosttyClipboardWriteReply reply =
      GHOSTTY_INIT_SIZED(GhosttyClipboardWriteReply);
  reply.result = GHOSTTY_CLIPBOARD_WRITE_RESULT_SUCCESS;
  write->reply(write, &reply);
}

static void cb_clip_read(void *ud, const GhosttyClipboardRead *read) {
  Capture *c = ud;
  c->clip_reads++;
  GhosttyString mime = {.ptr = (const uint8_t *)"text/plain", .len = 10};
  GhosttyString data = {.ptr = (const uint8_t *)"clip", .len = 4};
  GhosttyClipboardContent content = {.mime = mime, .data = data};
  GhosttyClipboardReadReply reply = GHOSTTY_INIT_SIZED(GhosttyClipboardReadReply);
  reply.result = GHOSTTY_CLIPBOARD_READ_RESULT_SUCCESS;
  reply.contents = &content;
  reply.contents_len = 1;
  read->reply(read, &reply);
}

static Term *make_term_theme(Capture *cap, uint16_t cols, uint16_t rows,
                             size_t scrollback_lines, TermoTheme theme) {
  TermCallbacks callbacks = {
      .userdata = cap,
      .write_pty = cb_write,
      .title_changed = cb_title,
      .bell = cb_bell,
      .clipboard_write = cb_clip_write,
      .clipboard_read = cb_clip_read,
  };
  TermOptions opts = {
      .cols = cols,
      .rows = rows,
      .cell_width = 10,
      .cell_height = 20,
      .theme = theme,
      .option_as_alt = TERMO_OPTION_AS_ALT_FALSE,
      .macos_text_nav = true,
      .scrollback_lines = scrollback_lines,
      .scrollback_bytes = 4u * 1024u * 1024u,
      .terminfo_name = "xterm-256color",
      .callbacks = callbacks,
  };
  char err[256];
  Term *t = NULL;
  if (!term_init(&t, &opts, err, sizeof(err))) {
    fprintf(stderr, "term_init: %s\n", err);
    exit(1);
  }
  return t;
}

static Term *make_term(Capture *cap, uint16_t cols, uint16_t rows,
                       size_t scrollback_lines) {
  return make_term_theme(cap, cols, rows, scrollback_lines, TERMO_THEME_DARK);
}

static void write_cstr(Term *t, const char *s) {
  term_write(t, (const uint8_t *)s, strlen(s));
}

typedef struct {
  uint32_t cps[8];
  size_t len;
  bool has_style;
  bool selected;
  GhosttyStyle style;
  GhosttyColorRgb fg;
  GhosttyColorRgb bg;
  bool has_fg;
  bool has_bg;
} CellInfo;

static bool get_row_cells(GhosttyRenderState state, int target_y,
                          CellInfo *cells, int max_cells, int *out_count) {
  GhosttyRenderStateRowIterator it = NULL;
  if (ghostty_render_state_row_iterator_new(NULL, &it) != GHOSTTY_SUCCESS)
    return false;
  ghostty_render_state_get(state, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &it);
  bool found = false;
  while (ghostty_render_state_row_iterator_next(it)) {
    int32_t vy = -1;
    if (ghostty_render_state_row_get(
            it, GHOSTTY_RENDER_STATE_ROW_DATA_VIEWPORT_Y, &vy) !=
            GHOSTTY_SUCCESS ||
        vy != target_y)
      continue;
    GhosttyRenderStateRowCells rcs = NULL;
    if (ghostty_render_state_row_cells_new(NULL, &rcs) != GHOSTTY_SUCCESS)
      break;
    if (ghostty_render_state_row_get(it, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS,
                                     &rcs) != GHOSTTY_SUCCESS ||
        !rcs) {
      ghostty_render_state_row_cells_free(rcs);
      break;
    }
    int count = 0;
    while (count < max_cells &&
           ghostty_render_state_row_cells_next(rcs)) {
      CellInfo *ci = &cells[count];
      memset(ci, 0, sizeof(*ci));
      ghostty_render_state_row_cells_get(
          rcs, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_HAS_STYLING,
          &ci->has_style);
      if (ci->has_style) {
        ghostty_render_state_row_cells_get(
            rcs, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE, &ci->style);
      }
      uint32_t buf[8];
      GhosttyCodepointBuffer gb = {.ptr = buf, .cap = 8, .len = 0};
      if (ghostty_render_state_row_cells_get(
              rcs, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_BUF,
              &gb) == GHOSTTY_SUCCESS) {
        ci->len = gb.len < 8 ? gb.len : 8;
        memcpy(ci->cps, buf, ci->len * sizeof(uint32_t));
      }
      ci->has_fg = ghostty_render_state_row_cells_get(
                       rcs, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_FG_COLOR,
                       &ci->fg) == GHOSTTY_SUCCESS;
      ci->has_bg = ghostty_render_state_row_cells_get(
                       rcs, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_BG_COLOR,
                       &ci->bg) == GHOSTTY_SUCCESS;
      ghostty_render_state_row_cells_get(
          rcs, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_SELECTED, &ci->selected);
      count++;
    }
    ghostty_render_state_row_cells_free(rcs);
    *out_count = count;
    found = true;
    break;
  }
  ghostty_render_state_row_iterator_free(it);
  return found;
}

static bool cells_match(const CellInfo *c, const char *ascii) {
  size_t n = strlen(ascii);
  if (c->len != n) return false;
  for (size_t i = 0; i < n; i++)
    if (c->cps[i] != (uint32_t)(unsigned char)ascii[i]) return false;
  return true;
}

static void key_event(Term *t, GhosttyKey key, GhosttyKeyAction action,
                      GhosttyMods mods, const char *utf8, uint32_t unshifted) {
  TermKeyInput in = {
      .key = key,
      .action = action,
      .mods = mods,
      .utf8 = utf8,
      .utf8_len = utf8 ? strlen(utf8) : 0,
      .unshifted_codepoint = unshifted,
      .composing = false,
  };
  term_key_event(t, &in);
}

int main(void) {
  Capture cap;
  memset(&cap, 0, sizeof(cap));
  Term *t = make_term(&cap, 80, 24, 10000);
  GhosttyRenderState state = term_render_state(t);
  CHECK(state != NULL);
  CHECK(term_update_render(t) != GHOSTTY_RENDER_STATE_DIRTY_FALSE);

  uint16_t cols = 0, rows = 0;
  ghostty_render_state_get(state, GHOSTTY_RENDER_STATE_DATA_COLS, &cols);
  ghostty_render_state_get(state, GHOSTTY_RENDER_STATE_DATA_ROWS, &rows);
  CHECK(cols == 80 && rows == 24);
  GhosttyRenderStateColors colors = GHOSTTY_INIT_SIZED(GhosttyRenderStateColors);
  CHECK(ghostty_render_state_get(state, GHOSTTY_RENDER_STATE_DATA_COLORS,
                                 &colors) == GHOSTTY_SUCCESS);
  CHECK(colors.background.r == 0x28 && colors.background.g == 0x2a &&
        colors.background.b == 0x36);
  CHECK(colors.foreground.r == 0xf8 && colors.foreground.g == 0xf8 &&
        colors.foreground.b == 0xf2);

  /* Fragmented input: write one byte at a time. */
  const char *hello = "Hello";
  for (size_t i = 0; i < strlen(hello); i++)
    term_write(t, (const uint8_t *)&hello[i], 1);
  term_update_render(t);
  CellInfo cells[128];
  int count = 0;
  CHECK(get_row_cells(state, 0, cells, 128, &count));
  CHECK(count == 80);
  for (int i = 0; i < 5; i++) {
    char ch[2] = {hello[i], '\0'};
    CHECK(cells_match(&cells[i], ch));
  }
  CHECK(cells[5].len == 0);
  term_render_clean(t);

  /* Fragmented UTF-8 and SGR split across single-byte writes. */
  write_cstr(t, "\x1b[2J\x1b[H");
  const uint8_t frag[] = "\x1b[38;2;1;2;3m\xc3\xa9X";
  for (size_t i = 0; i < sizeof(frag) - 1; i++)
    term_write(t, &frag[i], 1);
  term_update_render(t);
  CHECK(get_row_cells(state, 0, cells, 128, &count));
  CHECK(cells[0].len == 1 && cells[0].cps[0] == 0x00e9);
  CHECK(cells[0].has_fg && cells[0].fg.r == 1 && cells[0].fg.g == 2 &&
        cells[0].fg.b == 3);
  CHECK(cells_match(&cells[1], "X"));
  CHECK(cells[1].has_fg && cells[1].fg.r == 1 && cells[1].fg.g == 2 &&
        cells[1].fg.b == 3);
  term_render_clean(t);
  /* Restore the line expected by the following SGR test. */
  write_cstr(t, "\x1b[2J\x1b[H" "Hello");
  term_update_render(t);
  term_render_clean(t);

  /* SGR bold + truecolor. */
  write_cstr(t, "\x1b[1;38;2;255;0;0mX\x1b[0m");
  term_update_render(t);
  CHECK(get_row_cells(state, 0, cells, 128, &count));
  CHECK(cells_match(&cells[5], "X"));
  CHECK(cells[5].has_style);
  CHECK((cells[5].style.flags & GHOSTTY_STYLE_FLAG_BOLD) != 0);
  CHECK(cells[5].has_fg);
  CHECK(cells[5].fg.r == 255 && cells[5].fg.g == 0 && cells[5].fg.b == 0);
  term_render_clean(t);

  /* Unicode: wide + combining. */
  write_cstr(t, "\x1b[2J\x1b[H");
  write_cstr(t, "A\xe4\xb8\xad" "e\xcc\x81");
  term_update_render(t);
  CHECK(get_row_cells(state, 0, cells, 128, &count));
  CHECK(cells_match(&cells[0], "A"));
  bool found_cjk = false, found_combining = false;
  for (int i = 0; i < 8; i++) {
    if (cells[i].len == 1 && cells[i].cps[0] == 0x4e2d) found_cjk = true;
    if (cells[i].len == 2 && cells[i].cps[0] == 'e' &&
        cells[i].cps[1] == 0x0301)
      found_combining = true;
  }
  CHECK(found_cjk);
  CHECK(found_combining);
  term_render_clean(t);

  /* Cursor position and visibility. */
  write_cstr(t, "\x1b[5;10H");
  term_update_render(t);
  GhosttyRenderStateCursor cur = GHOSTTY_INIT_SIZED(GhosttyRenderStateCursor);
  CHECK(ghostty_render_state_get(state, GHOSTTY_RENDER_STATE_DATA_CURSOR,
                                 &cur) == GHOSTTY_SUCCESS);
  CHECK(cur.viewport_has_value && cur.viewport_x == 9 && cur.viewport_y == 4);
  CHECK(cur.visible);
  write_cstr(t, "\x1b[?25l");
  term_update_render(t);
  cur = (GhosttyRenderStateCursor){.size = sizeof(GhosttyRenderStateCursor)};
  ghostty_render_state_get(state, GHOSTTY_RENDER_STATE_DATA_CURSOR, &cur);
  CHECK(!cur.visible);
  write_cstr(t, "\x1b[?25h");
  term_update_render(t);
  term_render_clean(t);

  /* Alternate screen restores primary content. */
  write_cstr(t, "\x1b[?1049h\x1b[HALT");
  term_update_render(t);
  CHECK(get_row_cells(state, 0, cells, 128, &count));
  CHECK(cells_match(&cells[0], "A"));
  CHECK(cells_match(&cells[1], "L"));
  CHECK(cells_match(&cells[2], "T"));
  write_cstr(t, "\x1b[?1049l");
  term_update_render(t);
  CHECK(get_row_cells(state, 0, cells, 128, &count));
  CHECK(cells_match(&cells[0], "A"));
  term_render_clean(t);

  /* Resize. */
  CHECK(term_resize(t, 40, 10, 10, 20));
  term_update_render(t);
  ghostty_render_state_get(state, GHOSTTY_RENDER_STATE_DATA_COLS, &cols);
  ghostty_render_state_get(state, GHOSTTY_RENDER_STATE_DATA_ROWS, &rows);
  CHECK(cols == 40 && rows == 10);
  write_cstr(t, "\x1b[2J\x1b[HR");
  term_update_render(t);
  CHECK(get_row_cells(state, 0, cells, 64, &count));
  CHECK(count == 40);
  CHECK(cells_match(&cells[0], "R"));
  term_render_clean(t);

  /* Scrollback and viewport scrolling. */
  write_cstr(t, "\x1b[2J\x1b[H");
  for (int i = 0; i < 30; i++) {
    char line[64];
    int n = snprintf(line, sizeof(line), "line %02d\r\n", i);
    term_write(t, (const uint8_t *)line, (size_t)n);
  }
  size_t sb = 0;
  ghostty_terminal_get(term_handle(t), GHOSTTY_TERMINAL_DATA_SCROLLBACK_ROWS,
                       &sb);
  CHECK(sb >= 15);
  CHECK(term_viewport_active(t));
  CHECK(term_scroll(t, -5));
  CHECK(!term_viewport_active(t));
  term_update_render(t);
  CHECK(get_row_cells(state, 0, cells, 64, &count));
  CHECK(cells_match(&cells[0], "l"));
  term_scroll_bottom(t);
  term_update_render(t);
  CHECK(term_viewport_active(t));
  term_render_clean(t);

  /* Key encoding: legacy, app cursor mode, kitty protocol. */
  write_cstr(t, "\033c");
  term_update_render(t);
  term_render_clean(t);
  cap_reset(&cap);
  key_event(t, GHOSTTY_KEY_ENTER, GHOSTTY_KEY_ACTION_PRESS, 0, NULL, 0);
  CHECK(cap.len == 1 && cap.data[0] == '\r');
  cap_reset(&cap);
  key_event(t, GHOSTTY_KEY_C, GHOSTTY_KEY_ACTION_PRESS, GHOSTTY_MODS_CTRL,
            "c", 'c');
  CHECK(cap.len == 1 && cap.data[0] == 0x03);
  cap_reset(&cap);
  key_event(t, GHOSTTY_KEY_BACKSPACE, GHOSTTY_KEY_ACTION_PRESS, 0, NULL, 0);
  CHECK(cap.len == 1 && cap.data[0] == 0x7f);
  cap_reset(&cap);
  key_event(t, GHOSTTY_KEY_ARROW_UP, GHOSTTY_KEY_ACTION_PRESS, 0, NULL, 0);
  CHECK(cap.len == 3 && memcmp(cap.data, "\x1b[A", 3) == 0);
  cap_reset(&cap);
  key_event(t, GHOSTTY_KEY_ARROW_LEFT, GHOSTTY_KEY_ACTION_PRESS,
            GHOSTTY_MODS_ALT, NULL, 0);
  CHECK(cap.len == 2 && memcmp(cap.data, "\x1b" "b", 2) == 0);
  cap_reset(&cap);
  key_event(t, GHOSTTY_KEY_ARROW_RIGHT, GHOSTTY_KEY_ACTION_PRESS,
            GHOSTTY_MODS_ALT, NULL, 0);
  CHECK(cap.len == 2 && memcmp(cap.data, "\x1b" "f", 2) == 0);
  cap_reset(&cap);
  key_event(t, GHOSTTY_KEY_ARROW_LEFT, GHOSTTY_KEY_ACTION_PRESS,
            GHOSTTY_MODS_CTRL, NULL, 0);
  CHECK(cap.len == 1 && cap.data[0] == 0x01);
  cap_reset(&cap);
  key_event(t, GHOSTTY_KEY_ARROW_RIGHT, GHOSTTY_KEY_ACTION_PRESS,
            GHOSTTY_MODS_CTRL, NULL, 0);
  CHECK(cap.len == 1 && cap.data[0] == 0x05);
  cap_reset(&cap);
  key_event(t, GHOSTTY_KEY_ARROW_LEFT, GHOSTTY_KEY_ACTION_RELEASE,
            GHOSTTY_MODS_ALT, NULL, 0);
  CHECK(cap.len == 0);
  write_cstr(t, "\x1b[?1h");
  cap_reset(&cap);
  key_event(t, GHOSTTY_KEY_ARROW_UP, GHOSTTY_KEY_ACTION_PRESS, 0, NULL, 0);
  CHECK(cap.len == 3 && memcmp(cap.data, "\x1bOA", 3) == 0);
  write_cstr(t, "\x1b[?1l");
  write_cstr(t, "\x1b[>1u");
  cap_reset(&cap);
  key_event(t, GHOSTTY_KEY_C, GHOSTTY_KEY_ACTION_PRESS,
            GHOSTTY_MODS_CTRL | GHOSTTY_MODS_SHIFT, "C", 'c');
  CHECK(cap.len > 2 && cap.data[0] == 0x1b && cap.data[1] == '[');
  CHECK(cap.data[cap.len - 1] == 'u');
  cap_reset(&cap);
  key_event(t, GHOSTTY_KEY_C, GHOSTTY_KEY_ACTION_RELEASE,
            GHOSTTY_MODS_CTRL, "c", 'c');
  CHECK(cap.len == 0);
  write_cstr(t, "\033c");

  /* Backarrow mode, modifyOtherKeys, and application keypad. */
  write_cstr(t, "\x1b[?67h");
  cap_reset(&cap);
  key_event(t, GHOSTTY_KEY_BACKSPACE, GHOSTTY_KEY_ACTION_PRESS, 0, NULL, 0);
  CHECK(cap.len == 1 && cap.data[0] == 0x08);
  write_cstr(t, "\x1b[?67l");
  cap_reset(&cap);
  key_event(t, GHOSTTY_KEY_BACKSPACE, GHOSTTY_KEY_ACTION_PRESS, 0, NULL, 0);
  CHECK(cap.len == 1 && cap.data[0] == 0x7f);

  write_cstr(t, "\x1b[>4;2m");
  cap_reset(&cap);
  key_event(t, GHOSTTY_KEY_C, GHOSTTY_KEY_ACTION_PRESS, GHOSTTY_MODS_CTRL,
            "c", 'c');
  CHECK(cap.len > 0 && memcmp(cap.data, "\x1b[27;5;99~", 11) == 0);
  write_cstr(t, "\x1b[>4;0m");
  write_cstr(t, "\033c");

  /* Mouse reporting SGR (button-event mode so drags are reported). */
  write_cstr(t, "\x1b[?1000h\x1b[?1002h\x1b[?1006h");
  cap_reset(&cap);
  TermMouseInput mouse = {
      .action = GHOSTTY_MOUSE_ACTION_PRESS,
      .button = GHOSTTY_MOUSE_BUTTON_LEFT,
      .has_button = true,
      .mods = 0,
      .x = 12.0f,
      .y = 20.0f,
      .any_button_pressed = true,
  };
  term_mouse_event(t, &mouse);
  CHECK(cap_contains(&cap, "\x1b[<0;2;2M"));
  cap_reset(&cap);
  mouse.action = GHOSTTY_MOUSE_ACTION_RELEASE;
  mouse.any_button_pressed = false;
  term_mouse_event(t, &mouse);
  CHECK(cap_contains(&cap, "\x1b[<0;2;2m"));
  cap_reset(&cap);
  mouse.action = GHOSTTY_MOUSE_ACTION_MOTION;
  mouse.button = GHOSTTY_MOUSE_BUTTON_LEFT;
  mouse.has_button = true;
  mouse.any_button_pressed = true;
  mouse.x = 22.0f;
  term_mouse_event(t, &mouse);
  CHECK(cap_contains(&cap, "\x1b[<32;3;2M"));
  cap_reset(&cap);
  mouse.action = GHOSTTY_MOUSE_ACTION_PRESS;
  mouse.button = GHOSTTY_MOUSE_BUTTON_FOUR;
  mouse.has_button = true;
  mouse.any_button_pressed = false;
  mouse.x = 12.0f;
  term_mouse_event(t, &mouse);
  CHECK(cap_contains(&cap, "\x1b[<64;2;2M"));
  write_cstr(t, "\033c");

  /* Additional mouse formats and any-event motion without a button. */
  write_cstr(t, "\x1b[?1000h\x1b[?1015h");
  cap_reset(&cap);
  mouse = (TermMouseInput){
      .action = GHOSTTY_MOUSE_ACTION_PRESS,
      .button = GHOSTTY_MOUSE_BUTTON_LEFT,
      .has_button = true,
      .mods = 0,
      .x = 12.0f,
      .y = 20.0f,
      .any_button_pressed = true,
  };
  term_mouse_event(t, &mouse);
  CHECK(cap_contains(&cap, "\x1b[32;2;2M"));
  write_cstr(t, "\033c");

  write_cstr(t, "\x1b[?1000h\x1b[?1016h");
  cap_reset(&cap);
  term_mouse_event(t, &mouse);
  CHECK(cap_contains(&cap, "\x1b[<0;12;20M"));
  write_cstr(t, "\033c");

  write_cstr(t, "\x1b[?1003h\x1b[?1006h");
  cap_reset(&cap);
  mouse = (TermMouseInput){
      .action = GHOSTTY_MOUSE_ACTION_MOTION,
      .button = GHOSTTY_MOUSE_BUTTON_UNKNOWN,
      .has_button = false,
      .mods = 0,
      .x = 22.0f,
      .y = 20.0f,
      .any_button_pressed = false,
  };
  term_mouse_event(t, &mouse);
  CHECK(cap_contains(&cap, "\x1b[<35;3;2M"));
  write_cstr(t, "\033c");

  /* Focus reporting. */
  write_cstr(t, "\x1b[?1004h");
  cap_reset(&cap);
  term_focus_event(t, true);
  CHECK(cap.len == 3 && memcmp(cap.data, "\x1b[I", 3) == 0);
  cap_reset(&cap);
  term_focus_event(t, false);
  CHECK(cap.len == 3 && memcmp(cap.data, "\x1b[O", 3) == 0);
  write_cstr(t, "\033c");
  cap_reset(&cap);
  term_focus_event(t, true);
  CHECK(cap.len == 0);

  /* Bracketed paste and unsafe paste rejection. */
  write_cstr(t, "\x1b[?2004h");
  cap_reset(&cap);
  bool pasted = false;
  const char *paste_text = "hello\nworld";
  CHECK(term_paste(t, paste_text, strlen(paste_text), false, &pasted) ==
        GHOSTTY_SUCCESS);
  CHECK(pasted);
  CHECK(cap_contains(&cap, "\x1b[200~"));
  CHECK(cap_contains(&cap, "hello"));
  CHECK(cap_contains(&cap, "\x1b[201~"));
  write_cstr(t, "\033c");
  cap_reset(&cap);
  pasted = false;
  CHECK(term_paste(t, paste_text, strlen(paste_text), false, &pasted) ==
        GHOSTTY_REJECTED);
  CHECK(!pasted);
  CHECK(cap.len == 0);
  CHECK(term_paste(t, paste_text, strlen(paste_text), true, &pasted) ==
        GHOSTTY_SUCCESS);
  CHECK(pasted);
  CHECK(cap_contains(&cap, "hello"));
  CHECK(cap_contains(&cap, "\r"));

  /* Title, bell, clipboard OSC 52 write/read. */
  write_cstr(t, "\x1b]2;hello title\x07");
  CHECK(strcmp(cap.title, "hello title") == 0);
  char title[128];
  CHECK(term_title(t, title, sizeof(title)));
  CHECK(strcmp(title, "hello title") == 0);
  char short_title[5];
  CHECK(term_title(t, short_title, sizeof(short_title)));
  CHECK(strcmp(short_title, "hell") == 0);
  CHECK(!term_title(t, short_title, 0));
  write_cstr(t, "\x07");
  CHECK(cap.bells == 1);
  int writes_before = cap.clip_writes;
  write_cstr(t, "\x1b]52;c;aGVsbG8=\x07");
  CHECK(cap.clip_writes == writes_before + 1);
  CHECK(strcmp(cap.clip_text, "hello") == 0);
  cap_reset(&cap);
  int reads_before = cap.clip_reads;
  write_cstr(t, "\x1b]52;c;?\x07");
  CHECK(cap.clip_reads == reads_before + 1);
  CHECK(cap_contains(&cap, "Y2xpcA=="));

  /* Cursor position, XTWINOPS size, in-band size, and color scheme queries. */
  write_cstr(t, "\033c");
  CHECK(term_resize(t, 80, 24, 10, 20));
  term_update_render(t);
  term_render_clean(t);
  cap_reset(&cap);
  write_cstr(t, "\x1b[3;7H\x1b[6n");
  CHECK(cap_contains(&cap, "\x1b[3;7R"));
  cap_reset(&cap);
  write_cstr(t, "\x1b[18t");
  CHECK(cap_contains(&cap, "\x1b[8;24;80t"));
  cap_reset(&cap);
  write_cstr(t, "\x1b[14t");
  CHECK(cap_contains(&cap, "\x1b[4;480;800t"));
  cap_reset(&cap);
  write_cstr(t, "\x1b[16t");
  CHECK(cap_contains(&cap, "\x1b[6;20;10t"));
  cap_reset(&cap);
  write_cstr(t, "\x1b[19t");
  CHECK(cap_contains(&cap, "\x1b[9;24;80t"));
  cap_reset(&cap);
  write_cstr(t, "\x1b[?2048h");
  CHECK(cap_contains(&cap, "\x1b[48;24;80;480;800t"));
  write_cstr(t, "\x1b[?2048l");
  cap_reset(&cap);
  write_cstr(t, "\x1b[?996n");
  CHECK(cap_contains(&cap, "\x1b[?997;1n"));

  /* Render hold for synchronized output. */
  write_cstr(t, "\x1b[?2026h");
  CHECK(term_is_render_held(t));
  CHECK(term_update_render(t) == GHOSTTY_RENDER_STATE_DIRTY_FALSE);
  write_cstr(t, "\x1b[?2026l");
  CHECK(!term_is_render_held(t));
  CHECK(term_update_render(t) != GHOSTTY_RENDER_STATE_DIRTY_FALSE);
  term_render_clean(t);

  /* Resize and terminal reset release a render hold. */
  write_cstr(t, "\x1b[?2026h");
  CHECK(term_is_render_held(t));
  write_cstr(t, "held");
  CHECK(term_update_render(t) == GHOSTTY_RENDER_STATE_DIRTY_FALSE);
  CHECK(term_resize(t, 80, 24, 10, 20));
  CHECK(!term_is_render_held(t));
  CHECK(term_update_render(t) != GHOSTTY_RENDER_STATE_DIRTY_FALSE);
  term_render_clean(t);
  write_cstr(t, "\x1b[?2026h");
  CHECK(term_is_render_held(t));
  write_cstr(t, "held2");
  CHECK(term_update_render(t) == GHOSTTY_RENDER_STATE_DIRTY_FALSE);
  write_cstr(t, "\033c");
  CHECK(!term_is_render_held(t));
  CHECK(term_update_render(t) != GHOSTTY_RENDER_STATE_DIRTY_FALSE);
  term_render_clean(t);

  /* Selection plus text extraction. */
  write_cstr(t, "\033c" "hello world");
  term_update_render(t);
  CHECK(term_set_selection_viewport(t, 0, 0, 4, 0));
  term_update_render(t);
  CHECK(get_row_cells(state, 0, cells, 128, &count));
  for (int i = 0; i < 5; i++) CHECK(cells[i].selected);
  CHECK(!cells[5].selected);
  char *sel_text = NULL;
  size_t sel_len = 0;
  CHECK(term_selection_text(t, &sel_text, &sel_len));
  CHECK(sel_text && strcmp(sel_text, "hello") == 0);
  CHECK(sel_len == 5);
  term_free_text(sel_text);
  term_clear_selection(t);
  term_update_render(t);
  CHECK(get_row_cells(state, 0, cells, 128, &count));
  CHECK(!cells[0].selected);
  CHECK(!term_selection_text(t, &sel_text, &sel_len));
  term_render_clean(t);

  /* Multi-line selection, reversed endpoints, clamping, and wide graphemes. */
  write_cstr(t, "\033c" "abc\r\ndef");
  term_update_render(t);
  term_render_clean(t);
  CHECK(term_set_selection_viewport(t, 0, 0, 2, 1));
  term_update_render(t);
  CHECK(get_row_cells(state, 0, cells, 128, &count));
  CHECK(cells[0].selected);
  CHECK(term_selection_text(t, &sel_text, &sel_len));
  CHECK(sel_text && strcmp(sel_text, "abc\ndef") == 0 && sel_len == 7);
  term_free_text(sel_text);
  CHECK(term_set_selection_viewport(t, 2, 1, 0, 0));
  CHECK(term_selection_text(t, &sel_text, &sel_len));
  CHECK(sel_text && strcmp(sel_text, "abc\ndef") == 0);
  term_free_text(sel_text);
  CHECK(term_set_selection_viewport(t, -5, -5, 999, 999));
  term_update_render(t);
  CHECK(term_selection_text(t, &sel_text, &sel_len));
  CHECK(sel_text != NULL && strstr(sel_text, "abc") != NULL);
  term_free_text(sel_text);
  term_clear_selection(t);
  term_update_render(t);
  term_render_clean(t);

  write_cstr(t, "\x1b[2J\x1b[H\xe4\xb8\xad" "a");
  term_update_render(t);
  term_render_clean(t);
  CHECK(term_set_selection_viewport(t, 0, 0, 0, 0));
  CHECK(term_selection_text(t, &sel_text, &sel_len));
  CHECK(sel_text && strcmp(sel_text, "\xe4\xb8\xad") == 0 && sel_len == 3);
  term_free_text(sel_text);
  term_clear_selection(t);
  sel_text = NULL;
  sel_len = 99;
  CHECK(!term_selection_text(t, &sel_text, &sel_len));
  CHECK(sel_text == NULL && sel_len == 0);
  term_update_render(t);
  term_render_clean(t);

  /* Clickable links: OSC 8 hyperlinks and plain URLs with trailing punctuation
   * trimmed. */
  write_cstr(t, "\x1b[2J\x1b[H"
                "\x1b]8;;https://example.com\x1b\\link\x1b]8;;\x1b\\"
                "\r\nsee https://example.org/a. now");
  char *link = term_link_at(t, 0, 0);
  CHECK(link && strcmp(link, "https://example.com") == 0);
  free(link);
  link = term_link_at(t, 3, 0);
  CHECK(link && strcmp(link, "https://example.com") == 0);
  free(link);
  link = term_link_at(t, 4, 0);
  CHECK(link == NULL);
  link = term_link_at(t, 6, 1);
  CHECK(link && strcmp(link, "https://example.org/a") == 0);
  free(link);

  term_free(t);

  /* Large output burst with a bounded scrollback. */
  Capture cap2;
  memset(&cap2, 0, sizeof(cap2));
  Term *t2 = make_term(&cap2, 80, 24, 100);
  for (int i = 0; i < 5000; i++) {
    char line[64];
    int n = snprintf(line, sizeof(line), "burst line %04d\r\n", i);
    term_write(t2, (const uint8_t *)line, (size_t)n);
  }
  size_t total_rows = 0;
  ghostty_terminal_get(term_handle(t2), GHOSTTY_TERMINAL_DATA_TOTAL_ROWS,
                       &total_rows);
  CHECK(total_rows >= 24);
  CHECK(total_rows < 2000);
  CHECK(term_update_render(t2) != GHOSTTY_RENDER_STATE_DIRTY_FALSE);
  term_free(t2);
  free(cap2.data);

  /* Default geometry, no optional callbacks, and resize clamping to 1x1. */
  {
    TermCallbacks none = {0};
    TermOptions opts = {
        .cols = 0,
        .rows = 0,
        .cell_width = 0,
        .cell_height = 0,
        .theme = TERMO_THEME_DARK,
        .option_as_alt = TERMO_OPTION_AS_ALT_FALSE,
        .scrollback_lines = 100,
        .scrollback_bytes = 4096,
        .terminfo_name = NULL,
        .callbacks = none,
    };
    char err[256];
    Term *nt = NULL;
    CHECK(term_init(&nt, &opts, err, sizeof(err)));
    GhosttyRenderState ns = term_render_state(nt);
    CHECK(ns != NULL);
    CHECK(term_update_render(nt) != GHOSTTY_RENDER_STATE_DIRTY_FALSE);
    uint16_t nc = 0, nr = 0;
    ghostty_render_state_get(ns, GHOSTTY_RENDER_STATE_DATA_COLS, &nc);
    ghostty_render_state_get(ns, GHOSTTY_RENDER_STATE_DATA_ROWS, &nr);
    CHECK(nc == 80 && nr == 24);
    term_render_clean(nt);

    const char *queries =
        "\x1b[6n\x07\x1b]2;t\x07\x1b]52;c;aGk=\x07\x1b]52;c;?\x07";
    term_write(nt, (const uint8_t *)queries, strlen(queries));
    bool no_cb_pasted = false;
    CHECK(term_paste(nt, "x", 1, true, &no_cb_pasted) == GHOSTTY_SUCCESS);
    CHECK(no_cb_pasted);
    no_cb_pasted = true;
    CHECK(term_paste(nt, NULL, 0, false, &no_cb_pasted) == GHOSTTY_SUCCESS);
    CHECK(!no_cb_pasted);

    CHECK(term_resize(nt, 0, 0, 0, 0));
    CHECK(term_update_render(nt) != GHOSTTY_RENDER_STATE_DIRTY_FALSE);
    ghostty_render_state_get(ns, GHOSTTY_RENDER_STATE_DATA_COLS, &nc);
    ghostty_render_state_get(ns, GHOSTTY_RENDER_STATE_DATA_ROWS, &nr);
    CHECK(nc == 1 && nr == 1);
    term_render_clean(nt);

    char tiny[4];
    CHECK(!term_title(nt, tiny, 0));
    term_free(nt);
  }

  /* Light theme palette and color-scheme report. */
  {
    Capture lcap;
    memset(&lcap, 0, sizeof(lcap));
    Term *lt = make_term_theme(&lcap, 80, 24, 1000, TERMO_THEME_LIGHT);
    GhosttyRenderState ls = term_render_state(lt);
    CHECK(term_update_render(lt) != GHOSTTY_RENDER_STATE_DIRTY_FALSE);
    GhosttyRenderStateColors lcolors =
        GHOSTTY_INIT_SIZED(GhosttyRenderStateColors);
    CHECK(ghostty_render_state_get(ls, GHOSTTY_RENDER_STATE_DATA_COLORS,
                                   &lcolors) == GHOSTTY_SUCCESS);
    CHECK(lcolors.background.r == 0xff && lcolors.background.g == 0xff &&
          lcolors.background.b == 0xff);
    CHECK(lcolors.foreground.r == 0x1f && lcolors.foreground.g == 0x23 &&
          lcolors.foreground.b == 0x28);
    term_render_clean(lt);
    cap_reset(&lcap);
    write_cstr(lt, "\x1b[?996n");
    CHECK(cap_contains(&lcap, "\x1b[?997;2n"));
    write_cstr(lt, "\x1b]2;light title\x07");
    CHECK(strcmp(lcap.title, "light title") == 0);
    term_free(lt);
    free(lcap.data);
  }

  free(cap.data);
  printf("test_vt: ok\n");
  return 0;
}
