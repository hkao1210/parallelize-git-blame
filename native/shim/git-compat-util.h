/*
 * Minimal stand-in for Git's git-compat-util.h: only what vendored xdiff
 * (Git v2.54.0, see vendor/manifest.json) needs to compile standalone.
 */
#ifndef PB_GIT_COMPAT_UTIL_H
#define PB_GIT_COMPAT_UTIL_H

#include <ctype.h>
#include <limits.h>
#include <regex.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UNUSED __attribute__((unused))

/* Git's x*alloc never return NULL for zero sizes; xdiff checks for NULL. */
static inline void *xmalloc(size_t size) { return malloc(size ? size : 1); }
static inline void *xcalloc(size_t n, size_t size) { return calloc(n ? n : 1, size ? size : 1); }
static inline void *xrealloc(void *ptr, size_t size) { return realloc(ptr, size ? size : 1); }

#define signed_add_overflows(a, b) \
	((b) > 0 ? (a) > LONG_MAX - (b) : (a) < LONG_MIN - (b))

#define BUG(msg) do { \
	fprintf(stderr, "BUG: %s:%d: %s\n", __FILE__, __LINE__, (msg)); \
	abort(); \
} while (0)

/* Only reached with -I<regex>, which this prototype never passes. */
static inline int regexec_buf(const regex_t *preg, const char *buf, size_t size,
			      size_t nmatch, regmatch_t pmatch[], int eflags)
{
	pmatch[0].rm_so = 0;
	pmatch[0].rm_eo = size;
	return regexec(preg, buf, nmatch, pmatch, eflags | REG_STARTEND);
}

#endif
