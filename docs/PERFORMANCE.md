# Performance measurements

Measurements taken 2026-12-20 on macOS arm64 (Darwin 24.6.0, AppleClang
17.0.0) with a Release build (`cmake -DCMAKE_BUILD_TYPE=Release`, Ninja),
SDL3 3.4.20, libghostty-vt 1.1.0 (built with Zig 0.17.1, ReleaseFast), and
JetBrains Mono NL at 14 pt (measurement build; current defaults are
JetBrainsMono Nerd Font Mono, 15 pt). These are measurements on one machine and
one input/display setup, not universal claims. Re-run the commands below on
target hardware before drawing conclusions.

## Build artifacts

| Artifact | Size |
| --- | --- |
| `termo` executable | 136,776 bytes (~134 KiB) |
| `libghostty-vt.1.1.0.dylib` (runtime dependency) | 2,283,752 bytes (~2.2 MiB) |
| `libSDL3.0.dylib` (runtime dependency) | 2,539,536 bytes (~2.4 MiB) |
| Ad-hoc tar.gz of executable + both dylibs (uncompressed ~4.9 MiB) | 1,810,483 bytes (~1.7 MiB) |

The executable itself links SDL3, libghostty-vt, and FreeType dynamically (the
macOS app bundle now bundles those dylibs and their non-system deps); the
measurements above were taken before FreeType/color-emoji support was added.
`stb_truetype` is compiled into the binary and does not add a runtime
dependency. FreeType and the emoji face load lazily only on first emoji, so
startup and non-emoji idle memory are unaffected.

## Startup

Command measured end-to-end (SDL video init, window, renderer, font load,
PTY spawn, shell exec, immediate exit, cleanup):

```sh
./build-release/termo -- /bin/sh -c 'exit 0'
```

Seven runs: `430.0, 148.6, 154.9, 145.1, 146.8, 161.7, 176.9 ms`
(median **154.9 ms**, min 145.1 ms; the first run includes cold filesystem /
first-launch effects). This uses the real Cocoa SDL video driver.

## Idle resource usage

Launch: `./build-release/termo -- /bin/sh -c 'sleep 10'`, sample after 2 s.

- **Idle CPU:** no measurable steady-state CPU. Process CPU time stayed at
  `0:00.17` (startup work) across three 1-second samples while idle; the main
  thread blocks in `SDL_WaitEvent()` and there is no blink timer or render
  loop. `top` showed 0.0% in the steady sample.
- **Idle memory:** `ps -o rss=` median **68,048 kB (~66.5 MiB)** with the real
  macOS SDL/Cocoa/Metal window and a shell process. `top` footprint read about
  50–51 MiB. This includes SDL3 and the platform graphics driver, not just the
  terminal grid.
- **With active tmux:** a tmux 3.8 session with four panes measured
  **98,064 kB (~95.8 MiB)** RSS for the `termo` process (tmux server/client
  memory is separate). The difference from the idle shell baseline is terminal
  rendering/state and OS/driver working sets; no long-term growth was observed
  during the run.

## Rendering microbenchmarks

Measured with an in-process benchmark using the SDL **software** renderer
under the dummy video driver, 1200×800 window, 171×53 cells, cell 7×15 px:

| Measurement | Result |
| --- | --- |
| Full-screen redraw (all 171×53 cells, present) | ~5.17 ms/frame |
| Partial update (one dirty row, present) | ~0.34 ms/frame |
| Key event encode (`Ctrl+C`, no-op PTY writer) | ~0.04 µs/event |
| Raw VT parse (`term_write` 20 MiB in 16 KiB chunks, no render) | ~1,582 MiB/s |

The app only draws when events occur; idle frames are zero. A full-screen frame
in the software renderer is dominated by CPU rasterization/blitting; real GPU
targets were validated for correctness but frame timing was not separately
profiled. Input latency from hardware key event to displayed echo was not
instrumented end-to-end.

## Output throughput and memory under load

Both runs use `SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software` with
`/usr/bin/time -l` to isolate PTY/VT/app overhead from a real window server:

- **20 MiB raw output burst** (`dd if=/dev/zero bs=1048576 count=20 | tr '\0' x`):
  wall **1.41 s** (~14.2 MiB/s end-to-end including startup, PTY reads, VT
  parsing, and rendering batches), maximum RSS **28.9 MB**.
- **20,000 formatted lines** (`printf` shell loop, ~1.2 MiB):
  wall **0.33 s**, maximum RSS **28.2 MB** (~3.7 MiB/s line-formatted output,
  dominated by shell formatting plus parser/redraw; raw VT parse throughput is
  measured separately above).
- **Scrollback bound test:** 5,000 lines written through the terminal with
  `scrollback_lines = 100` produced fewer than 2,000 total rows in
  `test_vt`; libghostty-vt prunes in page granularity as documented. Default
  limits are 10,000 lines / 10 MiB and are configurable.

## Reproducing

```sh
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build build-release
ctest --test-dir build --output-on-failure
# startup (run several times):
/usr/bin/time -p ./build-release/termo -- /bin/sh -c 'exit 0'
# idle RSS/CPU:
./build-release/termo -- /bin/sh -c 'sleep 10' &   # sample ps/top then let it exit
# large output under dummy driver:
SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software /usr/bin/time -l \
  ./build-release/termo -- /bin/sh -c \
  'dd if=/dev/zero bs=1048576 count=20 2>/dev/null | tr "\000" "x"; exit 0'
```

Future profiling targets: GPU frame timing on macOS/Linux/Windows, hardware
input latency, long-running (hours) RSS stability with scrolling output, and
Linux/Windows startup/memory baselines.
