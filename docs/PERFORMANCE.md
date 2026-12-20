# Performance measurements

All figures below are Release builds (`-DCMAKE_BUILD_TYPE=Release`, Ninja),
measured on the same machine. Phases 1–2 compare `3340c3e` with `b5ae7ce`;
Phase 3 compares `b5ae7ce` with the Phase 3 tmux optimization commit.
Measurements are medians of repeated runs (with p95 where practical), not
single samples. They are measurements on one machine and one input setup, not
universal claims. Re-run the commands below on target hardware before drawing
conclusions.

## Environment

- macOS 15.8.3 (Darwin 24.6.0), arm64, Apple M3 (Mac15,12)
- AppleClang 17.0.0, CMake 4.5.2, Ninja
- SDL3 3.4.22 (Homebrew)
- libghostty-vt 1.1.0 (built from source with Zig 0.17.1, ReleaseFast)
- FreeType 2.15.0
- JetBrainsMono Nerd Font Mono, 15 pt (Regular loaded at startup;
  Bold/Italic loaded lazily on first use)
- tmux 3.8a (`~/.tmux.conf`: 97-line Dracula-style status/border/pane config
  with mouse, extended-keys csi-u, clipboard/cstyle/focus/title/extkeys
  terminal-features, and rounded `display-popup` bindings)
- Neovim 0.13.0
- Rendering microbenchmarks use SDL's dummy video driver and software renderer
  at 1200x800 (171x53 cells, 7x15 px cells) to isolate CPU/rendering from the
  macOS window server. The Phase 3 tmux benchmark uses SDL's dummy driver and
  software renderer at 900x600 (100x28 cells). Startup and idle checks were
  run with both the dummy driver and the real Cocoa display.

## Changes by subsystem

### `src/renderer.c`

- On full redraws, the retained screen target is cleared once and per-row
  background fills are skipped (the clear already painted the background).
  Only cells with explicit backgrounds, selection ranges, glyphs and
  decorations are drawn.
- Before copying the opaque retained screen texture to the window, the
  redundant full-window clear was removed. The screen texture covers the full
  output and has blend mode none, so the copy overwrites every pixel.
- SDL draw color is cached (`set_draw_color()`), avoiding repeated
  `SDL_SetRenderDrawColor` calls for runs of the same color.
- Texture alpha modulation is only set when the alpha changes (normally once
  per frame at most).
- The 1024x1024 glyph atlas texture is created lazily on the first non-blank
  glyph instead of at renderer initialization (matching the documentation and
  avoiding a 4 MiB allocation for blank/fast-exiting windows).

### `src/font.c`, `src/font.h`

- Only the regular face is read, validated and parsed at startup. Bold,
  italic and bold-italic sibling files discovered next to it are loaded and
  validated lazily on first use; missing or malformed siblings fall back to
  the regular face. This removes roughly 7.7 MiB of font reads/allocations for
  regular-only startup/idle sessions and short commands.
- The Phase 1 SFNT/TTC structural validation still runs on every face before
  it is handed to `stb_truetype`.

### `src/app.c`

- Startup window events queued while the window, renderer, terminal and PTY
  were created are processed in the first event-loop iteration before the
  first present. This avoids a redundant blank second frame on fast commands
  while still draining output/EOF before the first frame. The first iteration
  checks PTY errors/EOF just like later iterations.

## Rendering microbenchmarks

Reproduce with the optional benchmark harness (`TERMO_BUILD_BENCHMARKS=ON`,
see commands below). Each row is the median of the benchmark's own p50 over
three process runs; `termo_bench` disables renderer vsync and prints
min/p50/p95/max/mean per phase.

| Measurement | Baseline | Optimized | Change |
| --- | ---: | ---: | ---: |
| Full-screen redraw (warm glyph cache) | 4.033 ms/frame | 1.676 ms/frame | **-58.4%** |
| Partial dirty-row redraw | 0.330 ms/frame | 0.224 ms/frame | **-32.1%** |
| Cursor-only update | 0.330 ms/frame | 0.223 ms/frame | **-32.4%** |
| Selection drag (dirty rows from library) | 4.067 ms/frame | 1.706 ms/frame | **-58.1%** |
| Selection drag (forced full invalidation) | 4.061 ms/frame | 1.706 ms/frame | **-58.0%** |
| Raw VT parse, plain text, 16 KiB chunks | 1075.0 MiB/s | 1070.3 MiB/s | -0.4% (noise) |
| Raw VT parse, SGR truecolor stream | 219.5 MiB/s | 220.0 MiB/s | +0.2% (noise) |

