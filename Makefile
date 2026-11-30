# compiler and flags
CC ?= cc
CFLAGS = -Wall -D_FILE_OFFSET_BITS=64 -Isrc

UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
# macFUSE always installs to /usr/local including when homebrew prefix is
# /opt/homebrew. Override FUSE_PREFIX only for non-standard install.
FUSE_PREFIX ?= /usr/local
FUSE_CFLAGS := -I$(FUSE_PREFIX)/include
# macFUSE 4.0 renamed libosxfuse to libfuse. New installs might ship only
# libfuse, older ones only libosxfuse, and some one as symlink to the
# other. Link the first that exists by absolute path. Homebrew compiler
# strips -L flags, but not file arguments.
FUSE_LIBS := $(firstword $(wildcard \
	$(FUSE_PREFIX)/lib/libfuse.2.dylib \
	$(FUSE_PREFIX)/lib/libosxfuse.2.dylib \
	$(FUSE_PREFIX)/lib/libfuse.dylib \
	$(FUSE_PREFIX)/lib/libosxfuse_i64.2.dylib))
FUSE_MISSING_MSG := macFUSE not found under $(FUSE_PREFIX). Install it from https://macfuse.io
else
FUSE_CFLAGS := $(shell pkg-config --cflags fuse3 2>/dev/null)
FUSE_LIBS := $(shell pkg-config --libs fuse3 2>/dev/null)
FUSE_MISSING_MSG := libfuse3 not found by pkg-config. Install libfuse3 and its development headers
endif

# libsodium - SHA-256 + Ed25519 for session signing (keygen/sign/verify)
# pkg-config pattern like FUSE above
SODIUM_CFLAGS := $(shell pkg-config --cflags libsodium 2>/dev/null)
SODIUM_LIBS := $(shell pkg-config --libs libsodium 2>/dev/null)
SODIUM_MISSING_MSG := libsodium not found by pkg-config. Install libsodium and its development headers

# ncurses - prismafs-tui session browser (not for main binary)
NCURSES_CFLAGS := $(shell pkg-config --cflags ncurses 2>/dev/null)
NCURSES_LIBS := $(shell pkg-config --libs ncurses 2>/dev/null)
ifeq ($(NCURSES_LIBS),)
NCURSES_LIBS := -lncurses
endif
NCURSES_MISSING_MSG := ncurses development headers not found. Install ncurses (e.g. libncurses-dev / ncurses-devel)

# binary name
TARGET = prismafs
TUI_TARGET = prismafs-tui

# source files - tui.c has own main(), it builds on its own as prismafs-tui
SRC = $(filter-out src/tui.c,$(wildcard src/*.c))
TUI_SRC = src/tui.c src/layers.c src/diff.c src/export.c src/discard.c

# install dirs
PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
MANDIR ?= $(PREFIX)/share/man/man1


# man page name
MANPAGE = man/prismafs.1

# default target: Build the binary
all: $(TARGET)

# rule to compile the binary
$(TARGET): $(SRC)
	@if [ -z "$(FUSE_LIBS)" ]; then \
		echo "Error: $(FUSE_MISSING_MSG)" >&2; \
		exit 1; \
	fi
	@if [ -z "$(SODIUM_LIBS)" ]; then \
		echo "Error: $(SODIUM_MISSING_MSG)" >&2; \
		exit 1; \
	fi
	$(CC) $(CFLAGS) $(FUSE_CFLAGS) $(SODIUM_CFLAGS) -o $(TARGET) $(SRC) $(FUSE_LIBS) $(SODIUM_LIBS)
	@echo "Build complete: $(TARGET)"

# install the binary and man page to the system path
install: $(TARGET) $(MANPAGE)
	@echo "Installing $(TARGET) to $(BINDIR)..."
	@mkdir -p $(BINDIR)
	@install -m 755 $(TARGET) $(BINDIR)/$(TARGET)
	@echo "Installing $(MANPAGE) to $(MANDIR)..."
	@mkdir -p $(MANDIR)
	@install -m 644 $(MANPAGE) $(MANDIR)/$(notdir $(MANPAGE))
	@echo "Installation complete."

# uninstall the binary and man page
uninstall:
	@echo "Removing $(TARGET) from $(BINDIR)..."
	@rm -f $(BINDIR)/$(TARGET)
	@echo "Removing $(MANPAGE) from $(MANDIR)..."
	@rm -f $(MANDIR)/$(notdir $(MANPAGE))
	@echo "Uninstallation complete."

# prismafs-tui - ncurses session browser. Separate target, not included in
# "all"/"install" to avoid hard ncurses dependency
tui: $(TUI_TARGET)

$(TUI_TARGET): $(TUI_SRC)
	@printf '#include <ncurses.h>\nint main(void){return 0;}\n' > /tmp/prismafs-tui-check.c; \
	if ! $(CC) $(NCURSES_CFLAGS) -o /tmp/prismafs-tui-check /tmp/prismafs-tui-check.c $(NCURSES_LIBS) >/dev/null 2>&1; then \
		rm -f /tmp/prismafs-tui-check.c /tmp/prismafs-tui-check; \
		echo "Error: $(NCURSES_MISSING_MSG)" >&2; \
		exit 1; \
	fi; \
	rm -f /tmp/prismafs-tui-check.c /tmp/prismafs-tui-check
	$(CC) $(CFLAGS) $(FUSE_CFLAGS) $(NCURSES_CFLAGS) -o $(TUI_TARGET) $(TUI_SRC) $(NCURSES_LIBS)
	@echo "Build complete: $(TUI_TARGET)"

install-tui: $(TUI_TARGET)
	@echo "Installing $(TUI_TARGET) to $(BINDIR)..."
	@mkdir -p $(BINDIR)
	@install -m 755 $(TUI_TARGET) $(BINDIR)/$(TUI_TARGET)
	@echo "Installation complete."

uninstall-tui:
	@echo "Removing $(TUI_TARGET) from $(BINDIR)..."
	@rm -f $(BINDIR)/$(TUI_TARGET)
	@echo "Uninstallation complete."

# clean up build artifacts
clean:
	rm -f $(TARGET) $(TARGET)-static-linux $(TUI_TARGET)
	@echo "Cleaned up build files."

# static-libfuse3 Linux build, avoid depending on the host libfuse3
# soname at runtime (glibc is dynamic, only libfuse3 static).
LIBFUSE3_STATIC ?= /usr/local/lib/libfuse3.a
SODIUM_STATIC ?= /usr/local/lib/libsodium.a

static-linux: $(SRC)
	$(CC) $(CFLAGS) $(shell pkg-config --cflags fuse3) $(shell pkg-config --cflags libsodium) -o $(TARGET)-static-linux $(SRC) $(LIBFUSE3_STATIC) $(SODIUM_STATIC) -pthread -ldl
	@echo "Build complete (static libfuse3 + libsodium): $(TARGET)-static-linux"

# run binary for testing
run: all
	@echo "Running $(TARGET)..."
	@./$(TARGET) -v