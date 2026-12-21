#include "app.h"

#include "platform.h"
#include "renderer.h"
#include "term.h"

#include <SDL3/SDL.h>
#include <ghostty/vt.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <pwd.h>
#include <unistd.h>
#endif

typedef struct PtyChunk {
  struct PtyChunk *next;
  size_t len;
  uint8_t data[];
} PtyChunk;

typedef struct {
  SDL_Window *window;
  SDL_Renderer *sdl;
  Renderer *renderer;
  Term *term;
  TermoPty *pty;
  SDL_Thread *reader;
  SDL_Mutex *queue_lock;
  SDL_AtomicInt pty_eof;
  SDL_AtomicInt pty_error;
  PtyChunk *head;
  PtyChunk *tail;
  Uint32 wake_type;
  TermoConfig config;
  int cols;
  int rows;
  int cell_w;
  int cell_h;
  float pixel_scale;
  bool quit;
  bool redraw;
  bool invalidate;
  bool selecting;
  int sel_anchor_col;
  int sel_anchor_row;
  int sel_last_col;
  int sel_last_row;
  SDL_Cursor *text_cursor;
  SDL_Cursor *pointer_cursor;
  int hover_col;
  int hover_row;
  bool hover_link;
  bool mouse_link_click;
  bool tracking_button_down;
  GhosttyMouseButton tracking_button;
  bool running;
} App;

static bool is_clickable_url(const char *url) {
  if (!url) return false;
  return strncmp(url, "https://", 8) == 0 ||
         strncmp(url, "http://", 7) == 0 ||
         strncmp(url, "mailto:", 7) == 0;
}

static void app_wake(App *app) {
  SDL_Event ev;
  memset(&ev, 0, sizeof(ev));
  ev.type = app->wake_type;
  ev.user.type = app->wake_type;
  ev.user.data1 = app;
  SDL_PushEvent(&ev);
}

static int reader_thread(void *data) {
  App *app = data;
  uint8_t buf[16384];
  for (;;) {
    long n = termo_pty_read(app->pty, buf, sizeof(buf));
    if (n > 0) {
      PtyChunk *chunk = malloc(sizeof(*chunk) + (size_t)n);
      if (!chunk) {
        SDL_SetAtomicInt(&app->pty_error, 1);
        app_wake(app);
        break;
      }
      chunk->next = NULL;
      chunk->len = (size_t)n;
      memcpy(chunk->data, buf, (size_t)n);
      SDL_LockMutex(app->queue_lock);
      if (app->tail)
        app->tail->next = chunk;
      else
        app->head = chunk;
      app->tail = chunk;
      SDL_UnlockMutex(app->queue_lock);
      app_wake(app);
    } else if (n == 0) {
      SDL_SetAtomicInt(&app->pty_eof, 1);
      app_wake(app);
      break;
    } else if (n == -2) {
      break;
    } else {
      SDL_SetAtomicInt(&app->pty_error, 1);
      app_wake(app);
      break;
    }
  }
  return 0;
}

static void app_drain_pty(App *app) {
  for (;;) {
    SDL_LockMutex(app->queue_lock);
    PtyChunk *list = app->head;
    app->head = NULL;
    app->tail = NULL;
    SDL_UnlockMutex(app->queue_lock);
    if (!list) break;
    while (list) {
      PtyChunk *next = list->next;
      term_write(app->term, list->data, list->len);
      free(list);
      list = next;
    }
    app->redraw = true;
  }
}

static void app_cb_write_pty(void *userdata, const uint8_t *data, size_t len) {
  App *app = userdata;
  if (app->pty) termo_pty_write(app->pty, data, len);
}

static void app_cb_title(void *userdata, const char *title, size_t len) {
  App *app = userdata;
  if (!app->running) return;
  if (len == 0) {
    SDL_SetWindowTitle(app->window, TERMO_NAME);
    return;
  }
  char buf[512];
  size_t n = len < sizeof(buf) - 1 ? len : sizeof(buf) - 1;
  size_t j = 0;
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)title[i];
    if (c < 0x20 || c == 0x7f) c = ' ';
    buf[j++] = (char)c;
  }
  buf[j] = '\0';
  char full[600];
  snprintf(full, sizeof(full), "%s - %s", buf, TERMO_NAME);
  SDL_SetWindowTitle(app->window, full);
}

static void app_cb_bell(void *userdata) {
  App *app = userdata;
  if (app->window) SDL_FlashWindow(app->window, SDL_FLASH_BRIEFLY);
}

static void app_cb_clipboard_write(void *userdata,
                                   const GhosttyClipboardWrite *write) {
  (void)userdata;
  GhosttyClipboardWriteReply reply =
      GHOSTTY_INIT_SIZED(GhosttyClipboardWriteReply);
  reply.result = GHOSTTY_CLIPBOARD_WRITE_RESULT_UNSUPPORTED;

  if (write->contents_len == 0) {
    bool ok = write->location == GHOSTTY_CLIPBOARD_LOCATION_PRIMARY
                  ? SDL_SetPrimarySelectionText("")
                  : SDL_SetClipboardText("");
    reply.result = ok ? GHOSTTY_CLIPBOARD_WRITE_RESULT_SUCCESS
                      : GHOSTTY_CLIPBOARD_WRITE_RESULT_IO_ERROR;
    write->reply(write, &reply);
    return;
  }

  for (size_t i = 0; i < write->contents_len; i++) {
    const GhosttyClipboardContent *c = &write->contents[i];
    if (c->mime.len != 10 ||
        memcmp(c->mime.ptr, "text/plain", 10) != 0)
      continue;
    if (c->data.len && memchr(c->data.ptr, 0, c->data.len)) {
      reply.result = GHOSTTY_CLIPBOARD_WRITE_RESULT_INVALID_DATA;
      break;
    }
    char *text = malloc(c->data.len + 1);
    if (!text) {
      reply.result = GHOSTTY_CLIPBOARD_WRITE_RESULT_BUSY;
      break;
    }
    if (c->data.len) memcpy(text, c->data.ptr, c->data.len);
    text[c->data.len] = '\0';
    bool ok = write->location == GHOSTTY_CLIPBOARD_LOCATION_PRIMARY
                  ? SDL_SetPrimarySelectionText(text)
                  : SDL_SetClipboardText(text);
    free(text);
    reply.result = ok ? GHOSTTY_CLIPBOARD_WRITE_RESULT_SUCCESS
                      : GHOSTTY_CLIPBOARD_WRITE_RESULT_IO_ERROR;
    break;
  }
  write->reply(write, &reply);
}

