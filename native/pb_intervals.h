#ifndef PB_INTERVALS_H
#define PB_INTERVALS_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int32_t out_start;  /* 0-based start line in newer boundary, contiguous */
    int32_t len;        /* > 0 */
    int32_t commit_idx; /* -1 => surviving older index; >= 0 => terminal commit index */
    int32_t src_start;  /* if commit_idx < 0: 0-based older line; if >= 0: 1-based original line */
} pb_seg_t;

typedef struct {
    pb_seg_t *segs;
    size_t count;
    size_t cap;
    int32_t out_lines;
    int has_surviving;
} pb_summary_t;

void pb_summary_init(pb_summary_t *s, int32_t out_lines);
void pb_summary_free(pb_summary_t *s);
int pb_summary_identity(pb_summary_t *s, int32_t lines);
int pb_summary_terminal(pb_summary_t *s, int32_t lines, int32_t commit_idx);
int pb_summary_push(pb_summary_t *s, pb_seg_t seg);
int pb_summary_from_hunks(pb_summary_t *s, const long *hunks, long hunk_count,
                          int32_t old_lines, int32_t new_lines, int32_t commit_idx);
int pb_compose(pb_summary_t *out, const pb_summary_t *older, const pb_summary_t *newer);
int32_t pb_line_count(const char *data, size_t len);

#endif
