# SPDX-License-Identifier: MIT
PREFIX ?= /usr/local
CFLAGS ?= -O3

BINDIR = $(DESTDIR)$(PREFIX)/bin
MANDIR = $(DESTDIR)$(PREFIX)/share/man/man1
LOCALEDIR = $(PREFIX)/share/locale
LINGUAS = fr

ALL_CFLAGS = -std=gnu99 -Wall -Wextra -DLOCALEDIR='"$(LOCALEDIR)"' $(CPPFLAGS) $(CFLAGS)
# -lrt: clock_gettime on glibc older than 2.17
LIBS = -pthread $(LDFLAGS) -lm -lrt

linsat: linsat.c
	$(CC) $(ALL_CFLAGS) linsat.c -o $@ $(LIBS)

# one file that does not depend on the distribution's libraries
static:
	$(MAKE) -B linsat LDFLAGS="$(LDFLAGS) -static -s"

check: test.c linsat.c
	$(CC) $(ALL_CFLAGS) test.c -o linsat-test $(LIBS)
	./linsat-test

# refresh the translations after changing a message (needs gettext)
pot:
	xgettext -L C -k_ -kN_ --from-code=UTF-8 --package-name=linsat -o po/linsat.pot linsat.c
	for l in $(LINGUAS); do msgmerge -q -U --backup=none po/$$l.po po/linsat.pot; done

# translations are optional: without msgfmt, linsat speaks English
install: linsat
	install -d $(BINDIR) $(MANDIR)
	install -m 755 linsat $(BINDIR)/linsat
	install -m 644 linsat.1 $(MANDIR)/linsat.1
	if command -v msgfmt >/dev/null; then for l in $(LINGUAS); do \
		d=$(DESTDIR)$(LOCALEDIR)/$$l/LC_MESSAGES; \
		install -d $$d && msgfmt -c -o $$d/linsat.mo po/$$l.po || exit 1; \
	done; fi

uninstall:
	rm -f $(BINDIR)/linsat $(MANDIR)/linsat.1
	for l in $(LINGUAS); do rm -f $(DESTDIR)$(LOCALEDIR)/$$l/LC_MESSAGES/linsat.mo; done

clean:
	rm -f linsat linsat-test

.PHONY: static check pot install uninstall clean
