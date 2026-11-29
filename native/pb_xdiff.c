/*
 * In-process line diff for the blame prototype, built on Git's own xdiff.
 *
 * Reproduces what `git diff --diff-algorithm=myers --indent-heuristic
 * --unified=0` computes for two blobs: Git's xdi_diff() trims the common
 * tail when ctxlen is zero, then calls xdl_diff(). Hunks are returned as
 * zero-based (old_start, old_count, new_start, new_count) quadruples.
 *
 * Called through ctypes, which releases the GIL for the duration of the call,
 * so several threads can diff concurrently.
 */
#include "git-compat-util.h"
#include "xdiff.h"

typedef struct {
	long *data;
	long len;
	long cap;
	int failed;
} hunks_t;

static int collect(long a, long ac, long b, long bc, void *priv)
{
	hunks_t *h = priv;
	if (h->len + 4 > h->cap) {
		long cap = h->cap ? h->cap * 2 : 64;
		long *grown = realloc(h->data, cap * sizeof(long));
		if (!grown) {
			h->failed = 1;
			return -1;
		}
		h->data = grown;
		h->cap = cap;
	}
	h->data[h->len++] = a;
	h->data[h->len++] = ac;
	h->data[h->len++] = b;
	h->data[h->len++] = bc;
	return 0;
}

/* Copied from Git v2.54.0 xdiff-interface.c (GPLv2), unchanged in effect. */
static void trim_common_tail(mmfile_t *a, mmfile_t *b)
{
	const int blk = 1024;
	long trimmed = 0, recovered = 0;
	char *ap = a->size ? a->ptr + a->size : a->ptr;
	char *bp = b->size ? b->ptr + b->size : b->ptr;
	long smaller = (a->size < b->size) ? a->size : b->size;

	while (blk + trimmed <= smaller && !memcmp(ap - blk, bp - blk, blk)) {
		trimmed += blk;
		ap -= blk;
		bp -= blk;
	}

	while (recovered < trimmed)
		if (ap[recovered++] == '\n')
			break;
	a->size -= trimmed - recovered;
	b->size -= trimmed - recovered;
}

/*
 * Returns 0 and stores a malloc'd array of 4*count longs in *out (free with
 * pb_free), or -1 on failure. flags are xpparam_t flags.
 */
int pb_diff(const char *old_ptr, long old_size, const char *new_ptr, long new_size,
	    unsigned long flags, long **out, long *count)
{
	mmfile_t a = { (char *)old_ptr, old_size };
	mmfile_t b = { (char *)new_ptr, new_size };
	xpparam_t xpp;
	xdemitconf_t xecfg;
	xdemitcb_t ecb;
	hunks_t h = { NULL, 0, 0, 0 };

	memset(&xpp, 0, sizeof(xpp));
	memset(&xecfg, 0, sizeof(xecfg));
	memset(&ecb, 0, sizeof(ecb));
	xpp.flags = flags;
	xecfg.ctxlen = 0;
	xecfg.interhunkctxlen = 0;
	xecfg.hunk_func = collect;
	ecb.priv = &h;

	trim_common_tail(&a, &b);
	if (xdl_diff(&a, &b, &xpp, &xecfg, &ecb) < 0 || h.failed) {
		free(h.data);
		return -1;
	}
	*out = h.data;
	*count = h.len / 4;
	return 0;
}

void pb_free(long *data)
{
	free(data);
}

unsigned long pb_flag_indent_heuristic(void)
{
	return XDF_INDENT_HEURISTIC;
}
