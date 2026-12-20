# Architecture

Termo is deliberately small: one executable, a static core library, and two
SDK boundaries (libghostty-vt for terminal semantics, SDL3 for window/input).
The VT engine does not depend on SDL3, the renderer does not parse VT
sequences, and the platform layer does not know about rendering.

## Modules

| File | Responsibility |
| --- | --- |
| `src/main.c` | CLI parsing, config loading, shell/command selection. |
| `src/app.c` | SDL window/renderer lifecycle, event loop, input mapping, selection gestures, clipboard integration, PTY reader thread and wake queue, resize propagation. |
| `src/config.c/.h` | Defaults and strict `key = value` config parser. |
| `src/term.c/.h` | libghostty-vt lifecycle: terminal options/callbacks, render state updates, key/mouse/focus encoders, selection, formatter text extraction, paste, scrolling, theme colors. No SDL dependency. |
| `src/renderer.c/.h` | SDL3 renderer: text glyph atlas/cache (`stb_truetype`), lazy color-emoji atlas (FreeType), dirty-row drawing to a retained screen texture, cursor, selection, attributes, present. Consumes only `GhosttyRenderState`. |
| `src/font.c/.h` | Portable JetBrains-only font discovery/loading, metrics, glyph rasterization, lazy system color-emoji face via FreeType. |
| `src/platform.h` | Small PTY/process interface shared by POSIX and Windows. |
| `src/platform_posix.c` | POSIX PTY creation (`posix_openpt`), `fork`/`execvp`, nonblocking I/O, cancel pipe, `TIOCSWINSZ`, `SIGWINCH` via kernel, lifecycle. |
| `src/platform_win32.c` | ConPTY process creation, overlapped pipe reads with wake/timeout, resize, termination. Unverified; see `PLATFORM.md`. |
| `third_party/stb/stb_truetype.h` | Vendored public-domain TrueType rasterizer. |

## Data flow

```
SDL events ──► app.c input mapping ──► term.c (libghostty-vt encoders) ──► platform write ──► PTY
                                                                                ▲
PTY reader thread ──► mutex-guarded chunk queue ──► SDL user event              │
                                                         │                      │
                                                         ▼                      │
                                              term_write() VT parser            │
                                                         │                      │
                                libghostty callbacks: write_pty / title / clipboard / bell / render hold
                                                         │
                                                         ▼
                                       render_state_update() ──► dirty rows/global
                                                         │
                                                         ▼
                                      renderer_draw() ──► retained target texture ──► present
```

### Event loop and idle behavior

The main thread blocks in `SDL_WaitEvent()`. Nothing polls or wakes on a timer;
when the terminal is idle no frames are rendered and no PTY reads happen on the
main thread. A PTY reader thread blocks in `termo_pty_read()` and pushes one
chunk of at most 16 KiB plus an SDL user event into the main thread. The main
thread drains all queued chunks, feeds them to `ghostty_terminal_vt_write()`,
and renders once per event batch. This coalesces output bursts into fewer
frames and avoids per-chunk redraws. Events queued while the window, terminal
and PTY were being created are folded into the first event-loop iteration
before the initial present (while still draining any output/EOF that already
arrived), avoiding a redundant blank second frame on fast commands.

The POSIX reader blocks in `poll()` on both the PTY master and a self-pipe;
`termo_pty_wake()` writes to the self-pipe to cancel the reader during
shutdown. The Windows layer uses an overlapped named pipe and waits on both a
completion event and a wake event. Child exit manifests as PTY EOF; the app
drains remaining output, presents a final frame, and exits. Closing the window
wakes and joins the reader, then terminates and reaps the child process group.

### VT integration (`term.c`)

`Term` owns one `GhosttyTerminal`, one `GhosttyRenderState`, reusable row
iterator/cells handles, and reusable key/mouse event and encoder handles.
All terminal mutation happens on the main thread; callbacks run synchronously
inside `ghostty_terminal_vt_write()`.

Configured terminal options include:

- `TERM=xterm-256color`, `COLORTERM=truecolor`, `TERM_PROGRAM=termo`, and
  `TERMINFO_NAME=xterm-256color` for `XTGETTCAP TN` reports.