The parser throughput is unchanged, as expected: the parser is
`libghostty-vt`, and this work did not change `term.c` or VT parsing. The
selection-drag phases remain full-frame redraws because the library marks the
render state globally dirty (`GHOSTTY_RENDER_STATE_DIRTY_FULL`) after a
selection update; rendering each frame is simply ~58% cheaper now.

## Startup

End-to-end startup (`termo -- /bin/sh -c 'exit 0'`, including SDL init, window
and renderer creation, font/renderer/terminal setup, PTY spawn and child
startup/cleanup), interleaved baseline/optimized runs:

| Path | Baseline | Optimized | Change |
| --- | ---: | ---: | ---: |
| Dummy SDL driver, software renderer (11 runs) | 48.1 ms | 32.6 ms | **-32.2%** |
| Real Cocoa display (7 runs) | 149.7 ms | 146.3 ms | -2.3% |
| Max RSS, dummy startup (`/usr/bin/time -l`, 3 runs) | 25,706,496 B (~24.5 MiB) | 13,664,256 B (~13.0 MiB) | **-46.8%** |

The dummy startup gain comes from avoiding the redundant second present and
from not creating/reading unused font styles and the unused glyph atlas.
Real-display startup remains dominated by SDL/Cocoa initialization, window
creation, window-server presentation and teardown; after platform setup, lazy
font/atlas work reduced renderer initialization to roughly 1 ms on the dummy
driver. The real-display improvement is small and within run-to-run system
noise, but does not regress.

## Idle and memory

Idle runs used `/bin/sh -c 'sleep 2'` with `ps` RSS sampling after startup
(medians of 3 runs unless noted):

| Path | Baseline | Optimized | Change |
| --- | ---: | ---: | ---: |
| Dummy idle RSS | 25,536 kB | 13,712 kB | **-46.3%** |
| Real Cocoa idle RSS | 77,584 kB | 70,192 kB | **-9.5%** |
| Dummy prompt output (`user@host:~$ `) idle RSS | 25,168 kB | 18,096 kB | **-28.1%** |
| Dummy bold prompt loaded (optimized only) | — | 21,152 kB | — |
| 20 MiB output burst peak RSS | 41,200 kB | 33,776 kB | **-18.0%** |
| 20,000 formatted lines peak RSS | 35,264 kB | 27,504 kB | **-22.0%** |

The dummy idle reduction is mostly the lazy regular-only font load (~7.7 MiB)
plus the lazy glyph atlas (~4 MiB). The real-display idle baseline includes
the macOS window server/GPU working set, so the same savings are a smaller
percentage there.

### Idle CPU

There is still no timer, animation loop or render loop: the main thread blocks
in `SDL_WaitEvent()` and the PTY reader thread blocks in `poll()`. Thread
samples of an idle optimized process showed both threads blocked in their
waiting calls. Over a 5-second idle sleep, cumulative process CPU time in
`ps -o time` changed by only 0.01–0.04 s and was comparable to the baseline;
the optimized build did not increase idle CPU. Cursor blinking remains solid
by design.

## Output throughput under load

Both runs use the dummy SDL driver and software renderer, and include process
startup plus PTY transfer, VT parsing, rendering and child execution.

| Workload | Baseline | Optimized | Change |
| --- | ---: | ---: | ---: |
| 20 MiB raw output burst (`x` characters, no newlines), wall | 212.3 ms | 201.9 ms | -4.9% |
| 20,000 formatted `printf` lines with truecolor SGR, wall | 267.3 ms | 267.9 ms | +0.3% (noise) |

Raw PTY throughput on this machine measured ~120–123 MiB/s with a simple
blocking reader loop, so the raw burst is PTY-bound rather than parser/rendering
-bound; the small wall-time change from the renderer optimization is expected
to vary. Measured termo CPU time for the formatted workload dropped slightly
(~0.15 s to ~0.12–0.13 s reported by `ps`), consistent with cheaper frames.
Peak RSS under both sustained loads stayed bounded by the configured 10 MiB /
10,000-line scrollback plus font/atlas/queue working sets and was lower than
the baseline.

## Phase 3 — Real-world tmux workload

### Inspected tmux environment

The user's `~/.tmux.conf` was inspected read-only and left untouched. It loads
`tpm`, `tmux-sensible`, `tmux-yank`, `tmux-resurrect`, `tmux-continuum`, and
`mateinate`; uses a top Dracula-style status line, colored pane borders,
mouse support, `set-titles`, `allow-passthrough`, `extended-keys on` with
`extended-keys-format csi-u`, and:

