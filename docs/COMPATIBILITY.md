# Terminal compatibility

## Terminal configuration

Termo launches children with:

- `TERM=xterm-256color`
- `COLORTERM=truecolor`
- `TERM_PROGRAM=termo`
- `TERM_PROGRAM_VERSION=0.1.0`

`GHOSTTY_TERMINAL_OPT_TERMINFO_NAME` is also set to `xterm-256color` so
`XTGETTCAP TN` answers consistently. `xterm-256color` is a widely deployed
terminfo entry covering 256-color SGR, alternate screen, scroll regions, cursor
addressing, keypad/application keys, mouse reporting, and bracketed paste.
Truecolor is advertised through `COLORTERM=truecolor` (matching standard
practice). We do not advertise kitty graphics, ligatures, sixel, or other
capabilities the application does not render; the Kitty
keyboard protocol and clipboard protocols are negotiated by escape sequences
and handled by libghostty-vt when applications request them.

## Supported capabilities

| Area | Status | Notes |
| --- | --- | --- |
| CSI, SGR, 16/256/24-bit colors | Supported | libghostty-vt parses; renderer draws resolved cell colors and palette. |
| Bold, italic, faint, inverse, invisible | Supported | Bold/italic faces selected when available; faint blends toward background. |
| Underline, double underline, curly/dotted/dashed | Supported (approximate style) | Curly/dotted/dashed render as a straight underline line; underline color supported. |
| Strikethrough, overline | Supported | Drawn by renderer. |
| Cursor positioning, visibility, shapes | Supported | DEC modes and DECSCUSR via libghostty-vt; block/bar/underline/hollow drawn. Blink is drawn solid (no idle timer). |
| Alternate screen | Supported | Modes 47/1047/1049 with libghostty-vt state restoration. |
| Scroll regions, DEC private modes, margins | Supported | Handled by libghostty-vt; covered by VT tests and tmux/Neovim runs. |
| UTF-8, wide characters, combining marks | Supported | libghostty-vt grapheme cells; renderer draws base + extra combining codepoints in the same cell. No full OpenType shaping/ligatures. |
| 256-color palette + truecolor | Supported | SGR verified by unit test and renderer pixel test; OSC palette operations handled by libghostty-vt. |
| Mouse reporting | Supported | Modes 9/1000/1002/1003 and X10/UTF8/SGR/URXVT/SGR-pixels formats run through libghostty-vt's mouse encoder; wheel, press, release, motion. `Shift` bypasses reporting for local selection. |
| Bracketed paste | Supported | Mode 2004 via `ghostty_terminal_paste()`; unsafe paste confirmation dialog. |
| Kitty paste events | Supported | Mode 5522 when clipboard read callback enabled; handled by libghostty-vt paste API. |
| Focus reporting | Supported | Mode 1004; tested with `CSI I`/`CSI O`. |
| Keyboard protocols | Supported | Application cursor/keypad modes, backarrow, `modifyOtherKeys`, Kitty keyboard protocol flags, win32 mode hooks via libghostty-vt key encoder. Plain printable text uses SDL text input/IME. |
| OSC title (0/2), PWD (7) | Supported | Title updates window title; PWD state available in terminal. |
| Bell | Supported | Window flash (no audio). |
| OSC 52 clipboard read/write | Supported | Read/write via SDL clipboard with MIME normalization by libghostty-vt. No permission prompt (see limitations). |
| OSC 8 hyperlinks + plain URLs | Supported | `Cmd+click` (macOS) or `Ctrl+click` opens OSC 8 URIs and plain http(s)/www URLs via `SDL_OpenURL`; hover shows a hand cursor. Plain URLs trim trailing punctuation. |
| Synchronized output (mode 2026) | Supported | Render hold defers render-state updates/frames until released; resize/reset releases hold. |
| Scrollback | Supported | Bounded by configurable line/byte limits; viewport scrolling via wheel, Shift+PageUp/PageDown. |
| Selection, copy, paste | Supported | Terminal grid-ref selection, selection rendering, auto-copy to clipboard on release, plain-text formatter copy, bracketed/unsafe-checked paste. |
| Resizing | Supported | Recomputes grid from font metrics, propagates `TIOCSWINSZ`/`ResizePseudoConsole`, resizes terminal with pixel cell dimensions, redraws. |
| Device/colour/size queries | Supported | VT replies written through `write_pty`; DA uses library defaults; color scheme reports dark/light; XTWINOPS size and in-band size reports use current cell geometry. |
| Scrollback compression/snapshots/search | Available in lib, not exposed | No UI/commands; not required for primary workflow compatibility. |
| Kitty graphics / images | Parsed/stored by lib, not drawn | Renderer does not draw image placements. |
| Simple color emoji | Supported | Single-codepoint emoji (+ variation selector) rendered lazily with FreeType from the system emoji font, wide-cell aware, in a separate premultiplied RGBA atlas. |
| Complex emoji shaping (ZWJ, flags, skin tones, keycaps) | Not supported | Needs HarfBuzz/complex grapheme shaping; currently renders the base glyph only or falls back to JetBrains glyphs. |
| Ligatures, complex script shaping, non-JetBrains text fonts | Not supported | JetBrains Mono/Nerd Font variants only for text (Bold/Italic siblings); no HarfBuzz shaping or fallback families. System emoji font is the only fallback. Missing glyphs show U+FFFD or a frame glyph. |

