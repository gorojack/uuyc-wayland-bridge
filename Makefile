PKGNAME := uuyc-wayland-bridge
VERSION := 0.1.1
ARCH    ?= $(shell dpkg --print-architecture 2>/dev/null || echo amd64)

CC              ?= gcc
PKG_CONFIG      ?= pkg-config
WAYLAND_SCANNER ?= wayland-scanner

PREFIX      ?= /usr
BINDIR      ?= $(PREFIX)/bin
LIBDIR      ?= $(PREFIX)/lib
SYSTEMD_SYS ?= $(PREFIX)/lib/systemd/system
SYSTEMD_USR ?= $(PREFIX)/lib/systemd/user

BUILDDIR := build
SO_DIR   := $(LIBDIR)/uuyc-wayland-bridge
SO_PATH  := $(SO_DIR)/libuuyc_dbus_fix.so

CFLAGS_COMMON := -O2 -Wall -Wextra
GLIB_CFLAGS   := $(shell $(PKG_CONFIG) --cflags gio-2.0 wayland-client)
GLIB_LIBS     := $(shell $(PKG_CONFIG) --libs gio-2.0 wayland-client) -lm

PROTO_XML := protocols/xdg-output-unstable-v1.xml
PROTO_H   := $(BUILDDIR)/xdg-output-client-protocol.h
PROTO_C   := $(BUILDDIR)/xdg-output-protocol.c

BRIDGE_BIN := $(BUILDDIR)/mutter-wayland-bridge
SHIM_SO    := $(BUILDDIR)/libuuyc_dbus_fix.so

.PHONY: all test install clean deb arch

all: $(BRIDGE_BIN) $(SHIM_SO)

$(BUILDDIR):
	mkdir -p $(BUILDDIR)

$(PROTO_H): $(PROTO_XML) | $(BUILDDIR)
	$(WAYLAND_SCANNER) client-header $< $@

$(PROTO_C): $(PROTO_XML) | $(BUILDDIR)
	$(WAYLAND_SCANNER) private-code $< $@

$(BRIDGE_BIN): src/bridge.c src/keymap.c src/keymap.h $(PROTO_C) $(PROTO_H) | $(BUILDDIR)
	$(CC) $(CFLAGS_COMMON) -I$(BUILDDIR) $(GLIB_CFLAGS) \
		-o $@ src/bridge.c src/keymap.c $(PROTO_C) $(GLIB_LIBS)

test: $(BUILDDIR)/test_keymap
	$(BUILDDIR)/test_keymap

$(BUILDDIR)/test_keymap: tests/test_keymap.c src/keymap.c src/keymap.h | $(BUILDDIR)
	$(CC) $(CFLAGS_COMMON) -Isrc -o $@ tests/test_keymap.c src/keymap.c

$(SHIM_SO): src/uuyc_dbus_fix.c | $(BUILDDIR)
	$(CC) $(CFLAGS_COMMON) -shared -fPIC \
		-DDEFAULT_PRELOAD_PATH='"$(SO_PATH)"' \
		-o $@ $< -ldl

install: all
	install -Dm755 $(BRIDGE_BIN) $(DESTDIR)$(BINDIR)/mutter-wayland-bridge
	install -Dm755 $(SHIM_SO) $(DESTDIR)$(SO_PATH)
	install -Dm644 systemd/uuyc-wayland-bridge.service $(DESTDIR)$(SYSTEMD_USR)/uuyc-wayland-bridge.service
	install -Dm644 systemd/10-wayland-bridge.conf $(DESTDIR)$(SYSTEMD_SYS)/uuyc.service.d/10-wayland-bridge.conf
	install -Dm644 LICENSE $(DESTDIR)$(PREFIX)/share/licenses/$(PKGNAME)/LICENSE

deb: all
	rm -rf $(BUILDDIR)/deb
	$(MAKE) install DESTDIR=$(abspath $(BUILDDIR)/deb) PREFIX=/usr
	mkdir -p $(BUILDDIR)/deb/DEBIAN
	chmod 755 $(BUILDDIR)/deb/DEBIAN
	sed -e 's/@VERSION@/$(VERSION)/g' -e 's/@ARCH@/$(ARCH)/g' packaging/debian/control > $(BUILDDIR)/deb/DEBIAN/control
	chmod 644 $(BUILDDIR)/deb/DEBIAN/control
	install -Dm755 packaging/debian/postinst $(BUILDDIR)/deb/DEBIAN/postinst
	install -Dm755 packaging/debian/postrm $(BUILDDIR)/deb/DEBIAN/postrm
	dpkg-deb --root-owner-group --build $(BUILDDIR)/deb $(BUILDDIR)/$(PKGNAME)_$(VERSION)_$(ARCH).deb

arch:
	mkdir -p $(BUILDDIR)/arch
	cp packaging/arch/* $(BUILDDIR)/arch/
	tar --exclude='./build' --exclude='./.git' --transform='s,^\.,mutter-wayland-bridge,' -czf $(BUILDDIR)/arch/$(PKGNAME)-$(VERSION).tar.gz .
	cd $(BUILDDIR)/arch && makepkg -f

clean:
	rm -rf $(BUILDDIR)
