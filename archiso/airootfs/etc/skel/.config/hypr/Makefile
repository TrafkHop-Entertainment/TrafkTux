# Makefile fuer HyprlockGen
# Benutzung:  make          (baut ./HyprlockGen)
#             make clean    (loescht das Binary wieder)

CC      ?= gcc
CFLAGS  ?= -O2 -Wall -Wno-format-truncation
Pakete   = gdk-pixbuf-2.0

HyprlockGen: HyprlockGen.c
	$(CC) $(CFLAGS) -o $@ $< $(shell pkg-config --cflags --libs $(Pakete)) -lm

clean:
	rm -f HyprlockGen

.PHONY: clean