- Theme foreground/background/cursor colors and an ANSI 0–15 palette; the
  remaining 240 palette entries come from
  `ghostty_color_palette_default()`.
- Scrollback limits (`SCROLLBACK_MAX_BYTES`, `SCROLLBACK_MAX_LINES`).
- Default cursor block, blinking disabled (no idle timer).
- Callbacks for `write_pty` (all VT query replies), title changes, bell,
  clipboard write/read (OSC 52 and Kitty clipboard protocol), size reports,
  color-scheme reports (`dark`/`light`), and synchronized-output render holds
  (mode 2026).

`term_update_render()` calls `ghostty_render_state_update()` and returns the
dirty state. While mode 2026 holds rendering, updates are deferred; resize and
terminal reset release the hold. `term_render_clean()` is called only after a
frame is successfully presented.

Key input is mapped from SDL scancodes to logical `GhosttyKey` values and
encoded by libghostty-vt, which owns legacy, application-cursor/keypad,
`modifyOtherKeys`, and Kitty keyboard protocol behavior. The encoder options
are re-read from terminal state before every key/mouse event. Printable text
(including IME commits) arrives through `SDL_EVENT_TEXT_INPUT` and is written
as UTF-8. Mouse button/motion/wheel events are encoded by
`ghostty_mouse_encoder_*` when the application enabled mouse reporting;
otherwise they drive local selection/scrolling.

Selection is stored in the terminal as libghostty-vt grid references
(`GHOSTTY_TERMINAL_OPT_SELECTION`) from viewport points, so the render state
itself reports selected cells/row ranges. Copy uses a `GhosttyFormatter` with
`FORMAT_PLAIN`, selection, unwrap, and trim; the resulting buffer is freed with
`ghostty_free()`. Releasing the mouse after a drag copies the selection to the
clipboard automatically.

Links are resolved by `term_link_at()`: first an OSC 8 URI via
`ghostty_grid_ref_hyperlink_uri()`, then a plain http(s)/www URL scan of the
row using grid-ref graphemes. `Cmd+click` (macOS) or `Ctrl+click` opens the URL
with `SDL_OpenURL()`; the mouse cursor switches to a hand over clickable links.

Startup modes: passing a command (`--`/`-e`) always runs that command directly
(script/default-terminal use). With no command, `startup = auto` on macOS runs
a login shell that executes `tmux attach` and falls back to `tmux new-session`
if no session exists; `startup = shell` forces the login shell and
`startup = tmux` forces tmux on all platforms.

### Rendering (`renderer.c`)

The renderer is event-driven and does not parse escape sequences. It reads
colors, cursor state, row selection ranges, cells, styles, and graphemes from
`GhosttyRenderState`.

- **Retained screen target:** rows are drawn into an offscreen
  `SDL_TEXTUREACCESS_TARGET` texture sized to the window. A frame copies that
  texture to the window backbuffer and presents once. On partial updates only
  dirty rows (and the old/new cursor rows) are redrawn; on full invalidation
  (resize, theme/font change, full dirty state) the texture is cleared and
  redrawn, skipping redundant per-row background fills. The window copy is
  opaque, so the window backbuffer is not cleared separately before it.
- **Color emoji:** a separate lazily allocated premultiplied RGBA atlas/cache
  stores simple color emoji rasterized by FreeType from the system emoji font
  at the cell height. Failed color-glyph lookups are cached as misses so text
  symbols in emoji ranges do not retry FreeType every frame. The renderer
  checks the cell's wide property and draws emoji across 1–2 cells, centered
  vertically.
- **Glyph atlas/cache:** an `RGBA32` 1024×1024 alpha-coverage atlas texture is
  allocated lazily on the first non-blank glyph. A fixed open-addressing hash cache (4096 entries)
  keys glyphs by `(codepoint, font style)`. New glyphs are rasterized with
  `stb_truetype` into a reusable scratch buffer and uploaded as a sub-rectangle.
  If the atlas fills, the cache and shelf allocator reset rather than growing
  memory indefinitely. Per-cell lookup does no allocation.