```text
terminal-features 'xterm*:clipboard:ccolour:cstyle:focus:title:extkeys,
                   screen*:title,rxvt*:ignorefkeys'
```

Its popup bindings are `C-Space`/`A` to a rounded `display-popup -E -b rounded
-w 90% -h 60% -T agents ~/bin/sessions-ls` and `C-Tab` to a rounded
`display-popup -E -b rounded -w 70% -h 70% -T 'quick jump' ~/bin/tabs-ls`, plus
`%`/`"` split bindings and clipboard copy bindings. The exact popup commands
and scripts were exercised in an isolated tmux server; automated tests use a
temporary representative configuration mirroring these bindings and settings
so CI does not depend on the user's plugins, scripts, or home directory.

### Terminal capabilities checked against tmux

- Outer client: `TERM=xterm-256color`, `COLORTERM=truecolor`; panes:
  `TERM=tmux-256color`, `COLORTERM=truecolor` (verified in the integration
  test). tmux was launched with the same environment the app provides.
- tmux requests modifyOtherKeys mode 2 (`CSI > 4;2m`) from the outer client.
  Termo/libghostty-vt encodes extended keys accordingly and tmux's configured
  `csi-u` format reaches pane applications: Shift+Enter and Ctrl+Enter were
  verified end-to-end as `CSI 13;2u` and `CSI 13;5u` after a pane app requested
  extended keys.
- Truecolor SGR, alternate screen, bracketed paste, SGR mouse, cursor style,
  focus reporting (when enabled), title, OSC 10/11 color-scheme queries, and
  OSC 52 clipboard are implemented and tested; no unsupported capability was
  added to the advertised set.
- The user's `terminal-features` does not include `sync`, so tmux does not use
  synchronized output (mode 2026) with this configuration; termo still
  implements mode 2026 and its own render holds are tested in `test_vt`.
  `focus-events` is off by default in tmux, so focus reports are covered by
  unit tests rather than this interactive tmux configuration.

### Phase 3 changes

- **Opaque draw fills bypass software alpha blending.** `renderer.c` caches
  the current SDL draw blend mode and uses `SDL_BLENDMODE_NONE` for opaque
  rectangle fills (row/background clears, explicit tmux status/border/pane
  cell backgrounds, selection, cursor and underline fills), switching to
  `SDL_BLENDMODE_BLEND` only for translucent fills. In the dummy software
  renderer this avoids the per-pixel blend path that dominated popup and
  multi-pane redraws; real display/GPU targets keep the same pixels and
  semantics.
- **Negative color-emoji cache.** Failed color glyph lookups (for example
  text symbols such as `✓` inside Unicode emoji ranges) are cached as misses
  instead of calling FreeType on every cell/frame. This protects Unicode and
  Nerd Font-heavy prompts and Neovim output from repeated failed emoji
  rasterization attempts.
- A PTY reader batching/double-buffer prototype and a nearest-neighbor emoji
  scaling change were measured and **not kept**: the queue version gave no
  latency/frame win at real PTY throughput and increased peak RSS; nearest
  emoji scaling was faster in an emoji microbenchmark but reduced downscale
  quality, so linear emoji scaling remains.

### Reproducible workloads

- `tests/test_tmux.c` (CTest `tmux`): real tmux 3.8a in a PTY with the
  representative config above. Covers session/window creation, renaming and
  switching; multiple sessions; detach/reattach; horizontal/vertical/nested
  splits, layouts, repeated resizes, pane navigation, close/recreate, mouse
  pane selection; popup bindings (`A`, `C-Space`, `C-Tab`, fixed centered
  `40x8`, interactive shell popup, nested tmux inside popup, Neovim popup,
  resizing while open, repeated open/close restoration and cursor/background
  preservation, `display-menu`, `command-prompt`, `choose-tree`); Unicode and
  truecolor shell output; two Neovim instances, editing, undo, numbering,
  split/close, buffer switching, insert-mode completion, floating windows,
  resize, and extended-key encoding.
- `bench/tmux_bench.c` (`termo_tmux_bench`, optional
  `-DTERMO_BUILD_BENCHMARKS=ON`): deterministic driver using termo's
  `Term`+`Renderer` dummy software renderer and tmux. Measures median/p95 of
  input echo latency (20 characters), rounded popup open latency (20 cycles),
  split creation latency (5 splits), terminal resize redraw (6 resizes), a
  3-second four-pane active colored/Unicode output workload (frames, full vs
  partial redraws, CPU, frame draw p50/p95), and Neovim large-file startup (3
  starts), scrolling (8 jumps), and floating-window open (5 cycles). It also
  reports peak RSS after popup cycles and at the end.

