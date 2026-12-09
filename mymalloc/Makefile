CC ?= gcc
CFLAGS ?= -O2 -g -Wall -Wextra -std=gnu11
CPPFLAGS += -Isrc
LDLIBS += -pthread

SOURCES = src/mymalloc.c src/myfree.c
HEADERS = src/libmymalloc.h
LIBRARY = libmymalloc.so
BENCH_LIB = libbenchmarkmalloc.so

.PHONY: all clean

all: $(LIBRARY) $(BENCH_LIB)

$(LIBRARY): $(SOURCES) $(HEADERS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -fno-builtin -fPIC -shared $(SOURCES) $(LDLIBS) -o $@

$(BENCH_LIB): tests/benchmark.c $(HEADERS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -fno-builtin -fPIC -shared tests/benchmark.c $(LDLIBS) -o $@

clean:
	rm -f $(LIBRARY) $(BENCH_LIB)