static void app_cb_clipboard_read(void *userdata,
                                  const GhosttyClipboardRead *read) {
  (void)userdata;
  char *text = read->location == GHOSTTY_CLIPBOARD_LOCATION_PRIMARY
                   ? SDL_GetPrimarySelectionText()
                   : SDL_GetClipboardText();
  size_t len = text ? strlen(text) : 0;
  GhosttyString mime = {.ptr = (const uint8_t *)"text/plain", .len = 10};
  GhosttyString data = {.ptr = (const uint8_t *)(text ? text : ""), .len = len};
  GhosttyClipboardContent content = {.mime = mime, .data = data};
  const GhosttyString available[1] = {mime};
  GhosttyClipboardReadReply reply = GHOSTTY_INIT_SIZED(GhosttyClipboardReadReply);
  reply.result = GHOSTTY_CLIPBOARD_READ_RESULT_SUCCESS;
  reply.contents = &content;
  reply.contents_len = 1;
  reply.available = available;
  reply.available_len = 1;
  read->reply(read, &reply);
  if (text) SDL_free(text);
}

static GhosttyMods mods_from_sdl(SDL_Keymod mod) {
  GhosttyMods m = 0;
  if (mod & SDL_KMOD_SHIFT) {
    m |= GHOSTTY_MODS_SHIFT;
    if (mod & SDL_KMOD_RSHIFT) m |= GHOSTTY_MODS_SHIFT_SIDE;
  }
  if (mod & SDL_KMOD_CTRL) {
    m |= GHOSTTY_MODS_CTRL;
    if (mod & SDL_KMOD_RCTRL) m |= GHOSTTY_MODS_CTRL_SIDE;
  }
  if (mod & SDL_KMOD_ALT) {
    m |= GHOSTTY_MODS_ALT;
    if (mod & SDL_KMOD_RALT) m |= GHOSTTY_MODS_ALT_SIDE;
  }
  if (mod & SDL_KMOD_GUI) {
    m |= GHOSTTY_MODS_SUPER;
    if (mod & SDL_KMOD_RGUI) m |= GHOSTTY_MODS_SUPER_SIDE;
  }
  if (mod & SDL_KMOD_CAPS) m |= GHOSTTY_MODS_CAPS_LOCK;
  if (mod & SDL_KMOD_NUM) m |= GHOSTTY_MODS_NUM_LOCK;
  return m;
}

