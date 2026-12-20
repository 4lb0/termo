# Platform support

## Compatibility matrix

| Component | macOS arm64 | Linux | Windows |
| --- | --- | --- | --- |
| Build system (CMake) | Validated (CMake 4.5.2, AppleClang 17, Ninja) | Not compiled in current environment | Not compiled in current environment |
| POSIX/ConPTY layer | `platform_posix.c` validated | Same POSIX source; unverified | `platform_win32.c` implemented; unverified |
| SDL3 window/renderer | Validated (3.4.22; dummy and real Cocoa display) | Expected via SDL3; unverified | Expected via SDL3; unverified |
| PTY/process lifecycle | Validated by tests + tmux/nvim | Unverified | ConPTY code unverified |
| Font discovery | Validated (JetBrainsMono Nerd Font Mono) | Expected (JetBrains paths in `/usr/share/fonts`); unverified | Expected (JetBrains in `C:\Windows\Fonts`); unverified |
| Input/clipboard/mouse | Encoders/clipboard tested; real GUI smoke validated | Unverified | Unverified |
| Automated tests | `ctest` 9/9 passing | Not run | Not run |
| tmux/Neovim compatibility | Validated (`tmux 3.8a`, `Neovim 0.13.0`) | Not run | Not run |

## macOS (validated)

Environment used for validation:

- macOS arm64 (Darwin 24.6.0), AppleClang 17.0.0
- SDL3 3.4.22 (Homebrew)
- libghostty-vt 1.1.0, built from source with Zig 0.17.1 into `~/.local`
- CMake 4.5.2, Ninja 1.13.2
- tmux 3.8a, Neovim 0.13.0

Validated:

- Configure/build Release and Debug.
- `ctest` all tests including real tmux windows/sessions/splits/resize/
  mouse/popups/nested tmux/detach-reattach and multiple Neovim instances with
  editing, completion, floating windows and resize inside tmux.
- `ctest` under AddressSanitizer + UndefinedBehaviorSanitizer and under
  ThreadSanitizer (Debug builds) with all tests passing.
- Renderer pixel readback on the dummy SDL driver and on the real macOS display
  driver (`TERMO_TEST_REAL_DISPLAY=1`).
- Optional `termo_bench` and `termo_tmux_bench` performance workloads against
  tmux 3.8a on the dummy software renderer (see `docs/PERFORMANCE.md`).
- Running the actual Release binary against the Cocoa display (shell command
  run to completion and clean exit).
- Building and running libghostty-vt from the official 1.1.0 release tarball
  (Zig 0.17.1) and linking via the installed CMake package.

Packaging notes: CMake builds a standalone `termo.app` bundle
(`Contents/Info.plist`, `Contents/MacOS/termo`,
`Contents/Resources/AppIcon.icns` generated from `assets/logo.svg`, and
`Contents/Frameworks/` with SDL3, libghostty-vt, FreeType, and FreeType's
non-system dependencies like libpng/brotli). Load commands point to `@rpath`
with `@executable_path/../Frameworks`, and the bundle is ad-hoc signed, so it
can be moved to `/Applications` or copied to another Mac (arm64) without
requiring Homebrew/libghostty-vt installs on the target.
`cmake --install build-release --prefix /Applications` (or dragging the bundle)
installs it. Notarization/Developer ID signing and universal (x86_64) builds
are not implemented. When started with a minimal Finder environment, the POSIX
spawn layer fills in `HOME`, `USER`, `LOGNAME`, `SHELL`, and a UTF-8 locale
(`LC_CTYPE`/`LANG`) so shells and tmux do not fall back to the C locale and
mangle accented, box-drawing, or block characters. Uncompressed bundle size is
about 5 MiB (~1.8 MiB gzipped).

## Linux (unverified)

Source support is provided through `src/platform_posix.c`:

- `posix_openpt`/`grantpt`/`unlockpt`/`ptsname`, `fork`, `setsid`,
  `TIOCSCTTY`, `execvp`, `TIOCSWINSZ`, `poll`, signal mask/handler reset.
- No `openpty`/`libutil` hard dependency; CMake links `util` if a library is
  present for older glibc systems.
- Font discovery includes `/usr/share/fonts` paths and requires a JetBrains
  Mono/Nerd Font installation (there are no non-JetBrains fallbacks).

Not verified in this environment (no Linux host/container was used):

- Compilation with GCC/Clang and Linux SDL3 packages.
- `posix_openpt`/termios behavior across glibc/musl and `/dev/ptmx` access.
- Build/link with libghostty-vt built on Linux (shared library SONAME/rpath).
- Font discovery, Wayland/X11 SDL behavior (including high-DPI scale changes),
  clipboard/primary-selection behavior, and app packaging.
- The `pty`, `compat`, and `app_smoke` CTest targets on Linux.

These are the first items to validate on a Linux machine before claiming Linux
support.

## Windows (unverified)

Source support is provided through `src/platform_win32.c` using ConPTY:

- `CreatePseudoConsole` and `ResizePseudoConsole`.
- `STARTUPINFOEXW` with `PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE`,
  `CreateProcessW`, UTF-8 argv -> quoted UTF-16 command line.
- UTF-8 environment setup (`TERM`, `COLORTERM`, `TERM_PROGRAM*`) before
  process creation; `COMSPEC` default shell.
- Overlapped output named-pipe read with wake-event cancellation and timeout,
  synchronous input pipe writes, process wait/termination, pseudoconsole close.

Not verified in this environment (no Windows compiler/runtime/host was used):

- Compilation of `src/platform_win32.c` with MSVC or MinGW, including Win10 SDK
  headers (`_WIN32_WINNT 0x0A00`) and C11 support.
- `CreatePseudoConsole` / named-pipe connection ordering, overlapped read
  cancellation, and avoiding hangs in `ClosePseudoConsole` during shutdown.
- Correct UTF-8 handling by ConPTY on input and output, Ctrl+C/CTRL_CLOSE
  behavior, resize propagation, and child process-tree termination.
- `SDL_main`/Windows subsystem entry point and SDL3 DLL deployment.
- Font discovery requiring a JetBrains Mono installation in
  `C:\Windows\Fonts` (or `%LOCALAPPDATA%\Microsoft\Windows\Fonts`), text
  input/IME, clipboard and mouse event behavior, and rendering scale on
  Windows.
- Any automated test target on Windows (`test_pty`/`compat`/`app_smoke` are
  Unix-only; `config`/`vt`/`font`/`render` are expected to compile but were not
  run).

Do not treat Windows as supported until these items are built and exercised on
a real Windows machine.
