# FLExplorer - plain old Makefile
#
#   make                   build ./flexplorer
#   make run [DIR=path]    build and run
#   make install           install program, menu entry, icons (use sudo)
#   make uninstall         remove everything 'install' put there (use sudo)
#   make test              offline checks: S3 signing vs botocore, Azure
#                          signing vs a reference, helpers
#   make test-gui          run every feature inside the app against a fake
#                          S3 server (needs a display; a window opens)
#   make test-live         run the backend test against S3/Azure servers
#                          (see tests/README.md for the environment variables)
#   make clean             remove objects and binaries
#   make icons             regenerate PNG icons + embedded icon from the SVG
#   make help              list targets
#
# Override like:  make PREFIX=$HOME/.local install   (per-user, no sudo)
#                 make DESTDIR=/tmp/pkg install      (staged, for packaging)

PROG        = flexplorer
VERSION     = 1.0.0
PREFIX     ?= /usr/local
BINDIR     ?= $(PREFIX)/bin
DATADIR    ?= $(PREFIX)/share
APPDIR     ?= $(DATADIR)/applications
ICONDIR    ?= $(DATADIR)/icons/hicolor
DOCDIR     ?= $(DATADIR)/doc/$(PROG)

CXX        ?= g++
FLTK_CONFIG ?= fltk-config
PKG_CONFIG ?= pkg-config
INSTALL    ?= install

CXXFLAGS   ?= -O2
CXXFLAGS   += -std=c++17 -Wall -Wextra -Wno-unused-parameter -pthread
CPPFLAGS   += -DFLEX_VERSION=\"$(VERSION)\" \
              $(shell $(FLTK_CONFIG) --use-images --cxxflags) \
              $(shell $(PKG_CONFIG) --cflags libcurl libssl libcrypto libxml-2.0 pangocairo)
LDLIBS     += $(shell $(FLTK_CONFIG) --use-images --ldflags) \
              $(shell $(PKG_CONFIG) --libs libcurl libssl libcrypto libxml-2.0 pangocairo) -ldl -pthread

# The storage code (no FLTK) is shared with the backend test program.
CORE = src/util.cpp src/http.cpp src/local.cpp src/s3.cpp src/azure.cpp src/mime.cpp
GUI  = src/main.cpp src/ui.cpp src/pane.cpp src/panel.cpp src/sites.cpp src/engine.cpp src/textfix.cpp
SRCS = $(GUI) $(CORE)
OBJS = $(SRCS:src/%.cpp=obj/%.o)
CORE_OBJS = $(CORE:src/%.cpp=obj/%.o)
DEPS = $(OBJS:.o=.d) obj/backend_test.d

ICON_SIZES = 16 24 32 48 64 128 256

.PHONY: all run install uninstall clean icons help test test-gui test-live

all: $(PROG)

$(PROG): $(OBJS)
	$(CXX) $(LDFLAGS) -o $@ $^ $(LDLIBS)

obj/%.o: src/%.cpp | obj
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c -o $@ $<

obj/backend_test.o: tests/backend_test.cpp | obj
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) -MMD -MP -c -o $@ $<

obj:
	mkdir -p obj

run: $(PROG)
	./$(PROG) $(DIR)

tests/backend_test: obj/backend_test.o $(CORE_OBJS)
	$(CXX) $(LDFLAGS) -o $@ $^ $(LDLIBS)

test: $(PROG) tests/backend_test
	./tests/backend_test --offline
	python3 tests/sigv4_test.py ./$(PROG)

$(PROG)-selftest: $(SRCS) $(wildcard src/*.h) tests/selftest.inc
	$(CXX) $(CPPFLAGS) -DFLEX_SELFTEST $(CXXFLAGS) $(LDFLAGS) -o $@ $(SRCS) $(LDLIBS)

test-gui: $(PROG)-selftest
	sh tests/gui_test.sh ./$(PROG)-selftest

test-live: tests/backend_test
	./tests/backend_test --live

define refresh_caches
	@if [ -z "$(DESTDIR)" ]; then \
		command -v update-desktop-database >/dev/null && update-desktop-database -q $(APPDIR) || true; \
		command -v gtk-update-icon-cache >/dev/null && gtk-update-icon-cache -q -t -f $(ICONDIR) 2>/dev/null || true; \
		touch $(APPDIR) 2>/dev/null || true; \
	fi
endef

install: $(PROG)
	$(INSTALL) -Dm755 $(PROG) $(DESTDIR)$(BINDIR)/$(PROG)
	$(INSTALL) -Dm644 data/$(PROG).desktop $(DESTDIR)$(APPDIR)/$(PROG).desktop
	$(INSTALL) -Dm644 data/icons/$(PROG).svg $(DESTDIR)$(ICONDIR)/scalable/apps/$(PROG).svg
	for s in $(ICON_SIZES); do \
		$(INSTALL) -Dm644 data/icons/$(PROG)-$$s.png $(DESTDIR)$(ICONDIR)/$${s}x$${s}/apps/$(PROG).png || exit 1; \
	done
	$(INSTALL) -Dm644 README.md $(DESTDIR)$(DOCDIR)/README.md
	$(refresh_caches)
	@echo
	@echo "Installed. FLExplorer is now in the menu (Internet / Network)."

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/$(PROG)
	rm -f $(DESTDIR)$(APPDIR)/$(PROG).desktop
	rm -f $(DESTDIR)$(ICONDIR)/scalable/apps/$(PROG).svg
	for s in $(ICON_SIZES); do rm -f $(DESTDIR)$(ICONDIR)/$${s}x$${s}/apps/$(PROG).png; done
	rm -f $(DESTDIR)$(DOCDIR)/README.md
	-rmdir $(DESTDIR)$(DOCDIR) 2>/dev/null
	$(refresh_caches)
	@echo "Uninstalled $(PROG) from $(DESTDIR)$(PREFIX)"

clean:
	rm -f obj/*.o obj/*.d $(PROG) $(PROG)-selftest tests/backend_test
	-rmdir obj 2>/dev/null

# Maintainer target: needs ImageMagick and python3. The results are committed,
# so normal builds and installs don't need these tools.
icons: data/icons/$(PROG).svg
	for s in $(ICON_SIZES); do \
		convert -background none -density $$((s * 2 * 96 / 128)) $< -resize $${s}x$${s} \
			PNG32:data/icons/$(PROG)-$$s.png || exit 1; \
	done
	python3 tools/embed.py data/icons/$(PROG)-64.png src/icon_data.h kIconPng

help:
	@sed -n '3,19p' Makefile | sed 's/^# \{0,1\}//'

-include $(DEPS)
