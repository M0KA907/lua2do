CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra
PROGRAM ?= lua2do
prefix ?= $(HOME)/.local
bindir ?= $(prefix)/bin

HOST_SOURCES := src/cli.c src/frontend.c src/numeric.c src/codegen.c
HOST_HEADERS := src/frontend.h src/numeric.h src/codegen.h src/multiply.inc

.PHONY: all install clean
.DELETE_ON_ERROR:
all: $(PROGRAM)

$(PROGRAM): $(HOST_SOURCES) $(HOST_HEADERS) Makefile
	$(CC) $(CPPFLAGS) $(CFLAGS) -std=c99 $(LDFLAGS) -o "$@" $(HOST_SOURCES) $(LDLIBS)

install: $(PROGRAM)
	install -D -m 755 -- "$(PROGRAM)" "$(DESTDIR)$(bindir)/lua2do"

clean:
	$(RM) -- "$(PROGRAM)"