- **Cell data reuse:** row iterator and row-cells handles are created once and
  reused. Base graphemes use a 32-codepoint stack buffer; only a rarer longer
  grapheme falls back to a temporary heap buffer. Opaque rectangle fills use
  SDL's no-blend fast path (with the draw blend/color states cached) while
  translucent fills use blending; this is important for tmux status bars,
  pane borders, popups and colored TUI backgrounds in the software renderer.
- **Attributes:** bold/italic select the loaded face; faint blends toward the
  cell background; inverse swaps colors; invisible suppresses glyphs; single,
  double, curly/dotted/dashed underlines are drawn as line variants;
  strikethrough and overline are drawn. Explicit cell backgrounds are filled
  only where needed. Selection uses the row range and a theme selection color.
- **Cursor:** block cursor is integrated into the cell draw so text is drawn
  in the background color; bar, underline, and hollow-block cursors are drawn
  on top. Moving the cursor marks both the previous and current rows dirty.
  Blinking mode is intentionally drawn solid.
- **Blank and missing glyphs:** whitespace, variation selectors, and zero-width
  characters are cached as empty glyphs and draw nothing (a space is never a
  missing glyph). Real missing glyphs try U+FFFD and otherwise draw a thin
  frame so missing characters are visible instead of silently dropped.
  Combining marks in a grapheme cluster are positioned relative to the pen
  after the base cell so decomposed accents (`e` + U+0301) stay inside their
  cell instead of drifting into the previous one.

Only JetBrains Mono fonts are accepted. Font discovery searches common font
directories for the configured JetBrains family and JetBrains Mono/NL/Nerd Font
variants, validates the font family name from the font name table (including
explicit `font_path`), and fails with an error if no JetBrains font is found.
Before handing data to `stb_truetype`, `font.c` structurally validates the SFNT
or TTC directory and the tables it reads on initialization, so malformed or
truncated font files are rejected instead of causing out-of-bounds reads. Only
the regular face is read at startup; bold/italic/bold-italic siblings are
loaded and validated lazily on first use, falling back to the regular face
when missing or malformed.
Fonts are reloaded only when the display pixel scale changes (for example,
moving between Retina and non-Retina displays); changing scale clears the
atlas and forces a full redraw.

### Platform layer

`platform.h` exposes only PTY/process operations: spawn, blocking/timeout
read, wake, write, resize, wait, terminate, free. It takes a UTF-8 argv array
and `TERM` string and returns bytes; it has no SDL or rendering types. POSIX
sets up a new session and controlling terminal, closes inherited descriptors,
resets child signal handlers, sets `TERM`/`COLORTERM`/`TERM_PROGRAM*`, and
executes the command. Windows uses `CreatePseudoConsole` and a process created
with `PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE`.

### Ownership and errors

- Every `*_new`/`*_create` has a matching free in cleanup paths.
- libghostty-vt allocated buffers (formatter output) are freed with
  `ghostty_free()` and the same allocator; all other allocations use the C
  runtime.
- `term_init`, `renderer_init`, `font_load`, `config_load`, and `pty_spawn`
  take explicit error buffers and report failure rather than partially
  initializing.
- Config errors (unknown keys, invalid values) are fatal with file line
  context; a missing config file is treated as defaults.
- I/O errors and allocation failures are checked; failure to render a frame
  leaves dirty state intact so the next event retries.

## Testing

CTest targets are described in the README. Unit tests link only `termo_core`
(no SDL) for VT/PTY/font/config; `render` uses SDL's dummy software renderer
and reads back pixels; `compat` and `tmux` run real tmux and Neovim processes
through the same terminal core (sessions/windows, splits/resize/mouse, popups
and bindings, nested tmux, multiple Neovim instances, detach/reattach);
`app_smoke` and `cli` run the real executable under SDL's dummy driver.
Optional `termo_bench` and `termo_tmux_bench` targets provide reproducible
performance workloads (`-DTERMO_BUILD_BENCHMARKS=ON`). The complete suite
includes real tmux/Neovim integration and takes roughly 20 seconds on the
validated machine.
