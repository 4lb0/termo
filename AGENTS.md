# AGENTS.md

Termo is a C11 terminal emulator: libghostty-vt (VT/terminal state), SDL3 (window/input/render), vendored stb_truetype + FreeType (emoji), CMake/Ninja.

## Build and test

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure   # full suite, ~seconds
ctest --test-dir build -R vt --output-on-failure  # single test: config|vt|pty|font|render|compat|app_smoke
```

- `cmake --build build --target test_vt` builds one test binary; run `./build/test_vt` directly for focused iteration.
- Warnings are errors-in-spirit: `-Wall -Wextra -Wpedantic -Wshadow` (MSVC `/W4`). Keep new code warning-free.
- CMake auto-adds `$HOME/.local` to `CMAKE_PREFIX_PATH`. Required: SDL3 >= 3.2, ghostty-vt >= 1.1, FreeType; install prefix defaults there.
- A JetBrains Mono (Nerd Font) face must be installed; tests and app fail-fast without it (no fallback fonts). `TERMO_EMOJI_FONT` overrides emoji font path.
- `render` uses SDL dummy/software driver via CTest; set `TERMO_TEST_REAL_DISPLAY=1` to exercise the real macOS display. `compat` requires `tmux` + `nvim` and skips with exit code 77.
- macOS output is `build/termo.app` (run `./build/termo.app/Contents/MacOS/termo`), not `build/termo`. POST_BUILD `cmake/BundleDeps.cmake` bundles dylibs and ad-hoc signs. `cmake --install` re-signs because CMake strips rpaths; don't "simplify" that step.
- Only macOS arm64 is validated. Linux/Windows platform code exists but is unverified; don't claim support without building there.

## Architecture boundaries

- `termo_core` (`config.c`, `font.c`, `term.c`) has no SDL dependency and is linked by unit tests. `term.c` must not include SDL; `renderer.c` must not parse VT sequences; platform layer (`platform_posix.c`/`platform_win32.c`) has no SDL/render knowledge.
- `src/app.c` owns event loop/clipboard/input; `src/renderer.c` consumes only `GhosttyRenderState` and draws dirty rows into retained target texture; `src/main.c` does CLI/config/startup mode.
- `src/font.c` accepts only JetBrains Mono fonts (validated via name table) on purpose; whitespace/zero-width codepoints render empty, never U+FFFD. Preserve these behaviors.
- Terminal state mutation happens on the main thread only. PTY reader thread pushes chunks via mutex + SDL user event; libghostty-vt buffers must be freed with `ghostty_free()`.
- Rendering is idle-free: no timers/polling; cursor blink is intentionally drawn solid. Render dirty state clears only after successful present.

## Conventions and docs

- Config parser is strict: unknown keys/invalid values are fatal with line context; missing config file uses defaults.
- Config path: `$XDG_CONFIG_HOME/termo/config` or `~/.config/termo/config`.
- Detailed behavior and compatibility guarantees live in `docs/ARCHITECTURE.md`, `docs/COMPATIBILITY.md`, `docs/PLATFORM.md`, `docs/PERFORMANCE.md`; update them with behavior changes.
- Git style: short imperative commit subjects. Commit early; don't push without being asked.