static GhosttyKey key_from_scancode(SDL_Scancode sc) {
  if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) {
    return (GhosttyKey)(GHOSTTY_KEY_A + (sc - SDL_SCANCODE_A));
  }
  if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) {
    return (GhosttyKey)(GHOSTTY_KEY_F1 + (sc - SDL_SCANCODE_F1));
  }
  if (sc >= SDL_SCANCODE_F13 && sc <= SDL_SCANCODE_F24) {
    return (GhosttyKey)(GHOSTTY_KEY_F13 + (sc - SDL_SCANCODE_F13));
  }
  if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9) {
    return (GhosttyKey)(GHOSTTY_KEY_NUMPAD_1 + (sc - SDL_SCANCODE_KP_1));
  }
  switch (sc) {
    case SDL_SCANCODE_1: return GHOSTTY_KEY_DIGIT_1;
    case SDL_SCANCODE_2: return GHOSTTY_KEY_DIGIT_2;
    case SDL_SCANCODE_3: return GHOSTTY_KEY_DIGIT_3;
    case SDL_SCANCODE_4: return GHOSTTY_KEY_DIGIT_4;
    case SDL_SCANCODE_5: return GHOSTTY_KEY_DIGIT_5;
    case SDL_SCANCODE_6: return GHOSTTY_KEY_DIGIT_6;
    case SDL_SCANCODE_7: return GHOSTTY_KEY_DIGIT_7;
    case SDL_SCANCODE_8: return GHOSTTY_KEY_DIGIT_8;
    case SDL_SCANCODE_9: return GHOSTTY_KEY_DIGIT_9;
    case SDL_SCANCODE_0: return GHOSTTY_KEY_DIGIT_0;
    case SDL_SCANCODE_MINUS: return GHOSTTY_KEY_MINUS;
    case SDL_SCANCODE_EQUALS: return GHOSTTY_KEY_EQUAL;
    case SDL_SCANCODE_LEFTBRACKET: return GHOSTTY_KEY_BRACKET_LEFT;
    case SDL_SCANCODE_RIGHTBRACKET: return GHOSTTY_KEY_BRACKET_RIGHT;
    case SDL_SCANCODE_BACKSLASH: return GHOSTTY_KEY_BACKSLASH;
    case SDL_SCANCODE_SEMICOLON: return GHOSTTY_KEY_SEMICOLON;
    case SDL_SCANCODE_APOSTROPHE: return GHOSTTY_KEY_QUOTE;
    case SDL_SCANCODE_GRAVE: return GHOSTTY_KEY_BACKQUOTE;
    case SDL_SCANCODE_COMMA: return GHOSTTY_KEY_COMMA;
    case SDL_SCANCODE_PERIOD: return GHOSTTY_KEY_PERIOD;
    case SDL_SCANCODE_SLASH: return GHOSTTY_KEY_SLASH;
    case SDL_SCANCODE_SPACE: return GHOSTTY_KEY_SPACE;
    case SDL_SCANCODE_RETURN: return GHOSTTY_KEY_ENTER;
    case SDL_SCANCODE_KP_ENTER: return GHOSTTY_KEY_NUMPAD_ENTER;
    case SDL_SCANCODE_ESCAPE: return GHOSTTY_KEY_ESCAPE;
    case SDL_SCANCODE_BACKSPACE: return GHOSTTY_KEY_BACKSPACE;
    case SDL_SCANCODE_TAB: return GHOSTTY_KEY_TAB;
    case SDL_SCANCODE_DELETE: return GHOSTTY_KEY_DELETE;
    case SDL_SCANCODE_INSERT: return GHOSTTY_KEY_INSERT;
    case SDL_SCANCODE_HOME: return GHOSTTY_KEY_HOME;
    case SDL_SCANCODE_END: return GHOSTTY_KEY_END;
    case SDL_SCANCODE_PAGEUP: return GHOSTTY_KEY_PAGE_UP;
    case SDL_SCANCODE_PAGEDOWN: return GHOSTTY_KEY_PAGE_DOWN;
    case SDL_SCANCODE_RIGHT: return GHOSTTY_KEY_ARROW_RIGHT;
    case SDL_SCANCODE_LEFT: return GHOSTTY_KEY_ARROW_LEFT;
    case SDL_SCANCODE_DOWN: return GHOSTTY_KEY_ARROW_DOWN;
    case SDL_SCANCODE_UP: return GHOSTTY_KEY_ARROW_UP;
    case SDL_SCANCODE_KP_0: return GHOSTTY_KEY_NUMPAD_0;
    case SDL_SCANCODE_KP_DIVIDE: return GHOSTTY_KEY_NUMPAD_DIVIDE;
    case SDL_SCANCODE_KP_MULTIPLY: return GHOSTTY_KEY_NUMPAD_MULTIPLY;
    case SDL_SCANCODE_KP_MINUS: return GHOSTTY_KEY_NUMPAD_SUBTRACT;
    case SDL_SCANCODE_KP_PLUS: return GHOSTTY_KEY_NUMPAD_ADD;
    case SDL_SCANCODE_KP_PERIOD: return GHOSTTY_KEY_NUMPAD_DECIMAL;
    case SDL_SCANCODE_KP_EQUALS: return GHOSTTY_KEY_NUMPAD_EQUAL;
    case SDL_SCANCODE_KP_COMMA: return GHOSTTY_KEY_NUMPAD_COMMA;
    case SDL_SCANCODE_NUMLOCKCLEAR: return GHOSTTY_KEY_NUM_LOCK;
    case SDL_SCANCODE_LCTRL: return GHOSTTY_KEY_CONTROL_LEFT;
    case SDL_SCANCODE_RCTRL: return GHOSTTY_KEY_CONTROL_RIGHT;
    case SDL_SCANCODE_LSHIFT: return GHOSTTY_KEY_SHIFT_LEFT;
    case SDL_SCANCODE_RSHIFT: return GHOSTTY_KEY_SHIFT_RIGHT;
    case SDL_SCANCODE_LALT: return GHOSTTY_KEY_ALT_LEFT;
    case SDL_SCANCODE_RALT: return GHOSTTY_KEY_ALT_RIGHT;
    case SDL_SCANCODE_LGUI: return GHOSTTY_KEY_META_LEFT;
    case SDL_SCANCODE_RGUI: return GHOSTTY_KEY_META_RIGHT;
    case SDL_SCANCODE_CAPSLOCK: return GHOSTTY_KEY_CAPS_LOCK;
    case SDL_SCANCODE_PRINTSCREEN: return GHOSTTY_KEY_PRINT_SCREEN;
    case SDL_SCANCODE_SCROLLLOCK: return GHOSTTY_KEY_SCROLL_LOCK;
    case SDL_SCANCODE_PAUSE: return GHOSTTY_KEY_PAUSE;
    case SDL_SCANCODE_MENU: return GHOSTTY_KEY_CONTEXT_MENU;
    default: return GHOSTTY_KEY_UNIDENTIFIED;
  }
}

static bool key_is_text(GhosttyKey key) {
  return (key >= GHOSTTY_KEY_BACKQUOTE && key <= GHOSTTY_KEY_SLASH) ||
         key == GHOSTTY_KEY_SPACE;
}

