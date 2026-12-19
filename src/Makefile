CC ?= cc
CPPFLAGS += -D_GNU_SOURCE
CFLAGS ?= -O2 -g
CFLAGS += -std=c17 -Wall -Wextra -Wpedantic
OBJECTS = main.o process.o monitor.o policy.o log.o

.PHONY: all test clean
all: watchdog demo/worker

watchdog: $(OBJECTS)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(OBJECTS): watchdog.h

demo/worker: demo/worker.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

tests/unit: tests/unit.c monitor.o policy.o log.o process.o watchdog.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -I. -o $@ tests/unit.c monitor.o policy.o log.o process.o -Wl,--wrap=write -Wl,--wrap=renameat $(LDLIBS)

tests/wakeup: tests/wakeup.c $(OBJECTS)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/wakeup.c $(OBJECTS) -Wl,--wrap=poll $(LDLIBS)

test: all tests/unit tests/wakeup
	python3 tests/run.py

clean:
	rm -f watchdog $(OBJECTS) demo/worker tests/unit tests/wakeup
