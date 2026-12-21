# Security Audit: Memory Leaks and Buffer Overflows

Date: 2026-12-21
Target: `termo` (C11 terminal emulator, macOS arm64 development checkout)
Mode: focused source review for memory leaks and buffer overflows

## Scope and assumptions

The review covered the application's own runtime code in `src/app.c`,
`src/config.c`, `src/font.c`, `src/main.c`, `src/platform_posix.c`,
`src/platform_win32.c`, `src/renderer.c`, and `src/term.c`, plus the
interaction with the vendored `stb_truetype` rasterizer.

The threat model assumed a trusted font: the single installed JetBrains Mono
face and the system color-emoji face are not attacker-controlled. Malformed or
malicious font-file parsing was therefore treated as out of scope. The review
also assumed normal local use of the terminal: untrusted input comes from the
PTY stream, clipboard contents, window/input events, and environment/config
values, while the binaries and font files are trusted.

This was a source review, not a runtime fuzzing exercise. The build and existing
test suite were run after the fix.

## Findings

| ID | Severity | Class | Status |
| --- | --- | --- | --- |
| 1 | Low / Informational | Memory leak on allocation-failure path | Fixed |
| 2 | None found | Buffer overflow in normal runtime paths | No finding |

### 1. `build_tmux_argv` leaked later `strdup` results when an earlier allocation failed

**Location:** `src/app.c`, `build_tmux_argv()`

**Description:** On the tmux startup path, `build_tmux_argv()` allocated three
strings with `strdup()` and checked all three together. On failure it called
`free_argv()`, which stops at the first `NULL` entry. If allocation of
`argv[0]` or `argv[1]` failed while a later `strdup()` succeeded, the later
string was leaked.

**Impact:** Reachable only under memory-allocation failure during startup. The
process exits shortly afterward because startup fails, so this is not a
long-lived or attacker-triggerable leak. It is still an incorrect cleanup path.

**Fix:** Free each of the three string slots individually on the failure branch
before freeing the argv array:

```c
if (!argv[0] || !argv[1] || !argv[2]) {
  free(argv[0]);
  free(argv[1]);
  free(argv[2]);
  free(argv);
  return NULL;
}
```

### 2. Buffer overflows in normal runtime paths

No reachable buffer overflow was found in the application's own code under the
assumed trusted-font, normal-use model.

Reviewed and found correctly bounded:

- `renderer.c` glyph and emoji atlas/cache handling, including atlas-full resets,
  stack-to-heap grapheme fallback for long cells, and bounds checks before
  rasterizing glyphs.
- `term.c` PTY write/read buffer sizes, URL and hyperlink buffers, selection
  formatter output, and key/mouse/paste encoding buffers.
- `config.c` and `main.c` line buffers, string copies, quoting, and numeric
  parsing.
- `platform_posix.c` PTY spawn failure cleanup, FD lifetime, and wake-pipe
  handling.
- `app.c` title formatting, clipboard buffers, link click/hover allocations,
  and startup/shutdown cleanup.

## Memory-leak review summary

All other checked allocation/free pairs were matched on success and failure
paths:

- Terminal, render state, key/mouse encoder, and event handles (`term.c`).
- Glyph and emoji bitmaps, font data for regular and lazy style faces, and
  FreeType emoji state (`font.c`, `renderer.c`).
- SDL window, renderer, cursors, textures, scratch buffer, reader thread,
  mutex, queued PTY chunks, and generated argv (`app.c`).
- Selection and hyperlink text returned to callers (`term.c` callers free it).
- SDL clipboard strings (`SDL_GetClipboardText` / `SDL_GetPrimarySelectionText`)
  are released with `SDL_free()` after use.

## Out of scope

Malicious-font parser hardening was explicitly excluded because only one
trusted font is used at the moment. The earlier malformed-font observations
around `CFF ` table bounds, `cmap` format-4 header fields, and `glyf` glyph
body validation are not included as findings under this threat model.
