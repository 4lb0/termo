<p align="center">
  <img src="assets/logo.svg" alt="termo logo" width="180">
</p>

# termo

[![License](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

A small, event-driven terminal emulator written in C11. It uses
[libghostty-vt](https://lib.ghostty.org/vt/) for VT parsing and terminal state,
SDL3 for windowing and rendering, and a vendored copy of
[stb_truetype](https://github.com/nothings/stb) for glyph rasterization.

The design goals, in order: correct terminal behavior, low memory use, near-zero
idle CPU, fast startup, minimal dependencies, and a small maintainable codebase.

![termo screenshot](assets/screenshot.png)

## Table of contents

- [Status](#status)
- [Dependencies](#dependencies)
- [Quick start](#quick-start)
- [CLI options](#cli-options)
- [Configuration](#configuration)
- [Keys and mouse](#keys-and-mouse)
- [Documentation](#documentation)
- [Testing](#testing)
- [Known limitations](#known-limitations)
- [License](#license)

## Status

macOS (arm64) is the validated development platform: build, automated tests,
real SDL3 window rendering, tmux panes/resize/navigation, and Neovim editing
inside tmux are exercised. The POSIX PTY layer is shared with Linux, and a
Windows ConPTY implementation is included, but neither Linux nor Windows could
be compiled or executed in the current environment. See
[docs/PLATFORM.md](docs/PLATFORM.md) for the exact compatibility matrix.

## Dependencies

| Dependency | Version | Purpose |
| --- | --- | --- |
| C compiler | C11 | C11 compiler (`clang` or `gcc`, MSVC on Windows) |
| CMake | 3.21+ | Build system and CTest |
| SDL3 | 3.2+ (validated 3.4.22) | Window, input, clipboard, SDL renderer |
| libghostty-vt | 1.1.0 | VT parser, terminal state, render state, key/mouse encoders, selection, formatter |
| stb_truetype | v1.28 (vendored) | Font loading and monochrome glyph rasterization |
| FreeType | 2.15 (validated 2.15.0) | Lazily loaded system color-emoji rasterization |
| Zig | 0.17.x (only to build libghostty-vt from source) | Builds libghostty-vt |

No Qt/GTK/Electron/WebView, no font shaper library, and no background service.
Linux additionally links `libm` and `libutil` when available. macOS bundles
FreeType and its non-system libraries (libpng/brotli) inside the app.

### Installing dependencies

macOS:

```sh
brew install cmake ninja sdl3 freetype zig
brew install --cask font-jetbrains-mono-nerd-font
curl -LO https://release.files.ghostty.org/libghostty-vt/1.1.0/libghostty-vt-1.1.0.tar.gz
tar -xzf libghostty-vt-1.1.0.tar.gz
cd libghostty-vt-1.1.0
zig build -Doptimize=ReleaseFast --prefix "$HOME/.local"
```

Linux: install CMake, a C compiler, SDL3 and FreeType development packages, a
system color emoji font (Noto Color Emoji for simple emojis), and a JetBrains
Mono Nerd Font (for example from
[nerdfonts.com](https://www.nerdfonts.com/font-downloads) or your package
manager), then build libghostty-vt the same way with Zig 0.17. CMake
automatically adds `$HOME/.local` to `CMAKE_PREFIX_PATH` when it exists;
otherwise pass `-DCMAKE_PREFIX_PATH=/path/to/prefix`.

Windows: use MSVC (or a MinGW toolchain), install SDL3, FreeType,
libghostty-vt 1.1.0, Segoe UI Emoji (system), and JetBrainsMono Nerd Font Mono,
then pass the CMake install prefixes via `-DCMAKE_PREFIX_PATH`. The Windows
layer is currently unverified; see [docs/PLATFORM.md](docs/PLATFORM.md).

## Quick start

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

macOS builds a standalone `termo.app` bundle with its icon from
`assets/AppIcon.icns` (source: `assets/logo.svg`) and bundled SDL3 /
libghostty-vt / FreeType dylibs in `Contents/Frameworks`, ad-hoc signed so it
can be moved to `Applications` or another Mac. On macOS the window opens
maximized to the usable desktop (menu bar and dock visible), like zooming by
double-clicking the title bar:

```sh
open build/termo.app          # or double-click build/termo.app in Finder
# install into /Applications (or another prefix):
cmake --install build --prefix /Applications
# or simply drag/copy:
ditto build/termo.app /Applications/termo.app
# command-line executable inside the bundle:
./build/termo.app/Contents/MacOS/termo
```

Expected result: a terminal window running your login shell (or tmux,
depending on `startup`). Check the installed version:

```sh
./build/termo.app/Contents/MacOS/termo --version
```

```text
termo 0.1.0
```

Linux/Windows builds produce `build/termo`.

Run a specific command instead of a login shell:

```sh
# macOS
./build/termo.app/Contents/MacOS/termo -- /bin/sh -c "printf 'hello\n'"
./build/termo.app/Contents/MacOS/termo -- tmux
# Linux/Windows
./build/termo -- /bin/sh -c "printf 'hello\n'"
```

### CLI options

```text
--config PATH       Config file (default: $XDG_CONFIG_HOME/termo/config or ~/.config/termo/config)
--theme THEME       dark or light
--font-family NAME  Monospace font family
--font-path PATH    Explicit regular font file
--font-size N       Font size in points
--shell PATH        Shell to launch (default: $SHELL; COMSPEC on Windows)
--startup MODE      auto, shell or tmux
-e, --              Run the following command instead of a shell
-h, --help          Show help
--version           Show version
```

## Configuration

The config file is a small `key = value` file (comments start with `#`).
Unknown keys and malformed values are errors. Missing file is fine. Its
default path is `$XDG_CONFIG_HOME/termo/config` when `XDG_CONFIG_HOME` is set,
otherwise `~/.config/termo/config` (`%USERPROFILE%\.config\termo\config` on
Windows). `TERMO_EMOJI_FONT` overrides the color-emoji font file path.

```ini
font_family = JetBrainsMono Nerd Font Mono
font_size = 15
theme = dark              # dark (Dracula palette) | light
# font_path = /path/to/JetBrainsMonoNerdFontMono-Regular.ttf
scrollback_lines = 10000  # 0 = unlimited
scrollback_bytes = 10485760 # 0 = disable scrollback
# shell = /bin/zsh
option_as_alt = false     # macOS: false | true | left | right
startup = auto            # auto | shell | tmux
```

`startup = auto` (default) runs `tmux attach` and falls back to
`tmux new-session` when the app is opened without a command on macOS; elsewhere
it starts the login shell. `startup = shell` always starts the login shell,
`startup = tmux` always uses tmux. Whenever a command is passed (`termo --
script.sh ...`, `termo -e ...`) it is executed directly and startup mode is
ignored, so termo can be used as a default terminal for scripts/commands.

Termo is intentionally **JetBrains Mono only**. Font discovery searches common
macOS/Linux/Windows font directories for the configured JetBrains family
(`JetBrainsMono Nerd Font Mono` by default) and JetBrains Mono/NL/Nerd Font
variants; it never falls back to Menlo, DejaVu, Liberation, Consolas, or other
families. If no JetBrains Mono font is installed, startup fails with a clear
error. `font_path` must point to a JetBrains Mono font file (verified from the
font name table). Bold, italic, and bold-italic sibling files are loaded
lazily on first use when found; otherwise the regular face is reused.

Spaces and other blank Unicode codepoints are rendered as empty glyphs and
never as replacement characters. Simple color emoji are rasterized lazily from
the system emoji font (Apple Color Emoji / Noto Color Emoji / Segoe UI Emoji);
Text remains JetBrains Mono. Complex emoji sequences are not shaped yet.

## Keys and mouse

- Printable text and IME text use SDL text input; special and modified keys are
  encoded by libghostty-vt, including application cursor/keypad modes, Kitty
  keyboard protocol, and xterm `modifyOtherKeys`.
- macOS: `Cmd+C` copy, `Cmd+V` paste, `Cmd+Q`/`Cmd+W` quit.
  `Option+Left/Right` moves by word (`Esc b`/`Esc f`) and
  `Control+Left/Right` moves to the start/end of the line (`Ctrl+A`/`Ctrl+E`),
  matching Terminal.app. Linux/Windows: `Ctrl+Shift+C` copy,
  `Ctrl+Shift+V` (and `Shift+Insert`) paste.
- `Shift+PageUp` / `Shift+PageDown` scroll half a page. The mouse wheel scrolls
  three lines (respecting the OS natural-scroll setting), or is reported to
  applications when mouse reporting is active.
- Drag with the left button to select. `Shift+drag` selects even while an
  application has mouse reporting enabled. Selection text is extracted with
  libghostty-vt's formatter and **copied to the clipboard automatically on
  release**. Paste uses bracketed paste and Kitty paste events when enabled;
  unsafe clipboard content (line breaks outside bracketed paste or embedded
  control sequences) asks for confirmation.
- Clickable links: `Cmd+click` on macOS or `Ctrl+click` on Linux/Windows opens
  OSC 8 hyperlinks and plain `http://`, `https://`, and `www.` URLs under the
  cursor. The pointer becomes a hand over clickable links.
- Focus in/out is reported only when the application enabled mode 1004.

## Documentation

- [Architecture](docs/ARCHITECTURE.md)
- [Terminal capabilities and compatibility](docs/COMPATIBILITY.md)
- [Platform matrix and unverified areas](docs/PLATFORM.md)
- [Performance measurements and method](docs/PERFORMANCE.md)

## Testing

`ctest --test-dir build --output-on-failure` runs:

- `config`: defaults, parsing/validation, comments and quoting, config file
  loading, missing/malformed files with line context, and path resolution.
- `vt`: fragmented byte/UTF-8/SGR writes, SGR/truecolor, wide and combining
  Unicode, cursor, alternate screen, resize, scrollback/viewport, legacy/Kitty
  key encoding, modifyOtherKeys, mouse encoding/formats, focus reporting,
  bracketed/unsafe paste, title/bell, cursor/size/color-scheme queries, OSC 52
  clipboard write/read, synchronized output render holds (including release by
  resize/reset), selection extraction (multi-line, reversed, clamped, wide),
  OSC 8/plain URL link detection, light theme reporting, no-callback terminals,
  and bounded scrollback on large output.
- `pty`: PTY spawn validation, environment and UTF-8 locale propagation, window
  size propagation and clamping, small and large I/O bursts, read timeouts and
  wake cancellation, exec failure/exit status, EOF handling, and repeated
  spawn/free cleanup.
- `font`: JetBrains-only discovery/validation, style fallback, Nerd Font prompt
  glyphs (branch and powerline arrow when present), metrics, empty-space
  rasterization, color emoji rasterization at multiple sizes, rejection of
  non-JetBrains fonts, and safe rejection of malformed/truncated font files.
- `render`: headless SDL software renderer pixel checks (background, text,
  truecolor, four spaces rendering as blank cells, color emoji, decomposed
  accents, partial-row updates, selection/underline colors, cursor shapes,
  cursor-only movement), window resize, display-scale font reload, failed
  reload/init cleanup, glyph/emoji atlas cache reset under stress, and readback.
  Set `TERMO_TEST_REAL_DISPLAY=1` to run it on the real macOS display driver.
- `compat`: real `tmux` session with panes, resize propagation, prefix+arrow
  pane navigation, and editing/saving a file with `nvim` inside tmux. Skips
  with exit code 77 when `tmux` or `nvim` is unavailable.
- `tmux`: real tmux 3.8a workload coverage for sessions/windows, detach and
  reattach, nested splits, layouts, repeated resize and mouse pane selection,
  rounded/fixed/percentage popups and bindings, popup input routing and
  underlying-screen/cursor restoration, nested tmux and Neovim popups,
  display-menu/command-prompt/choose-tree, extended-key csi-u encoding, and
  multiple Neovim instances with scrolling, completion, floating windows,
  editing and resize. Skips when `tmux` is unavailable; Neovim subtests run
  when `nvim` is available.
- `app_smoke`: launches the actual `termo` executable under SDL's dummy video
  driver and runs a shell command to completion.
- `cli`: exercises `--help`, `--version`, invalid/missing CLI options,
  config-file failures, CLI overrides, missing/empty config files, and startup
  failure cleanup through the real executable under the dummy video driver.

The optional `termo_bench` and `termo_tmux_bench` targets
(`-DTERMO_BUILD_BENCHMARKS=ON`) run the in-process rendering/VT-parse and
real-world tmux latency/frame/CPU workloads used in
[docs/PERFORMANCE.md](docs/PERFORMANCE.md).

## Known limitations

See [docs/COMPATIBILITY.md](docs/COMPATIBILITY.md) for the full list. The main
ones: simple color emoji work, but complex emoji sequences (ZWJ families,
flags, skin-tone modifiers, keycaps) are not shaped; Kitty graphics placements
and images are not drawn; no ligatures or full OpenType shaping for complex
scripts; cursor blinking is drawn solid to avoid idle timers; single window
only; no runtime config reload; OSC 52 clipboard reads/writes are performed
without a permission prompt; plain URL detection recognizes http(s)/www URLs
(not arbitrary schemes); Linux and Windows layers are implemented but
unverified in this environment.

## License

MIT — see [LICENSE](LICENSE).
