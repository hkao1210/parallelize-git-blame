#include "pb_intervals.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t rng_state = 8112026ULL;

static uint32_t rng_next(void)
{
    rng_state = rng_state * 6364136223846793005ULL + 1442695040888963407ULL;
    return (uint32_t)(rng_state >> 32);
}

static uint32_t rng_range(uint32_t bound)
{
    return bound ? (rng_next() % bound) : 0;
}

typedef struct {
    int32_t commit_idx;
    int32_t src_line;
} dense_entry_t;

static void expand_dense(const pb_summary_t *s, dense_entry_t *out)
{
    int32_t pos = 0;
    for (size_t i = 0; i < s->count; i++) {
        const pb_seg_t *seg = &s->segs[i];
        assert(seg->out_start == pos);
        assert(seg->len > 0);
        for (int32_t k = 0; k < seg->len; k++) {
            out[pos + k].commit_idx = seg->commit_idx;
            out[pos + k].src_line = seg->src_start + k;
        }
        pos += seg->len;
    }
    assert(pos == s->out_lines);
}

static void assert_summaries_equal(const pb_summary_t *a, const pb_summary_t *b)
{
    assert(a->out_lines == b->out_lines);
    assert(a->has_surviving == b->has_surviving);
    assert(a->count == b->count);
    for (size_t i = 0; i < a->count; i++) {
        assert(a->segs[i].out_start == b->segs[i].out_start);
        assert(a->segs[i].len == b->segs[i].len);
        assert(a->segs[i].commit_idx == b->segs[i].commit_idx);
        assert(a->segs[i].src_start == b->segs[i].src_start);
    }
    dense_entry_t *da = a->out_lines ? calloc((size_t)a->out_lines, sizeof(dense_entry_t)) : NULL;
    dense_entry_t *db = b->out_lines ? calloc((size_t)b->out_lines, sizeof(dense_entry_t)) : NULL;
    expand_dense(a, da);
    expand_dense(b, db);
    for (int32_t i = 0; i < a->out_lines; i++) {
        assert(da[i].commit_idx == db[i].commit_idx);
        assert(da[i].src_line == db[i].src_line);
    }
    free(da);
    free(db);
}

static void random_arbitrary_summary(pb_summary_t *s, int32_t older_lines, int32_t newer_lines, int32_t tag)
{
    pb_summary_init(s, newer_lines);
    for (int32_t i = 0; i < newer_lines; i++) {
        if (older_lines > 0 && rng_range(10) < 7) {
            pb_seg_t seg = { i, 1, -1, (int32_t)rng_range((uint32_t)older_lines) };
            assert(pb_summary_push(s, seg) == 0);
        } else {
            pb_seg_t seg = { i, 1, tag, i + 1 };
            assert(pb_summary_push(s, seg) == 0);
        }
    }
}

static void random_monotonic_summary(pb_summary_t *s, int32_t older_lines, int32_t newer_lines, int32_t tag)
{
    pb_summary_init(s, newer_lines);
    int32_t old_pos = 0;
    int32_t new_pos = 0;
    while (new_pos < newer_lines) {
        int32_t rem_new = newer_lines - new_pos;
        int32_t rem_old = older_lines - old_pos;
        if (rem_old > 0 && rng_range(10) < 6) {
            int32_t max_take = rem_new < rem_old ? rem_new : rem_old;
            int32_t take = 1 + (int32_t)rng_range((uint32_t)max_take);
            pb_seg_t seg = { new_pos, take, -1, old_pos };
            assert(pb_summary_push(s, seg) == 0);
            old_pos += take;
            new_pos += take;
        } else {
            int32_t take = 1 + (int32_t)rng_range((uint32_t)rem_new);
            pb_seg_t seg = { new_pos, take, tag, new_pos + 1 };
            assert(pb_summary_push(s, seg) == 0);
            new_pos += take;
            if (rem_old > 0)
                old_pos += (int32_t)rng_range((uint32_t)(rem_old + 1));
        }
    }
}

