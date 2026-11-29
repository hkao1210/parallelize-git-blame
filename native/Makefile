CC ?= cc
CFLAGS ?= -std=c11 -O3 -Wall -Wextra -Werror=implicit-function-declaration
CPPFLAGS += -Ishim -Ivendor/xdiff
LDFLAGS ?=
LDLIBS += -lpthread -lz

XDIFF_SRCS = \
	vendor/xdiff/xdiffi.c \
	vendor/xdiff/xprepare.c \
	vendor/xdiff/xutils.c \
	vendor/xdiff/xemit.c \
	vendor/xdiff/xpatience.c \
	vendor/xdiff/xhistogram.c

BLAME_SRCS = \
	pb_blame.c \
	pb_intervals.c \
	pb_git_subproc.c \
	pb_git_native.c \
	pb_xdiff.c \
	$(XDIFF_SRCS)

all: pb_blame

pb_blame: $(BLAME_SRCS) pb_git.h pb_intervals.h pb_pool.h pb_xdiff.h shim/git-compat-util.h
	$(CC) $(CFLAGS) $(CPPFLAGS) $(LDFLAGS) -o $@ $(BLAME_SRCS) $(LDLIBS)

test_intervals: test_intervals.c pb_intervals.c pb_intervals.h
	$(CC) $(CFLAGS) $(CPPFLAGS) $(LDFLAGS) -o $@ test_intervals.c pb_intervals.c

test: test_intervals
	./test_intervals

clean:
	rm -f pb_blame test_intervals

.PHONY: all test clean
