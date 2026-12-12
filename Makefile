# SPDX-License-Identifier: GPL-3.0-or-later
PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
CFLAGS ?= -O2
WARNFLAGS = -std=c99 -Wall -Wextra -Wpedantic
OBJ = util.o recipe.o db.o install.o main.o

all: pkg

pkg: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $(OBJ)

.c.o:
	$(CC) $(WARNFLAGS) $(CFLAGS) -c $<

$(OBJ): pkg.h

install: pkg
	mkdir -p $(DESTDIR)$(BINDIR)
	cp pkg $(DESTDIR)$(BINDIR)/pkg
	chmod 755 $(DESTDIR)$(BINDIR)/pkg

tests/run: tests/run.c
	$(CC) $(WARNFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/run.c

test: pkg tests/run
	tests/run ./pkg

clean:
	rm -f pkg $(OBJ) tests/run

.PHONY: all install test clean
