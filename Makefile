# PulseGuard — build file
#
# Target build (the real one) uses the QNX SDP 8.0 cross-compiler:
#
#     source ~/qnx800/qnxsdp-env.sh     # puts qcc on PATH
#     make                              # produces ./pulseguard
#
# Host build (off-target logic tests only — NOT a runnable monitor):
#
#     make host-check                   # gcc syntax pass + smoke test

# ---------------------------------------------------------------------
# QNX target build
# ---------------------------------------------------------------------
QNX_ARCH    ?= gcc_ntox86_64
CC          := qcc
CFLAGS      := -V$(QNX_ARCH) -Wall -Wextra -O2 -g -Iinclude
LDFLAGS     := -V$(QNX_ARCH)

SRC := src/main.c src/monitor.c src/sensors.c src/resmgr.c \
       src/watchdog.c src/fault.c src/vitals.c src/stats.c \
       src/timeutil.c
OBJ := $(SRC:.c=.o)
HDR := include/pulseguard.h include/vitals.h include/stats.h \
       include/timeutil.h

pulseguard: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $(OBJ)

%.o: %.c $(HDR)
	$(CC) $(CFLAGS) -c $< -o $@

# ---------------------------------------------------------------------
# Host-side sanity pass (no SDP required)
# ---------------------------------------------------------------------
HOST_CC     := gcc
HOST_CFLAGS := -std=c99 -Wall -Wextra -Iinclude

host-check:
	$(HOST_CC) $(HOST_CFLAGS) -fsyntax-only $(SRC) tests/host_smoke.c
	$(HOST_CC) $(HOST_CFLAGS) tests/host_smoke.c \
	    src/vitals.c src/stats.c src/timeutil.c -o tests/host_smoke
	./tests/host_smoke

clean:
	rm -f $(OBJ) pulseguard tests/host_smoke

.PHONY: host-check clean