### Before/after measurements (Phase 2 `b5ae7ce` vs Phase 3)

Medians of three complete benchmark runs; latency/frame-draw values are
p50 and p95 of all samples within runs, median across runs:

| Workload | Phase 2 baseline | Phase 3 | Change |
| --- | ---: | ---: | ---: |
| Input echo latency, p50 / p95 | 0.675 / 3.926 ms | 0.542 / 3.507 ms | **-19.7% / -10.7%** |
| Popup open latency, p50 / p95 | 28.944 / 32.519 ms | 28.336 / 31.567 ms | -2.1% / -2.9% |
| Split create latency, p50 / p95 | 6.058 / 6.292 ms | 3.798 / 4.200 ms | **-37.3% / -33.2%** |
| Resize redraw latency, p50 / p95 | 1.723 / 1.832 ms | 1.762 / 1.805 ms | noise / -1.5% |
| Active 4-pane window, CPU in 3 s | 524.0 ms | 283.8 ms | **-45.8%** |
| Active 4-pane frame draw, p50 / p95 | 0.957 / 9.443 ms | 0.548 / 3.740 ms | **-42.7% / -60.4%** |
| Active 4-pane frames (3 s) | 125 (0 full, 125 partial) | 125 (0 full, 125 partial) | unchanged |
| Neovim startup-to-first-render, p50 / p95 | 46.786 / 47.742 ms | 44.903 / 46.556 ms | -4.0% / -2.5% |
| Neovim scroll/jump latency, p50 / p95 | 3.359 / 4.217 ms | 1.902 / 2.503 ms | **-43.4% / -40.6%** |
| Neovim floating-window open, p50 / p95 | 3.350 / 4.256 ms | 2.692 / 3.601 ms | **-19.6% / -15.4%** |
| Emulator peak RSS after 20 popup cycles | 24,704 kB | 23,744 kB | -3.9% |
| Final emulator peak RSS after all workloads | 28,656 kB | 27,552 kB | -3.9% |

Popup-open latency is dominated by tmux plus the popup command's interpreter
startup (~20–25 ms); the terminal rendering portion of each popup frame was
reduced substantially (representative popup redraw frames from temporary
profiling counters went from ~2.3–4.1 ms to ~0.4–1.0 ms on the software
renderer). Split creation, colored-pane CPU, Neovim scrolling and floating
windows all contain TMUX redraws with explicit background fills, so they show
the largest gains. Neovim startup and resize are dominated by tmux/Neovim/
process startup or full-window costs and are roughly unchanged.

Supplementary process checks on the actual `termo.app` (dummy driver, `ps`
CPU/RSS sampling) showed the same pattern: active four-pane colored Unicode
output used ~590–610 ms CPU over 3 s before vs ~200–210 ms after (-66%) with
stable RSS (~26.7–27.1 MiB); the scripted multiple-Neovim scroll/edit workload
used ~110–120 ms vs ~60 ms CPU with stable RSS (~19.0–19.3 MiB).

Phase 3 also improved the Phase 2 synthetic microbenchmarks (`termo_bench`):
full redraw 1.668→1.606 ms (-3.7%), partial dirty-row redraw 0.223→0.165 ms
(-26.0%), cursor-only update 0.223→0.165 ms (-26.0%), selection drag
1.702→1.608 ms (-5.5%). VT parse throughput stayed flat (plain 1,074→1,077
MiB/s, SGR 220.3→220.0 MiB/s). Startup and idle did not regress: dummy startup
32.1→31.9 ms, real Cocoa startup 153.0→151.7 ms, startup max RSS 13.75→13.80
MiB, idle RSS ~13.1–13.3 MiB, and idle CPU remained at the same near-zero
waiting state.

## Real-workload validation

- `ctest --test-dir build --output-on-failure`: all 9 tests pass in Release
  and under ASan+UBSan and TSan Debug builds.
- `ctest -R compat` runs a real `tmux 3.8a` session with panes, resize
  propagation, prefix+arrow navigation, and edits/saves a file with
  `Neovim 0.13.0` inside tmux; all pass unchanged.
- `ctest -R tmux` runs the Phase 3 session/window/split/popup/mouse/extended-key
  and multi-Neovim integration coverage described above.
- `TERMO_TEST_REAL_DISPLAY=1 ./build/test_render` passes pixel readback checks
  on the real macOS display driver (text, truecolor, blank spaces, combining
  marks, emoji, cursor, partial updates, selection, underline, resize, scale
  reload and atlas stress).
- The actual Release `termo.app` was launched with the real Cocoa display for
  the startup runs and with the dummy driver for the CLI/app smoke tests.