## Compatibility validation

Automated on macOS arm64 (2026-12-20):

- `tmux 3.8a`: start a session in a real PTY, run shell commands, create and
  rename multiple windows, switch windows, create a second session and switch
  sessions, detach and reattach, create horizontal/vertical/nested splits,
  run different applications simultaneously, change layouts, resize panes
  repeatedly, navigate panes with `prefix` + arrow, close/recreate panes, and
  click a pane with mouse reporting. The integration test also verifies
  extended keys through tmux (`extended-keys on`, `extended-keys-format
  csi-u`: pane apps receive `CSI 13;2u` / `CSI 13;5u` for Shift/Ctrl+Enter)
  and the `$TERM=tmux-256color` / `COLORTERM=truecolor` pane environment.
- Popup workload from the user's tmux configuration (inspected without
  modification): rounded 90%×60% `display-popup -E -b rounded -T agents`
  bound to `C-Space`/`A` and the actual `~/bin/sessions-ls` / `~/bin/tabs-ls`
  commands were exercised in an isolated tmux server; automated tests use
  deterministic representative popup scripts. Verified popup input routing,
  autoclose (`-E`), titles/borders/rounded corners, fixed centered geometry,
  repeated open/close without stale content, restoration of underlying text
  and cursor, resizing while open and reopening at the new geometry, nested
  tmux inside a popup, interactive shell popup, Neovim inside a popup,
  `display-menu`, `command-prompt`, and `choose-tree`.
- `Neovim 0.13.0` inside tmux: multiple instances in different windows,
  large Unicode-heavy buffers, line numbers, scroll/jumps, splits, buffer
  switching, insert/undo, insert-mode completion menu, floating windows,
  resize while active, and detach/reattach with Neovim running. Existing
  editing/save/quit coverage remains.
- The inspected tmux config advertises
  `xterm*:clipboard:ccolour:cstyle:focus:title:extkeys`; termo implements
  those outputs/inputs. tmux uses modifyOtherKeys mode 2 on the outer client
  and maps extended keys to csi-u for panes. The config does not enable
  `sync` in terminal-features, so tmux does not use mode 2026 synchronized
  updates with this configuration (termo's own mode 2026 support is unit
  tested); `focus-events` is left off by default in tmux.
- VT tests cover fragmented sequences, SGR/truecolor, wide/combining
  characters, alternate screen, cursor, resize, scrollback, key encoding
  (legacy + Kitty), modifyOtherKeys, mouse encoding/formats, focus,
  bracketed/unsafe paste, title, bell, cursor/size/color-scheme queries,
  OSC 52 clipboard write/read, synchronized output, and selection copy.
- Config/font/PTY/CLI tests cover malformed/truncated/missing inputs, timeout
  and wake cancellation, large I/O bursts, resize clamping, startup failure
  cleanup, and lifecycle cycles.
- Renderer test verifies actual rendered pixels for background, text,
  truecolor, blank spaces, emoji, combining marks, cursor shapes, partial
  updates, selection/underline colors, resize, scale reload and atlas stress
  (both SDL dummy software renderer in CTest and real macOS display driver
  when `TERMO_TEST_REAL_DISPLAY=1`).
- Actual executable smoke/CLI tests launch shell commands to completion under
  SDL's dummy driver, and the Release binary was also launched against the real
  macOS display.

The tmux/Neovim validation drives the real processes through the same
`Term`/libghostty-vt encoders and PTY platform layer used by the app, not by
synthetic terminal output. SDL hardware keyboard event delivery itself was not
injected by an automated harness; it is covered by the input mapping code,
tmux key-path tests, and manual interactive use. The user's tmux plugin set
(tpm/continuum/resurrect/mateinate/yank) was not automatically driven because
it has external side effects or optional dependencies; plugins do not change
the terminal capability protocol tested here. LSP activity was not validated
(no LSP server configured in this environment). Not validated: fish/htop/
vttest (not installed), Linux runtime, Windows runtime.

## Known limitations

- OSC 52 clipboard read/write (and Kitty clipboard access) happens without a
  user permission prompt; scripts running in the terminal can read the system
  clipboard when they request it. This is a policy limitation to address before
  treating the app as hardened against hostile local programs.
- Complex emoji sequences (ZWJ families, flags, skin-tone modifiers, keycaps)
  are not shaped; only simple color emoji supported by a single FreeType glyph
  render correctly.
- Kitty graphics placements are not rendered; image protocols are not
  advertised.
- No ligatures, full complex-script shaping, or non-JetBrains text fonts;
  missing glyphs become U+FFFD or a frame glyph. Blank/space codepoints render
  as empty glyphs, not replacement characters.
- Cursor blinking is not animated; cursor is drawn solid to keep idle CPU at
  zero. Blink mode state is still tracked by the terminal.
- Single window, single terminal; no tabs, splits, fullscreen shortcut, search,
  or runtime config reload. Split panes are available via tmux.
- No font zoom keybindings; change `font_size` in config or `--font-size`.
- Wide-character underline coverage and combining-mark placement rely on
  single-cell monospace rasterization; complex grapheme positioning is
  approximate.
- C1 controls/8-bit input sequences and some terminal edge cases depend on
  libghostty-vt behavior; the renderer does not render every attribute lib
  parses (e.g. protected cells, underline curly geometry).
- Unknown/unsupported config keys fail startup; supported behavior is
  intentionally not silently ignored.
