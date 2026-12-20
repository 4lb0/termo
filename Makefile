PKG_CONFIG ?= $(shell command -v pkg-config >/dev/null 2>&1 && echo pkg-config || { test -x /opt/homebrew/bin/pkg-config && echo /opt/homebrew/bin/pkg-config || echo /usr/local/bin/pkg-config; })
PKG_CONFIG_PATH := $(HOME)/.local/lib/pkgconfig$(if $(PKG_CONFIG_PATH),:$(PKG_CONFIG_PATH))
CC ?= gcc
CFLAGS := $(shell PKG_CONFIG_PATH="$(PKG_CONFIG_PATH)" $(PKG_CONFIG) --cflags libghostty-vt)
LIBS := $(shell PKG_CONFIG_PATH="$(PKG_CONFIG_PATH)" $(PKG_CONFIG) --libs libghostty-vt)
LDFLAGS := -Wl,-rpath,$(HOME)/.local/lib

all: termo

termo: termo.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ termo.c $(LIBS)

clean:
	rm -f termo

.PHONY: all clean
