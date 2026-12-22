# pstree: psmisc's pstree ported to macOS

UPSTREAM_VERSION = 23.7
UPSTREAM_COMMIT  = f3b51bd
VERSION          = $(UPSTREAM_VERSION)+git.$(UPSTREAM_COMMIT)

PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
MANDIR ?= $(PREFIX)/share/man/man1

CC     ?= cc
CFLAGS ?= -O2 -g
CFLAGS += -std=gnu99 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare
CPPFLAGS += -DVERSION='"$(VERSION)"'
LDLIBS  = -lncurses -framework AppKit

pstree: pstree.c apps.m apps.h comm.h i18n.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ pstree.c apps.m $(LDLIBS)

test: pstree
	./tests/run.sh ./pstree
	./tests/hide-apple.sh ./pstree

install: pstree
	install -d $(DESTDIR)$(BINDIR) $(DESTDIR)$(MANDIR)
	install -m 755 pstree $(DESTDIR)$(BINDIR)/pstree
	install -m 644 pstree.1 $(DESTDIR)$(MANDIR)/pstree.1

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/pstree $(DESTDIR)$(MANDIR)/pstree.1

clean:
	rm -rf pstree pstree.dSYM

.PHONY: test install uninstall clean
