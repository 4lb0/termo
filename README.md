# termo

Toy terminal emulator.

Requires [libghostty-vt](https://lib.ghostty.org/vt/) 1.1.0+ and pkg-config.

## Build

```sh
make
./termo
```

The Makefile expects libghostty-vt installed under `~/.local` (the default
`zig build --prefix "$HOME/.local"` install).