static size_t encode_utf8(uint32_t cp, char out[4]) {
  if (cp <= 0x7f) {
    out[0] = (char)cp;
    return 1;
  }
  if (cp <= 0x7ff) {
    out[0] = (char)(0xc0 | (cp >> 6));
    out[1] = (char)(0x80 | (cp & 0x3f));
    return 2;
  }
  if (cp >= 0xd800 && cp <= 0xdfff) return 0;
  if (cp <= 0xffff) {
    out[0] = (char)(0xe0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
    out[2] = (char)(0x80 | (cp & 0x3f));
    return 3;
  }
  if (cp <= 0x10ffff) {
    out[0] = (char)(0xf0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
    out[3] = (char)(0x80 | (cp & 0x3f));
    return 4;
  }
  return 0;
}

static bool keycode_printable(SDL_Keycode kc, uint32_t *out_cp) {
  if (kc & 0x40000000u) return false;
  if (kc < 0x20 || kc == 0x7f) return false;
  if (kc >= 0xd800 && kc <= 0xdfff) return false;
  if (kc > 0x10ffff) return false;
  *out_cp = (uint32_t)kc;
  return true;
}

static void app_copy_selection(App *app) {
  char *text = NULL;
  size_t len = 0;
  if (!term_selection_text(app->term, &text, &len)) return;
  if (text && len > 0) SDL_SetClipboardText(text);
  term_free_text(text);
}

static void app_paste_clipboard(App *app) {
  if (!SDL_HasClipboardText()) return;
  char *text = SDL_GetClipboardText();
  if (!text) return;
  size_t len = strlen(text);
  if (len == 0) {
    SDL_free(text);
    return;
  }
  bool pasted = false;
  GhosttyResult r = term_paste(app->term, text, len, false, &pasted);
  if (r == GHOSTTY_REJECTED) {
    SDL_MessageBoxButtonData buttons[2] = {
        {.flags = SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT,
         .buttonID = 1,
         .text = "Paste anyway"},
        {.flags = SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT,
         .buttonID = 0,
         .text = "Cancel"},
    };
    SDL_MessageBoxData data = {
        .flags = SDL_MESSAGEBOX_WARNING,
        .window = app->window,
        .title = TERMO_NAME,
        .message = "The clipboard contains line breaks or unsafe control "
                   "sequences. Paste anyway?",
        .numbuttons = 2,
        .buttons = buttons,
    };
    int button = -1;
    if (SDL_ShowMessageBox(&data, &button) && button == 1)
      term_paste(app->term, text, len, true, &pasted);
  }
  SDL_free(text);
}

static void app_scroll(App *app, int delta) {
  if (!term_scroll(app->term, delta)) return;
  app->invalidate = true;
  app->redraw = true;
}

static void app_handle_key(App *app, const SDL_KeyboardEvent *ev,
                           bool is_down) {
  SDL_Keymod mod = ev->mod;
  bool ctrl = (mod & SDL_KMOD_CTRL) != 0;
  bool shift = (mod & SDL_KMOD_SHIFT) != 0;
  bool alt = (mod & SDL_KMOD_ALT) != 0;
  bool gui = (mod & SDL_KMOD_GUI) != 0;

#ifdef __APPLE__
  const bool is_mac = true;
#else
  const bool is_mac = false;
#endif

  if (is_down) {
    bool copy = (is_mac && gui && ev->key == SDLK_C) ||
                (ctrl && shift && ev->key == SDLK_C);
    bool paste = (is_mac && gui && ev->key == SDLK_V) ||
                 (ctrl && shift && ev->key == SDLK_V) ||
                 (shift && ev->key == SDLK_INSERT);
    if (copy) {
      app_copy_selection(app);
      return;
    }
    if (paste) {
      app_paste_clipboard(app);
      return;
    }
    if (is_mac && gui && (ev->key == SDLK_Q || ev->key == SDLK_W)) {
      app->quit = true;
      return;
    }
    if (shift && ev->key == SDLK_PAGEUP) {
      int step = app->rows / 2 > 0 ? app->rows / 2 : 1;
      app_scroll(app, -step);
      return;
    }
    if (shift && ev->key == SDLK_PAGEDOWN) {
      int step = app->rows / 2 > 0 ? app->rows / 2 : 1;
      app_scroll(app, step);
      return;
    }
  }

  if (gui) return; /* OS/terminal-reserved super combos */

  GhosttyKey key = key_from_scancode(ev->scancode);
  if (key == GHOSTTY_KEY_UNIDENTIFIED) return;
  bool text_key = key_is_text(key);
  bool alt_as_alt = !is_mac || app->config.option_as_alt != TERMO_OPTION_AS_ALT_FALSE;
  bool encode = !text_key || ctrl || (alt && alt_as_alt);
  if (!encode) {
    /* Printable text is delivered through SDL_EVENT_TEXT_INPUT. */
    return;
  }

  SDL_Keycode unshifted =
      SDL_GetKeyFromScancode(ev->scancode, SDL_KMOD_NONE, false);
  SDL_Keycode shifted = SDL_GetKeyFromScancode(
      ev->scancode, mod & (SDL_KMOD_SHIFT | SDL_KMOD_CAPS), false);
  uint32_t cp = 0;
  char utf8[4];
  size_t utf8_len = 0;
  uint32_t unshifted_cp = 0;
  if (keycode_printable(unshifted, &unshifted_cp)) {
    uint32_t text_cp = unshifted_cp;
    uint32_t shifted_cp = 0;
    if (keycode_printable(shifted, &shifted_cp)) text_cp = shifted_cp;
    if (text_cp >= 0x20 && text_cp != 0x7f && text_cp != 0x00) {
      utf8_len = encode_utf8(text_cp, utf8);
      cp = text_cp;
    }
  }
  if (!cp) unshifted_cp = 0;

  TermKeyInput in = {
      .key = key,
      .action = is_down
                    ? (ev->repeat ? GHOSTTY_KEY_ACTION_REPEAT
                                  : GHOSTTY_KEY_ACTION_PRESS)
                    : GHOSTTY_KEY_ACTION_RELEASE,
      .mods = mods_from_sdl(mod),
      .utf8 = utf8_len ? utf8 : NULL,
      .utf8_len = utf8_len,
      .unshifted_codepoint = unshifted_cp,
      .composing = false,
  };
  term_key_event(app->term, &in);
}

static bool cell_from_pixel(App *app, float px, float py, int *col, int *row) {
  if (app->cell_w <= 0 || app->cell_h <= 0) return false;
  int c = (int)floorf(px / (float)app->cell_w);
  int r = (int)floorf(py / (float)app->cell_h);
  if (c < 0) c = 0;
  if (r < 0) r = 0;
  if (c >= app->cols) c = app->cols - 1;
  if (r >= app->rows) r = app->rows - 1;
  *col = c;
  *row = r;
  return true;
}

static void app_update_hover(App *app, float px, float py) {
  if (px < 0 || py < 0 || px >= app->cols * app->cell_w ||
      py >= app->rows * app->cell_h) {
    app->hover_col = -1;
    app->hover_row = -1;
    if (app->hover_link) {
      app->hover_link = false;
      if (app->text_cursor) SDL_SetCursor(app->text_cursor);
    }
    return;
  }
  int col = 0, row = 0;
  if (!cell_from_pixel(app, px, py, &col, &row)) return;
  if (col == app->hover_col && row == app->hover_row) return;
  app->hover_col = col;
  app->hover_row = row;
  char *link = term_link_at(app->term, col, row);
  bool has = link && is_clickable_url(link);
  free(link);
  if (has != app->hover_link) {
    app->hover_link = has;
    if (has && app->pointer_cursor)
      SDL_SetCursor(app->pointer_cursor);
    else if (app->text_cursor)
      SDL_SetCursor(app->text_cursor);
  }
}

static void app_clear_hover(App *app) {
  app->hover_col = -1;
  app->hover_row = -1;
  if (app->hover_link) {
    app->hover_link = false;
    if (app->text_cursor) SDL_SetCursor(app->text_cursor);
  }
}

static bool app_mouse_tracking(App *app) {
  bool active = false;
  if (ghostty_terminal_get(term_handle(app->term),
                           GHOSTTY_TERMINAL_DATA_MOUSE_TRACKING,
                           &active) != GHOSTTY_SUCCESS)
    return false;
  return active;
}

static void window_to_render(App *app, float wx, float wy, float *px,
                             float *py) {
  if (!SDL_RenderCoordinatesFromWindow(app->sdl, wx, wy, px, py)) {
    *px = wx;
    *py = wy;
  }
}

static GhosttyMouseButton mouse_button_from_sdl(Uint8 button) {
  switch (button) {
    case SDL_BUTTON_LEFT: return GHOSTTY_MOUSE_BUTTON_LEFT;
    case SDL_BUTTON_RIGHT: return GHOSTTY_MOUSE_BUTTON_RIGHT;
    case SDL_BUTTON_MIDDLE: return GHOSTTY_MOUSE_BUTTON_MIDDLE;
    case SDL_BUTTON_X1: return GHOSTTY_MOUSE_BUTTON_EIGHT;
    case SDL_BUTTON_X2: return GHOSTTY_MOUSE_BUTTON_NINE;
    default: return GHOSTTY_MOUSE_BUTTON_UNKNOWN;
  }
}

static GhosttyMouseButton held_button_from_state(SDL_MouseButtonFlags state) {
  if (state & SDL_BUTTON_LMASK) return GHOSTTY_MOUSE_BUTTON_LEFT;
  if (state & SDL_BUTTON_RMASK) return GHOSTTY_MOUSE_BUTTON_RIGHT;
  if (state & SDL_BUTTON_MMASK) return GHOSTTY_MOUSE_BUTTON_MIDDLE;
  if (state & SDL_BUTTON_X1MASK) return GHOSTTY_MOUSE_BUTTON_EIGHT;
  if (state & SDL_BUTTON_X2MASK) return GHOSTTY_MOUSE_BUTTON_NINE;
  return GHOSTTY_MOUSE_BUTTON_UNKNOWN;
}

static void app_handle_mouse_button(App *app, const SDL_MouseButtonEvent *ev) {
  float px, py;
  window_to_render(app, ev->x, ev->y, &px, &py);
  SDL_Keymod mod = SDL_GetModState();
  bool tracking = app_mouse_tracking(app);
  bool shift = (mod & SDL_KMOD_SHIFT) != 0;
  bool local = !tracking || shift;

  if (ev->button == SDL_BUTTON_LEFT) {
    int col = 0, row = 0;
    if (ev->down) {
#ifdef __APPLE__
      bool link_mod = (mod & SDL_KMOD_GUI) != 0;
#else
      bool link_mod = (mod & SDL_KMOD_CTRL) != 0;
#endif
      if (link_mod && cell_from_pixel(app, px, py, &col, &row)) {
        char *link = term_link_at(app->term, col, row);
        if (link && is_clickable_url(link)) {
          SDL_OpenURL(link);
          free(link);
          app->mouse_link_click = true;
          return;
        }
        free(link);
      }
    } else if (app->mouse_link_click) {
      app->mouse_link_click = false;
      return;
    }
    if (local && cell_from_pixel(app, px, py, &col, &row)) {
      if (ev->down) {
        app->selecting = true;
        app->sel_anchor_col = col;
        app->sel_anchor_row = row;
        app->sel_last_col = col;
        app->sel_last_row = row;
        term_set_selection_viewport(app->term, col, row, col, row);
        app->invalidate = true;
        app->redraw = true;
        SDL_CaptureMouse(true);
      } else if (app->selecting) {
        if (col != app->sel_last_col || row != app->sel_last_row) {
          app->sel_last_col = col;
          app->sel_last_row = row;
          term_set_selection_viewport(app->term, app->sel_anchor_col,
                                      app->sel_anchor_row, col, row);
          app->invalidate = true;
          app->redraw = true;
        }
        app->selecting = false;
        SDL_CaptureMouse(false);
        /* Clipboard on select: copy as soon as the selection is released. */
        app_copy_selection(app);
      }
      return;
    }
  }

  if (!tracking) return;
  GhosttyMouseButton button = mouse_button_from_sdl(ev->button);
  if (button == GHOSTTY_MOUSE_BUTTON_UNKNOWN) return;
  if (ev->down) {
    app->tracking_button_down = true;
    app->tracking_button = button;
  } else {
    app->tracking_button_down = false;
    app->tracking_button = GHOSTTY_MOUSE_BUTTON_UNKNOWN;
  }
  TermMouseInput in = {
      .action = ev->down ? GHOSTTY_MOUSE_ACTION_PRESS
                         : GHOSTTY_MOUSE_ACTION_RELEASE,
      .button = button,
      .has_button = true,
      .mods = mods_from_sdl(SDL_GetModState()),
      .x = px,
      .y = py,
      .any_button_pressed = ev->down,
  };
  term_mouse_event(app->term, &in);
}

static void app_handle_mouse_motion(App *app, const SDL_MouseMotionEvent *ev) {
  float px, py;
  window_to_render(app, ev->x, ev->y, &px, &py);

  if (!app->selecting) app_update_hover(app, px, py);

  if (app->selecting) {
    int col = 0, row = 0;
    if (cell_from_pixel(app, px, py, &col, &row) &&
        (col != app->sel_last_col || row != app->sel_last_row)) {
      app->sel_last_col = col;
      app->sel_last_row = row;
      term_set_selection_viewport(app->term, app->sel_anchor_col,
                                  app->sel_anchor_row, col, row);
      app->invalidate = true;
      app->redraw = true;
    }
    return;
  }

  if (!app_mouse_tracking(app)) return;

  /* For drags, encode the held button on motion events; otherwise apps like
   * tmux only see a hover motion instead of a mouse-drag selection. */
  GhosttyMouseButton held = held_button_from_state(ev->state);
  if (held == GHOSTTY_MOUSE_BUTTON_UNKNOWN && app->tracking_button_down)
    held = app->tracking_button;
  bool any_pressed = ev->state != 0 || app->tracking_button_down;
  TermMouseInput in = {
      .action = GHOSTTY_MOUSE_ACTION_MOTION,
      .button = held,
      .has_button = held != GHOSTTY_MOUSE_BUTTON_UNKNOWN,
      .mods = mods_from_sdl(SDL_GetModState()),
      .x = px,
      .y = py,
      .any_button_pressed = any_pressed,
  };
  term_mouse_event(app->term, &in);
}

static void app_handle_mouse_wheel(App *app, const SDL_MouseWheelEvent *ev) {
  SDL_Keymod mod = SDL_GetModState();
  bool shift = (mod & SDL_KMOD_SHIFT) != 0;
  /* SDL already applies the OS scroll direction: macOS natural scrolling
   * reports FLIPPED with reversed deltas. Use the deltas as reported so the
   * system setting is respected. */
  float y = ev->y;
  if (y == 0) return;

  bool tracking = app_mouse_tracking(app);
  if (tracking && !shift) {
    float px, py;
    window_to_render(app, ev->mouse_x, ev->mouse_y, &px, &py);
    TermMouseInput in = {
        .action = GHOSTTY_MOUSE_ACTION_PRESS,
        .button = y > 0 ? GHOSTTY_MOUSE_BUTTON_FOUR : GHOSTTY_MOUSE_BUTTON_FIVE,
        .has_button = true,
        .mods = mods_from_sdl(mod),
        .x = px,
        .y = py,
        .any_button_pressed = false,
    };
    term_mouse_event(app->term, &in);
    return;
  }

  int lines = (int)roundf(y * 3.0f);
  if (lines == 0) lines = y > 0 ? 1 : -1;
  app_scroll(app, -lines);
}

static void app_configure_grid(App *app) {
  int ww = 0, wh = 0, pw = 0, ph = 0;
  SDL_GetWindowSize(app->window, &ww, &wh);
  SDL_GetWindowSizeInPixels(app->window, &pw, &ph);
  if (pw <= 0 || ph <= 0) return;

  float scale = (ww > 0) ? (float)pw / (float)ww : 1.0f;
  if (!(scale > 0.0f)) scale = 1.0f;
  if (fabsf(scale - app->pixel_scale) > 0.01f) {
    char err[256];
    if (renderer_reload_font(app->renderer, &app->config, scale, err,
                             sizeof(err))) {
      app->pixel_scale = scale;
      app->invalidate = true;
    } else {
      fprintf(stderr, "%s: %s\n", TERMO_NAME, err);
    }
  }

  int cw = renderer_cell_width(app->renderer);
  int ch = renderer_cell_height(app->renderer);
  if (cw <= 0) cw = 1;
  if (ch <= 0) ch = 1;
  int cols = pw / cw;
  int rows = ph / ch;
  if (cols < 1) cols = 1;
  if (rows < 1) rows = 1;
  if (cols > 1000) cols = 1000;
  if (rows > 1000) rows = 1000;

  app->cols = cols;
  app->rows = rows;
  app->cell_w = cw;
  app->cell_h = ch;
  if (!app->term) return;
  term_resize(app->term, (uint16_t)cols, (uint16_t)rows, (uint32_t)cw,
              (uint32_t)ch);
  if (app->pty)
    termo_pty_resize(app->pty, cols, rows);
  app->invalidate = true;
  app->redraw = true;
}

static void app_present(App *app) {
  if (!app->redraw && !app->invalidate) return;
  if (term_is_render_held(app->term)) {
    app->redraw = true;
    return;
  }
  if (app->invalidate) renderer_invalidate(app->renderer);
  GhosttyRenderStateDirty dirty = term_update_render(app->term);
  bool presented = renderer_draw(
      app->renderer, term_render_state(app->term), dirty, (uint16_t)app->cols,
      (uint16_t)app->rows);
  if (presented) {
    term_render_clean(app->term);
    app->redraw = false;
    app->invalidate = false;
  }
}

static void app_handle_event(App *app, const SDL_Event *ev) {
  if (ev->type == app->wake_type) {
    app_drain_pty(app);
    return;
  }
  switch (ev->type) {
    case SDL_EVENT_QUIT:
      app->quit = true;
      break;
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
      if (ev->window.windowID == SDL_GetWindowID(app->window))
        app->quit = true;
      break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
      term_focus_event(app->term, true);
      break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
      if (app->selecting) {
        app->selecting = false;
        SDL_CaptureMouse(false);
      }
      app_clear_hover(app);
      term_focus_event(app->term, false);
      break;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
      app_clear_hover(app);
      break;
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
      app_configure_grid(app);
      break;
    case SDL_EVENT_WINDOW_EXPOSED:
    case SDL_EVENT_WINDOW_RESTORED:
    case SDL_EVENT_WINDOW_SHOWN:
      app->redraw = true;
      break;
    case SDL_EVENT_KEY_DOWN:
      app_handle_key(app, &ev->key, true);
      break;
    case SDL_EVENT_KEY_UP:
      app_handle_key(app, &ev->key, false);
      break;
    case SDL_EVENT_TEXT_INPUT: {
      const char *text = ev->text.text;
      if (!text || !text[0]) break;
#ifdef __APPLE__
      if (app->config.option_as_alt != TERMO_OPTION_AS_ALT_FALSE &&
          (SDL_GetModState() & SDL_KMOD_ALT))
        break;
#endif
      /* Ignore stray C0 controls from key events handled by the encoder. */
      bool control_only = true;
      for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if (*p >= 0x20 && *p != 0x7f) {
          control_only = false;
          break;
        }
      }
      if (control_only) break;
      term_text_input(app->term, text, strlen(text));
      break;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
      app_handle_mouse_button(app, &ev->button);
      break;
    case SDL_EVENT_MOUSE_MOTION:
      app_handle_mouse_motion(app, &ev->motion);
      break;
    case SDL_EVENT_MOUSE_WHEEL:
      app_handle_mouse_wheel(app, &ev->wheel);
      break;
    default:
      break;
  }
}

static char **build_shell_argv(const TermoConfig *config, const char *shell) {
  (void)config;
  char **argv = calloc(3, sizeof(char *));
  if (!argv) return NULL;
  argv[0] = strdup(shell && shell[0] ? shell : "/bin/sh");
  if (!argv[0]) {
    free(argv);
    return NULL;
  }
#ifndef _WIN32
  argv[1] = strdup("-l");
  if (!argv[1]) {
    free(argv[0]);
    free(argv);
    return NULL;
  }
#endif
  return argv;
}

static void free_argv(char **argv) {
  if (!argv) return;
  for (size_t i = 0; argv[i]; i++) free(argv[i]);
  free(argv);
}

#ifndef _WIN32
static char **build_tmux_argv(const char *shell) {
  static const char *script =
      "PATH=\"/opt/homebrew/bin:/usr/local/bin:$PATH\"; export PATH; "
      "if command -v tmux >/dev/null 2>&1; then "
      "if tmux attach 2>/dev/null; then exit 0; fi; "
      "exec tmux new-session; "
      "fi; "
      "exec \"${SHELL:-/bin/sh}\" -l";
  char **argv = calloc(4, sizeof(char *));
  if (!argv) return NULL;
  argv[0] = strdup(shell && shell[0] ? shell : "/bin/sh");
  argv[1] = strdup("-lc");
  argv[2] = strdup(script);
  if (!argv[0] || !argv[1] || !argv[2]) {
    free(argv[0]);
    free(argv[1]);
    free(argv[2]);
    free(argv);
    return NULL;
  }
  return argv;
}
#endif

int termo_app_run(const TermoConfig *config, const char *const command_argv[],
                  char *err, size_t err_cap) {
  App app;
  memset(&app, 0, sizeof(app));
  app.config = *config;
  app.pixel_scale = 1.0f;
  app.hover_col = -1;
  app.hover_row = -1;

  int status = 1;
  bool sdl_inited = false;
  char **owned_argv = NULL;

  SDL_SetHint(SDL_HINT_RENDER_VSYNC, "1");
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    snprintf(err, err_cap, "SDL_Init: %s", SDL_GetError());
    goto cleanup;
  }
  sdl_inited = true;
  app.wake_type = SDL_RegisterEvents(1);
  if (!app.wake_type) app.wake_type = SDL_EVENT_USER;
  SDL_WindowFlags window_flags =
      SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#ifdef __APPLE__
  /* Open zoomed to the usable desktop (menu bar/dock visible), matching a
   * double-click on the title bar. */
  window_flags |= SDL_WINDOW_MAXIMIZED;
#endif
  app.window = SDL_CreateWindow(TERMO_NAME, 900, 600, window_flags);
  if (!app.window) {
    snprintf(err, err_cap, "SDL_CreateWindow: %s", SDL_GetError());
    goto cleanup;
  }
  app.sdl = SDL_CreateRenderer(app.window, NULL);
  if (!app.sdl) {
    snprintf(err, err_cap, "SDL_CreateRenderer: %s", SDL_GetError());
    goto cleanup;
  }
  SDL_SetRenderVSync(app.sdl, 1);
  SDL_SetWindowMinimumSize(app.window, 200, 100);
  SDL_StartTextInput(app.window);
  app.text_cursor = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_TEXT);
  app.pointer_cursor = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
  if (app.text_cursor) SDL_SetCursor(app.text_cursor);

  int ww = 0, wh = 0, pw = 0, ph = 0;
  SDL_GetWindowSize(app.window, &ww, &wh);
  SDL_GetWindowSizeInPixels(app.window, &pw, &ph);
  if (pw <= 0 || ph <= 0) {
    pw = 900;
    ph = 600;
  }
  float scale = (ww > 0) ? (float)pw / (float)ww : 1.0f;
  if (!(scale > 0.0f)) scale = 1.0f;
  app.pixel_scale = scale;

  if (!renderer_init(&app.renderer, app.window, app.sdl, &app.config, scale,
                     err, err_cap)) {
    goto cleanup;
  }

  int cw = renderer_cell_width(app.renderer);
  int ch = renderer_cell_height(app.renderer);
  int cols = pw / (cw > 0 ? cw : 1);
  int rows = ph / (ch > 0 ? ch : 1);
  if (cols < 1) cols = 1;
  if (rows < 1) rows = 1;
  if (cols > 1000) cols = 1000;
  if (rows > 1000) rows = 1000;
  app.cols = cols;
  app.rows = rows;
  app.cell_w = cw;
  app.cell_h = ch;

  TermCallbacks callbacks = {
      .userdata = &app,
      .write_pty = app_cb_write_pty,
      .title_changed = app_cb_title,
      .bell = app_cb_bell,
      .clipboard_write = app_cb_clipboard_write,
      .clipboard_read = app_cb_clipboard_read,
  };
  TermOptions topts = {
      .cols = (uint16_t)cols,
      .rows = (uint16_t)rows,
      .cell_width = (uint32_t)cw,
      .cell_height = (uint32_t)ch,
      .theme = app.config.theme,
      .option_as_alt = app.config.option_as_alt,
#ifdef __APPLE__
      .macos_text_nav = true,
#endif
      .scrollback_lines = app.config.scrollback_lines,
      .scrollback_bytes = app.config.scrollback_bytes,
      .terminfo_name = "xterm-256color",
      .callbacks = callbacks,
  };
  if (!term_init(&app.term, &topts, err, err_cap)) goto cleanup;

  const char *const *spawn_argv = command_argv;
  if (!spawn_argv) {
#ifdef _WIN32
    const char *shell =
        app.config.shell[0] ? app.config.shell : getenv("COMSPEC");
    if (!shell || !shell[0]) shell = "cmd.exe";
    owned_argv = build_shell_argv(&app.config, shell);
#else
    const char *shell = app.config.shell[0] ? app.config.shell : getenv("SHELL");
    if (!shell || !shell[0]) {
      struct passwd *user = getpwuid(getuid());
      shell = (user && user->pw_shell && user->pw_shell[0]) ? user->pw_shell
                                                            : "/bin/sh";
    }
    /* When launched from Finder the cwd is "/"; start in $HOME. */
    char cwd[2];
    if (getcwd(cwd, sizeof(cwd)) && cwd[0] == '/' && cwd[1] == '\0') {
      const char *home = getenv("HOME");
      if (!home || !home[0]) {
        struct passwd *user = getpwuid(getuid());
        home = user ? user->pw_dir : NULL;
      }
      if (home && home[0]) (void)chdir(home);
    }
    bool use_tmux = app.config.startup == TERMO_STARTUP_TMUX ||
                    (app.config.startup == TERMO_STARTUP_AUTO &&
#ifdef __APPLE__
                     true
#else
                     false
#endif
                    );
    owned_argv = use_tmux ? build_tmux_argv(shell)
                          : build_shell_argv(&app.config, shell);
#endif
    if (!owned_argv) {
      snprintf(err, err_cap, "out of memory");
      goto cleanup;
    }
    spawn_argv = (const char *const *)owned_argv;
  }

  app.pty = termo_pty_spawn(spawn_argv, "xterm-256color", cols, rows, err,
                            err_cap);
  if (!app.pty) goto cleanup;
  free_argv(owned_argv);
  owned_argv = NULL;

  app.queue_lock = SDL_CreateMutex();
  if (!app.queue_lock) {
    snprintf(err, err_cap, "SDL_CreateMutex: %s", SDL_GetError());
    goto cleanup;
  }
  SDL_SetAtomicInt(&app.pty_eof, 0);
  SDL_SetAtomicInt(&app.pty_error, 0);
  app.reader = SDL_CreateThread(reader_thread, "pty-reader", &app);
  if (!app.reader) {
    snprintf(err, err_cap, "SDL_CreateThread: %s", SDL_GetError());
    goto cleanup;
  }

  app.running = true;
  app.redraw = true;

  /* Process events queued while the window and PTY were created as part of
   * the first iteration so startup does not schedule a redundant second
   * frame, while still draining PTY output and EOF that already arrived. */
  bool first_iteration = true;
  while (!app.quit) {
    SDL_Event ev;
    if (first_iteration) {
      first_iteration = false;
    } else {
      if (!SDL_WaitEvent(&ev)) {
        fprintf(stderr, "%s: SDL_WaitEvent: %s\n", TERMO_NAME, SDL_GetError());
        goto cleanup;
      }
      app_handle_event(&app, &ev);
    }
    while (SDL_PollEvent(&ev)) app_handle_event(&app, &ev);
    app_drain_pty(&app);
    app_present(&app);
    if (SDL_GetAtomicInt(&app.pty_error)) {
      fprintf(stderr, "%s: PTY I/O error\n", TERMO_NAME);
      goto cleanup;
    }
    if (SDL_GetAtomicInt(&app.pty_eof)) {
      app_drain_pty(&app);
      if (term_is_render_held(app.term))
        term_resize(app.term, (uint16_t)app.cols, (uint16_t)app.rows,
                    (uint32_t)app.cell_w, (uint32_t)app.cell_h);
      app.redraw = true;
      app_present(&app);
      app.quit = true;
    }
  }
  status = 0;

cleanup:
  app.running = false;
  if (app.pty) termo_pty_wake(app.pty);
  if (app.reader) {
    SDL_WaitThread(app.reader, NULL);
    app.reader = NULL;
  }
  if (app.pty) {
    termo_pty_free(app.pty);
    app.pty = NULL;
  }
  if (app.queue_lock) {
    SDL_DestroyMutex(app.queue_lock);
    app.queue_lock = NULL;
  }
  while (app.head) {
    PtyChunk *next = app.head->next;
    free(app.head);
    app.head = next;
  }
  if (app.text_cursor) SDL_DestroyCursor(app.text_cursor);
  if (app.pointer_cursor) SDL_DestroyCursor(app.pointer_cursor);
  if (app.window) SDL_StopTextInput(app.window);
  renderer_free(app.renderer);
  term_free(app.term);
  if (app.sdl) SDL_DestroyRenderer(app.sdl);
  if (app.window) SDL_DestroyWindow(app.window);
  if (sdl_inited) SDL_Quit();
  free_argv(owned_argv);
  return status;
}