static void test_algebra_triples(void)
{
    for (int trial = 0; trial < 1000; trial++) {
        int32_t sizes[4];
        for (int i = 0; i < 4; i++)
            sizes[i] = (int32_t)rng_range(24);
        pb_summary_t a, b, c;
        if (trial % 2 == 0) {
            random_arbitrary_summary(&a, sizes[0], sizes[1], 1);
            random_arbitrary_summary(&b, sizes[1], sizes[2], 2);
            random_arbitrary_summary(&c, sizes[2], sizes[3], 3);
        } else {
            random_monotonic_summary(&a, sizes[0], sizes[1], 1);
            random_monotonic_summary(&b, sizes[1], sizes[2], 2);
            random_monotonic_summary(&c, sizes[2], sizes[3], 3);
        }

        pb_summary_t bc, abc_right, ab, abc_left;
        assert(pb_compose(&bc, &b, &c) == 0);
        assert(pb_compose(&abc_right, &a, &bc) == 0);
        assert(pb_compose(&ab, &a, &b) == 0);
        assert(pb_compose(&abc_left, &ab, &c) == 0);
        assert_summaries_equal(&abc_left, &abc_right);

        pb_summary_t id0, id1, left_id, right_id;
        assert(pb_summary_identity(&id0, sizes[0]) == 0);
        assert(pb_summary_identity(&id1, sizes[1]) == 0);
        assert(pb_compose(&left_id, &id0, &a) == 0);
        assert(pb_compose(&right_id, &a, &id1) == 0);
        assert_summaries_equal(&left_id, &a);
        assert_summaries_equal(&right_id, &a);

        pb_summary_t term, term_res;
        assert(pb_summary_terminal(&term, sizes[0], 99) == 0);
        assert(pb_compose(&term_res, &a, &term) == 0);
        assert_summaries_equal(&term_res, &term);
        assert(!term_res.has_surviving);

        pb_summary_free(&a);
        pb_summary_free(&b);
        pb_summary_free(&c);
        pb_summary_free(&bc);
        pb_summary_free(&abc_right);
        pb_summary_free(&ab);
        pb_summary_free(&abc_left);
        pb_summary_free(&id0);
        pb_summary_free(&id1);
        pb_summary_free(&left_id);
        pb_summary_free(&right_id);
        pb_summary_free(&term);
        pb_summary_free(&term_res);
    }
}

static void test_hunk_conversions(void)
{
    /* Empty -> nonempty (pure insert at 0) */
    {
        long hunks[] = { 0, 0, 0, 3 };
        pb_summary_t s;
        assert(pb_summary_from_hunks(&s, hunks, 1, 0, 3, 5) == 0);
        assert(s.count == 1 && !s.has_surviving);
        assert(s.segs[0].out_start == 0 && s.segs[0].len == 3 &&
               s.segs[0].commit_idx == 5 && s.segs[0].src_start == 1);
        pb_summary_free(&s);
    }
    /* Nonempty -> empty (pure delete) */
    {
        long hunks[] = { 0, 4, 0, 0 };
        pb_summary_t s;
        assert(pb_summary_from_hunks(&s, hunks, 1, 4, 0, 2) == 0);
        assert(s.count == 0 && !s.has_surviving && s.out_lines == 0);
        pb_summary_free(&s);
    }
    /* Pure middle insert: keep 2, insert 3, keep 4 */
    {
        long hunks[] = { 2, 0, 2, 3 };
        pb_summary_t s;
        assert(pb_summary_from_hunks(&s, hunks, 1, 6, 9, 4) == 0);
        assert(s.count == 3 && s.has_surviving && s.out_lines == 9);
        assert(s.segs[0].out_start == 0 && s.segs[0].len == 2 && s.segs[0].commit_idx == -1 && s.segs[0].src_start == 0);
        assert(s.segs[1].out_start == 2 && s.segs[1].len == 3 && s.segs[1].commit_idx == 4 && s.segs[1].src_start == 3);
        assert(s.segs[2].out_start == 5 && s.segs[2].len == 4 && s.segs[2].commit_idx == -1 && s.segs[2].src_start == 2);
        pb_summary_free(&s);
    }
    /* Pure deletion in middle: coalesce two surviving segments? No, older indices differ! */
    {
        long hunks[] = { 2, 2, 2, 0 };
        pb_summary_t s;
        assert(pb_summary_from_hunks(&s, hunks, 1, 7, 5, 7) == 0);
        assert(s.count == 2 && s.has_surviving && s.out_lines == 5);
        assert(s.segs[0].out_start == 0 && s.segs[0].len == 2 && s.segs[0].src_start == 0);
        assert(s.segs[1].out_start == 2 && s.segs[1].len == 3 && s.segs[1].src_start == 4);
        pb_summary_free(&s);
    }
    /* Replacement: keep 1, replace 2 with 3, keep 2 */
    {
        long hunks[] = { 1, 2, 1, 3 };
        pb_summary_t s;
        assert(pb_summary_from_hunks(&s, hunks, 1, 5, 6, 8) == 0);
        assert(s.count == 3 && s.out_lines == 6);
        assert(s.segs[1].out_start == 1 && s.segs[1].len == 3 && s.segs[1].commit_idx == 8 && s.segs[1].src_start == 2);
        assert(s.segs[2].out_start == 4 && s.segs[2].len == 2 && s.segs[2].commit_idx == -1 && s.segs[2].src_start == 3);
        pb_summary_free(&s);
    }
    /* Line count edge cases */
    assert(pb_line_count("", 0) == 0);
    assert(pb_line_count("a", 1) == 1);
    assert(pb_line_count("a\n", 2) == 1);
    assert(pb_line_count("a\nb", 3) == 2);
    assert(pb_line_count("a\nb\n", 4) == 2);
    assert(pb_line_count("\n\n", 2) == 2);
    assert(pb_line_count("a\r\nb", 4) == 2);
}

int main(void)
{
    test_algebra_triples();
    test_hunk_conversions();
    printf("pb_intervals tests passed (1000 algebra triples + hunk/line_count cases)\n");
    return 0;
}
