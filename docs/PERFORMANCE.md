# Performance measurements

All figures below compare the Phase 1 regression baseline (`3340c3e`) with the
Phase 2 optimization commit on the same machine. Both builds are Release
(`-DCMAKE_BUILD_TYPE=Release`, Ninja); measurements are medians of repeated
runs, not single samples. They are measurements on one machine and one input
setup, not universal claims. Re-run the commands below on target hardware
before drawing conclusions.

## Environment

- macOS 15.8.3 (Darwin 24.6.0), arm64, Apple M3 (Mac15,12)
- AppleClang 17.0.0, CMake 4.5.2, Ninja
- SDL3 3.4.22 (Homebrew)
- libghostty-vt 1.1.0 (built from source with Zig 0.17.1, ReleaseFast)
- FreeType 2.15.0
- JetBrainsMono Nerd Font Mono, 15 pt (Regular loaded at startup;
  Bold/Italic loaded lazily on first use)
- Rendering microbenchmarks use SDL's dummy video driver and software renderer
  at 1200x800 (171x53 cells, 7x15 px cells) to isolate CPU/rendering from the
  macOS window server. Startup and idle checks were run with both the dummy
  driver and the real Cocoa display.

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

## Real-workload validation

- `ctest --test-dir build --output-on-failure`: all 8 tests pass in Release
  and under ASan+UBSan and TSan Debug builds.
- `ctest -R compat` runs a real `tmux 3.8` session with panes, resize
  propagation, prefix+arrow navigation, and edits/saves a file with
  `Neovim 0.12.6` inside tmux; all pass unchanged.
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
- Measurements are from one Apple M3 macOS machine. Linux and Windows remain
  unverified in this environment; long-running (hours) RSS stability and
  Linux/Windows timing baselines have not been measured.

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