- A short real-display benchmark run validated rendering correctness; its
  frame timings are dominated by the macOS display-link/vsync pacing and are
  not quoted as a GPU microbenchmark.

## Remaining bottlenecks and limitations

- Real-display startup (~146 ms) is dominated by SDL/Cocoa initialization,
  window creation, display presentation and teardown; the application's own
  font/renderer/terminal setup is now a small fraction.
- Full-screen rendering in the software microbenchmark is dominated by the
  per-glyph `SDL_RenderTexture` calls and software blending; partial updates
  and cursor movement are close to the full-screen present blit cost (~0.22 ms
  at 1200x800 software). GPU timings were not separately profiled.
- Selection drags still trigger full redraws because libghostty-vt marks the
  render state globally dirty after selection changes. The per-frame cost is
  down ~58%, but the app cannot avoid redrawing all rows without losing
  correctness or adding substantial state tracking.
- Large raw bursts are limited by PTY throughput (~122 MiB/s measured here)
  rather than the terminal parser. The app keeps the existing event-driven
  chunk queue; memory remains bounded by scrollback limits in normal use, but
  an adversarial producer that outpaces the main thread faster than the PTY
  kernel buffer can still grow the transient queue.
- Lazy bold/italic loading adds a one-time file read/validation on the first
  use of a non-regular style. That latency was not separately instrumented;
  it is the tradeoff for lower startup/idle memory.
- Real-world tmux popup-open latency remains dominated by tmux and the popup
  command's interpreter startup; terminal frame work is now a fraction. tmux
  uses no synchronized updates here because the inspected config does not
  advertise `sync`.
- tmux redraws still trigger full-frame redraws for selection because
  libghostty-vt marks the render state globally dirty; per-frame cost is down
  but full-row/whole-frame selection updates remain.
- Per-glyph SDL render commands dominate software-rendered active-pane CPU;
  background/fill blending was the measured hotspot addressed here. Color
  emoji scaling remains linear for quality.
- The automated tmux test uses deterministic popup scripts and a
  representative config; the user's plugin set (tpm/continuum/resurrect/
  mateinate/yank) and LSP servers were not driven automatically because they
  have external side effects or are not installed in this environment. The
  actual `sessions-ls`/`tabs-ls` popup commands were exercised in an isolated
  tmux server and pass.
- Measurements are from one Apple M3 macOS machine with tmux 3.8a and
  Neovim 0.13.0. Linux and Windows remain unverified in this environment;
  long-running (hours) RSS stability and Linux/Windows timing baselines have
  not been measured.

## Reproducing

```sh
# Release build and full regression suite
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-release
ctest --test-dir build-release --output-on-failure

# Optional in-process benchmark (dummy software renderer)
cmake -S . -B build-bench -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=OFF -DTERMO_BUILD_BENCHMARKS=ON
cmake --build build-bench
SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software ./build-bench/termo_bench
# Real-world tmux workload/latency/frame benchmark (UNIX, needs tmux/nvim):
SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software ./build-bench/termo_tmux_bench
# Integration regression test:
ctest --test-dir build-release -R tmux --output-on-failure

# On macOS the executable is inside the bundle; on Linux it is build-release/termo
TERMO=./build-release/termo.app/Contents/MacOS/termo
for i in 1 2 3 4 5; do
  /usr/bin/time -p "$TERMO" -- /bin/sh -c 'exit 0'
done

# Idle RSS/CPU
SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software \
  "$TERMO" -- /bin/sh -c 'sleep 5' &
pid=$!
sleep 1
ps -o rss=,time= -p "$pid"
wait

# 20 MiB raw burst under the dummy software driver
SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software "$TERMO" -- /bin/sh -c \
  "python3 -c 'import sys; sys.stdout.buffer.write(b\"x\"*20971520)'"

# 20,000 formatted lines (truecolor SGR)
SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software "$TERMO" -- /bin/sh -c \
  "i=0; while [ \$i -lt 20000 ]; do printf '\033[38;2;200;120;80mline %05d example text\033[0m\n' \$i; i=\$((i+1)); done"

# Sanitizer builds (Debug for useful reports)
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build-asan
ctest --test-dir build-asan --output-on-failure

cmake -S . -B build-tsan -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_FLAGS="-fsanitize=thread -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=thread"
cmake --build build-tsan
ctest --test-dir build-tsan --output-on-failure
```

To reproduce the before/after table, check out `3340c3e` in a separate
worktree, build it with the same Release settings, and run the same benchmark
source against that baseline (the benchmark target is optional and only
depends on the core/renderer APIs that did not change).
