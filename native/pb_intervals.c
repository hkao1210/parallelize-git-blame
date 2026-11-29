#include "pb_intervals.h"

#include <stdlib.h>
#include <string.h>

void pb_summary_init(pb_summary_t *s, int32_t out_lines)
{
    s->segs = NULL;
    s->count = 0;
    s->cap = 0;
    s->out_lines = out_lines;
    s->has_surviving = 0;
}

void pb_summary_free(pb_summary_t *s)
{
    free(s->segs);
    s->segs = NULL;
    s->count = 0;
    s->cap = 0;
    s->out_lines = 0;
    s->has_surviving = 0;
}

int pb_summary_push(pb_summary_t *s, pb_seg_t seg)
{
    if (seg.len <= 0)
        return 0;
    if (s->count > 0) {
        pb_seg_t *prev = &s->segs[s->count - 1];
        if (prev->commit_idx == seg.commit_idx &&
            prev->out_start + prev->len == seg.out_start &&
            prev->src_start + prev->len == seg.src_start) {
            prev->len += seg.len;
            return 0;
        }
    }
    if (s->count == s->cap) {
        size_t new_cap = s->cap ? s->cap * 2 : 16;
        pb_seg_t *grown = realloc(s->segs, new_cap * sizeof(pb_seg_t));
        if (!grown)
            return -1;
        s->segs = grown;
        s->cap = new_cap;
    }
    s->segs[s->count++] = seg;
    if (seg.commit_idx < 0)
        s->has_surviving = 1;
    return 0;
}

int pb_summary_identity(pb_summary_t *s, int32_t lines)
{
    pb_summary_init(s, lines);
    if (lines > 0) {
        pb_seg_t seg = { 0, lines, -1, 0 };
        if (pb_summary_push(s, seg) < 0) {
            pb_summary_free(s);
            return -1;
        }
    }
    return 0;
}

int pb_summary_terminal(pb_summary_t *s, int32_t lines, int32_t commit_idx)
{
    pb_summary_init(s, lines);
    if (lines > 0) {
        pb_seg_t seg = { 0, lines, commit_idx, 1 };
        if (pb_summary_push(s, seg) < 0) {
            pb_summary_free(s);
            return -1;
        }
    }
    return 0;
}

int pb_summary_from_hunks(pb_summary_t *s, const long *hunks, long hunk_count,
                          int32_t old_lines, int32_t new_lines, int32_t commit_idx)
{
    pb_summary_init(s, new_lines);
    int32_t old_pos = 0;
    int32_t new_pos = 0;

    for (long k = 0; k < hunk_count; k++) {
        int32_t a = (int32_t)hunks[4 * k + 0];
        int32_t ac = (int32_t)hunks[4 * k + 1];
        int32_t b = (int32_t)hunks[4 * k + 2];
        int32_t bc = (int32_t)hunks[4 * k + 3];

        if (a < old_pos || b < new_pos || (a - old_pos) != (b - new_pos)) {
            pb_summary_free(s);
            return -1;
        }
        if (a > old_pos) {
            pb_seg_t same = { new_pos, a - old_pos, -1, old_pos };
            if (pb_summary_push(s, same) < 0) {
                pb_summary_free(s);
                return -1;
            }
        }
        if (bc > 0) {
            pb_seg_t added = { b, bc, commit_idx, b + 1 };
            if (pb_summary_push(s, added) < 0) {
                pb_summary_free(s);
                return -1;
            }
        }
        old_pos = a + ac;
        new_pos = b + bc;
    }

    int32_t tail = old_lines - old_pos;
    if (tail < 0 || tail != (new_lines - new_pos)) {
        pb_summary_free(s);
        return -1;
    }
    if (tail > 0) {
        pb_seg_t same = { new_pos, tail, -1, old_pos };
        if (pb_summary_push(s, same) < 0) {
            pb_summary_free(s);
            return -1;
        }
    }
    return 0;
}

static size_t find_older_segment(const pb_summary_t *older, int32_t pos, size_t hint)
{
    if (hint < older->count) {
        const pb_seg_t *h = &older->segs[hint];
        if (pos >= h->out_start) {
            while (hint < older->count) {
                const pb_seg_t *cur = &older->segs[hint];
                if (pos < cur->out_start + cur->len)
                    return (pos >= cur->out_start) ? hint : (size_t)-1;
                hint++;
            }
            return (size_t)-1;
        }
    }
    size_t lo = 0;
    size_t hi = older->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const pb_seg_t *m = &older->segs[mid];
        if (pos < m->out_start)
            hi = mid;
        else if (pos >= m->out_start + m->len)
            lo = mid + 1;
        else
            return mid;
    }
    return (size_t)-1;
}

int pb_compose(pb_summary_t *out, const pb_summary_t *older, const pb_summary_t *newer)
{
    pb_summary_init(out, newer->out_lines);
    size_t j = 0;

    for (size_t i = 0; i < newer->count; i++) {
        pb_seg_t seg = newer->segs[i];
        if (seg.commit_idx >= 0) {
            if (pb_summary_push(out, seg) < 0) {
                pb_summary_free(out);
                return -1;
            }
            continue;
        }
        int32_t cur_out = seg.out_start;
        int32_t cur_src = seg.src_start;
        int32_t rem = seg.len;
        while (rem > 0) {
            size_t found = find_older_segment(older, cur_src, j);
            if (found == (size_t)-1) {
                pb_summary_free(out);
                return -1;
            }
            j = found;
            const pb_seg_t *o = &older->segs[j];
            int32_t offset = cur_src - o->out_start;
            int32_t avail = o->len - offset;
            int32_t take = (rem < avail) ? rem : avail;
            pb_seg_t mapped = { cur_out, take, o->commit_idx, o->src_start + offset };
            if (pb_summary_push(out, mapped) < 0) {
                pb_summary_free(out);
                return -1;
            }
            cur_out += take;
            cur_src += take;
            rem -= take;
        }
    }
    if (out->out_lines != newer->out_lines) {
        pb_summary_free(out);
        return -1;
    }
    return 0;
}

int32_t pb_line_count(const char *data, size_t len)
{
    if (len == 0)
        return 0;
    int32_t count = 0;
    const char *p = data;
    size_t rem = len;
    while (rem > 0) {
        const char *nl = memchr(p, '\n', rem);
        if (!nl)
            break;
        count++;
        size_t step = (size_t)(nl - p) + 1;
        p += step;
        rem -= step;
    }
    if (data[len - 1] != '\n')
        count++;
    return count;
}
