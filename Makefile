INSTALL = install
CFLAGS = -std=c11 -Wall -Wextra -Wpedantic -Wconversion -g
PYTHON ?= python3
LFLAGS =
OBJS = charmap.o huffpuff.o

prefix = /usr/local
datarootdir = $(prefix)/share
datadir = $(datarootdir)
exec_prefix = $(prefix)
bindir = $(exec_prefix)/bin
infodir = $(datarootdir)/info
mandir = $(datarootdir)/man
docbookxsldir = /sw/share/xml/xsl/docbook-xsl

huffpuff: $(OBJS)
	$(CC) $(LFLAGS) $(OBJS) -o huffpuff

$(OBJS): charmap.h
huffpuff.o: huffpuff.h

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

test: huffpuff
	$(PYTHON) tests/test_huffpuff.py

install: huffpuff
	$(INSTALL) -m 0755 huffpuff $(bindir)
	$(INSTALL) -m 0444 huffpuff.1 $(mandir)/man1

doc: huffpuff-refentry.docbook
	xsltproc $(docbookxsldir)/manpages/docbook.xsl $<
	xsltproc $(docbookxsldir)/html/docbook.xsl $< > doc/index.html

clean:
	rm -f $(OBJS) huffpuff huffpuff.exe

.PHONY: test clean install
