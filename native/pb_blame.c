#define _POSIX_C_SOURCE 200809L

#include "pb_git.h"
#include "pb_intervals.h"
#include "pb_pool.h"
#include "pb_xdiff.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_mono(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

typedef enum {
    MODE_SEQUENTIAL = 0,
    MODE_FULL = 1,
    MODE_WINDOWED = 2
} pb_mode_t;

static const char *mode_name(pb_mode_t m)
{
    switch (m) {
    case MODE_SEQUENTIAL: return "sequential";
    case MODE_FULL:       return "full";
    case MODE_WINDOWED:   return "windowed";
    }
    return "unknown";
}

/* ---------------- Parallel task contexts ---------------- */

typedef struct {
    size_t commit_idx; /* newer commit index (1..commit_count-1) */
    int32_t old_blob_idx;
    int32_t new_blob_idx;
} active_edge_t;

typedef struct {
    const pb_history_t *hist;
    const active_edge_t *edges;
    unsigned long xdiff_flags;
    pb_summary_t *summaries;
    double *diff_secs;
    double *summary_secs;
    size_t *input_bytes;
    atomic_int failed;
} edge_task_ctx_t;

static void run_edge_task(size_t idx, int worker_id, void *arg)
{
    (void)worker_id;
    edge_task_ctx_t *ctx = arg;
    const active_edge_t *e = &ctx->edges[idx];
    const pb_blob_t *new_b = &ctx->hist->unique_blobs[e->new_blob_idx];
    const pb_blob_t *old_b = (e->old_blob_idx >= 0) ? &ctx->hist->unique_blobs[e->old_blob_idx] : NULL;
    int32_t c_idx = (int32_t)e->commit_idx;

    if (!old_b) {
        double t0 = now_mono();
        if (pb_summary_terminal(&ctx->summaries[idx], new_b->line_count, c_idx) < 0)
            atomic_store_explicit(&ctx->failed, 1, memory_order_relaxed);
        ctx->diff_secs[idx] = 0.0;
        ctx->summary_secs[idx] = now_mono() - t0;
        ctx->input_bytes[idx] = new_b->size;
        return;
    }

    double t0 = now_mono();
    long *hunks = NULL;
    long nhunks = 0;
    int rc = pb_diff(old_b->data, (long)old_b->size,
                     new_b->data, (long)new_b->size,
                     ctx->xdiff_flags, &hunks, &nhunks);
    double t1 = now_mono();
    if (rc != 0) {
        atomic_store_explicit(&ctx->failed, 1, memory_order_relaxed);
        return;
    }
    if (pb_summary_from_hunks(&ctx->summaries[idx], hunks, nhunks,
                              old_b->line_count, new_b->line_count, c_idx) < 0) {
        pb_free(hunks);
        atomic_store_explicit(&ctx->failed, 1, memory_order_relaxed);
        return;
    }
    pb_free(hunks);
    double t2 = now_mono();

    ctx->diff_secs[idx] = t1 - t0;
    ctx->summary_secs[idx] = t2 - t1;
    ctx->input_bytes[idx] = old_b->size + new_b->size;
}

typedef struct {
    const pb_summary_t *src;
    pb_summary_t *dst;
    atomic_int failed;
} compose_task_ctx_t;

static void run_compose_pair(size_t pair_idx, int worker_id, void *arg)
{
    (void)worker_id;
    compose_task_ctx_t *ctx = arg;
    const pb_summary_t *older = &ctx->src[2 * pair_idx];
    const pb_summary_t *newer = &ctx->src[2 * pair_idx + 1];
    if (pb_compose(&ctx->dst[pair_idx], older, newer) < 0)
        atomic_store_explicit(&ctx->failed, 1, memory_order_relaxed);
}

/* ---------------- Fast JSON output buffer ---------------- */

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} out_buf_t;

static int out_ensure(out_buf_t *b, size_t extra)
{
    if (b->len + extra <= b->cap)
        return 0;
    size_t ncap = b->cap ? b->cap * 2 : 65536;
    while (ncap < b->len + extra)
        ncap *= 2;
    char *grown = realloc(b->data, ncap);
    if (!grown)
        return -1;
    b->data = grown;
    b->cap = ncap;
    return 0;
}

static inline void out_append_mem(out_buf_t *b, const char *s, size_t n)
{
    memcpy(b->data + b->len, s, n);
    b->len += n;
}

static inline void out_append_u32(out_buf_t *b, uint32_t v)
{
    char tmp[16];
    int pos = 16;
    do {
        tmp[--pos] = (char)('0' + (v % 10));
        v /= 10;
    } while (v > 0);
    size_t n = (size_t)(16 - pos);
    memcpy(b->data + b->len, tmp + pos, n);
    b->len += n;
}

/* ---------------- CLI & main ---------------- */

typedef enum {
    FMT_JSON = 0,
    FMT_PORCELAIN = 1,
    FMT_LINE_PORCELAIN = 2
} pb_fmt_t;

static void usage(void)
{
    fprintf(stderr,
            "Usage: pb_blame <repo> <revision> <path> --mode <sequential|full|windowed> "
            "[--workers N] [--window W] [--backend native|subproc] "
            "[--format json|porcelain|line-porcelain]\n");
}

int main(int argc, char **argv)
{
    const char *repo = NULL;
    const char *revision = NULL;
    const char *path = NULL;
    const char *mode_str = NULL;
    const char *backend = "native";
    const char *format = "json";
    int workers = 1;
    size_t init_window = 8;

    int pos_idx = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--mode") == 0) {
            if (++i >= argc) { usage(); return 1; }
            mode_str = argv[i];
        } else if (strcmp(a, "--workers") == 0) {
            if (++i >= argc) { usage(); return 1; }
            workers = atoi(argv[i]);
        } else if (strcmp(a, "--window") == 0) {
            if (++i >= argc) { usage(); return 1; }
            long w = atol(argv[i]);
            if (w < 1) {
                fprintf(stderr, "window must be positive\n");
                return 1;
            }
            init_window = (size_t)w;
        } else if (strcmp(a, "--backend") == 0) {
            if (++i >= argc) { usage(); return 1; }
            backend = argv[i];
        } else if (strcmp(a, "--format") == 0) {
            if (++i >= argc) { usage(); return 1; }
            format = argv[i];
        } else if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            usage();
            return 0;
        } else {
            if (pos_idx == 0) repo = a;
            else if (pos_idx == 1) revision = a;
            else if (pos_idx == 2) path = a;
            else { usage(); return 1; }
            pos_idx++;
        }
    }

    if (pos_idx != 3 || !mode_str) {
        usage();
        return 1;
    }

    pb_mode_t mode;
    if (strcmp(mode_str, "sequential") == 0)
        mode = MODE_SEQUENTIAL;
    else if (strcmp(mode_str, "full") == 0)
        mode = MODE_FULL;
    else if (strcmp(mode_str, "windowed") == 0)
        mode = MODE_WINDOWED;
    else {
        fprintf(stderr, "unknown scheduling mode: %s\n", mode_str);
        return 1;
    }

    if (workers < 1 || workers > 32) {
        fprintf(stderr, "workers must be 1..32\n");
        return 1;
    }
    if (mode == MODE_SEQUENTIAL && workers != 1) {
        fprintf(stderr, "sequential requires one worker\n");
        return 1;
    }
    if (strcmp(backend, "native") != 0 && strcmp(backend, "subproc") != 0) {
        fprintf(stderr, "unsupported backend: %s\n", backend);
        return 1;
    }
    pb_fmt_t fmt;
    if (strcmp(format, "json") == 0)
        fmt = FMT_JSON;
    else if (strcmp(format, "porcelain") == 0)
        fmt = FMT_PORCELAIN;
    else if (strcmp(format, "line-porcelain") == 0)
        fmt = FMT_LINE_PORCELAIN;
    else {
        fprintf(stderr, "unsupported format: %s\n", format);
        return 1;
    }

    double t_start = now_mono();
    pb_pool_t pool;
    if (pb_pool_init(&pool, workers) < 0) {
        fprintf(stderr, "Error: failed to initialize worker pool\n");
        return 1;
    }

    char errbuf[512] = { 0 };
    pb_history_t hist;
    pb_git_ctx_t *git_ctx = NULL;

    double t0 = now_mono();
    int rc = pb_git_open(&git_ctx, backend, repo, revision, path, &pool, &hist, errbuf, sizeof(errbuf));
    double history_seconds = now_mono() - t0;
    if (rc != PB_OK) {
        fprintf(stderr, "%s: %s\n", (rc == PB_ERR_UNSUPPORTED) ? "Unsupported" : "Error", errbuf);
        pb_pool_destroy(&pool);
        return (rc == PB_ERR_UNSUPPORTED) ? 2 : 1;
    }
    const char *active_backend = pb_git_active_backend(git_ctx);

    double object_seconds = 0.0;
    double edge_stage_seconds = 0.0;
    double diff_task_seconds = 0.0;
    double summary_task_seconds = 0.0;
    double compose_seconds = 0.0;
    size_t blob_bytes = 0;
    size_t diffs = 0;
    size_t identity_edges = 0;
    size_t windows = 0;
    size_t diff_input_bytes = 0;

    size_t tip = hist.commit_count - 1;
    int32_t head_blob = hist.blob_idx[tip];
    if (head_blob >= 0) {
        size_t loaded = 0;
        double tb = now_mono();
        rc = pb_git_load_blobs(git_ctx, &hist, &head_blob, 1, &pool, &loaded, errbuf, sizeof(errbuf));
        object_seconds += now_mono() - tb;
        blob_bytes += loaded;
        if (rc != PB_OK) {
            fprintf(stderr, "%s: %s\n", (rc == PB_ERR_UNSUPPORTED) ? "Unsupported" : "Error", errbuf);
            pb_pool_destroy(&pool);
            pb_git_close(git_ctx);
            pb_history_free(&hist);
            return (rc == PB_ERR_UNSUPPORTED) ? 2 : 1;
        }
    }

    int32_t head_lines = (head_blob >= 0) ? hist.unique_blobs[head_blob].line_count : 0;
    pb_summary_t acc;
    if (pb_summary_identity(&acc, head_lines) < 0) {
        fprintf(stderr, "Error: out of memory\n");
        pb_pool_destroy(&pool);
        pb_git_close(git_ctx);
        pb_history_free(&hist);
        return 1;
    }
    int acc_is_identity = 1;

    uint8_t *blob_queued = hist.unique_blob_count ? calloc(hist.unique_blob_count, 1) : NULL;
    int32_t *needed_blobs = hist.unique_blob_count ? malloc(hist.unique_blob_count * sizeof(int32_t)) : NULL;
    if (hist.unique_blob_count && (!blob_queued || !needed_blobs)) {
        fprintf(stderr, "Error: out of memory\n");
        free(blob_queued);
        free(needed_blobs);
        pb_summary_free(&acc);
        pb_pool_destroy(&pool);
        pb_git_close(git_ctx);
        pb_history_free(&hist);
        return 1;
    }

    unsigned long xdiff_flags = pb_flag_indent_heuristic();
    size_t width = (mode == MODE_SEQUENTIAL) ? 1 : ((mode == MODE_WINDOWED) ? init_window : tip);
    int exit_code = 0;

    while (tip > 0 && (mode == MODE_FULL || acc.has_surviving)) {
        size_t low = (tip > width) ? (tip - width) : 0;
        size_t win_edges = tip - low;
        windows++;

        active_edge_t *edges = malloc(win_edges * sizeof(active_edge_t));
        if (!edges) {
            fprintf(stderr, "Error: out of memory\n");
            exit_code = 1;
            break;
        }

        size_t active_n = 0;
        size_t needed_n = 0;
        for (size_t e = 0; e < win_edges; e++) {
            size_t c_idx = low + e + 1;
            int32_t old_b = hist.blob_idx[c_idx - 1];
            int32_t new_b = hist.blob_idx[c_idx];
            if (old_b == new_b) {
                identity_edges++;
                continue;
            }
            edges[active_n].commit_idx = c_idx;
            edges[active_n].old_blob_idx = old_b;
            edges[active_n].new_blob_idx = new_b;
            active_n++;

            if (old_b >= 0 && !hist.unique_blobs[old_b].loaded && !blob_queued[old_b]) {
                blob_queued[old_b] = 1;
                needed_blobs[needed_n++] = old_b;
            }
            if (new_b >= 0 && !hist.unique_blobs[new_b].loaded && !blob_queued[new_b]) {
                blob_queued[new_b] = 1;
                needed_blobs[needed_n++] = new_b;
            }
        }

        if (needed_n > 0) {
            size_t loaded = 0;
            double tb = now_mono();
            rc = pb_git_load_blobs(git_ctx, &hist, needed_blobs, needed_n, &pool,
                                   &loaded, errbuf, sizeof(errbuf));
            object_seconds += now_mono() - tb;
            blob_bytes += loaded;
            if (rc != PB_OK) {
                fprintf(stderr, "%s: %s\n", (rc == PB_ERR_UNSUPPORTED) ? "Unsupported" : "Error", errbuf);
                free(edges);
                exit_code = (rc == PB_ERR_UNSUPPORTED) ? 2 : 1;
                break;
            }
        }

        if (active_n > 0) {
            pb_summary_t *sums = calloc(active_n, sizeof(pb_summary_t));
            double *d_secs = calloc(active_n, sizeof(double));
            double *s_secs = calloc(active_n, sizeof(double));
            size_t *in_bytes = calloc(active_n, sizeof(size_t));
            if (!sums || !d_secs || !s_secs || !in_bytes) {
                free(sums);
                free(d_secs);
                free(s_secs);
                free(in_bytes);
                free(edges);
                fprintf(stderr, "Error: out of memory\n");
                exit_code = 1;
                break;
            }

            edge_task_ctx_t ectx = {
                .hist = &hist,
                .edges = edges,
                .xdiff_flags = xdiff_flags,
                .summaries = sums,
                .diff_secs = d_secs,
                .summary_secs = s_secs,
                .input_bytes = in_bytes,
                .failed = 0
            };

            double te = now_mono();
            pb_pool_parallel_for(&pool, active_n, run_edge_task, &ectx);
            edge_stage_seconds += now_mono() - te;

            if (atomic_load_explicit(&ectx.failed, memory_order_relaxed)) {
                for (size_t i = 0; i < active_n; i++)
                    pb_summary_free(&sums[i]);
                free(sums);
                free(d_secs);
                free(s_secs);
                free(in_bytes);
                free(edges);
                fprintf(stderr, "Error: xdiff or interval construction failed\n");
                exit_code = 1;
                break;
            }

            for (size_t i = 0; i < active_n; i++) {
                diffs++;
                diff_task_seconds += d_secs[i];
                summary_task_seconds += s_secs[i];
                diff_input_bytes += in_bytes[i];
            }
            free(d_secs);
            free(s_secs);
            free(in_bytes);

            /* Parallel binary-tree reduction within window */
            double tc = now_mono();
            pb_summary_t *cur = sums;
            size_t cur_n = active_n;
            pb_summary_t *scratch = (cur_n > 1) ? calloc((cur_n + 1) / 2, sizeof(pb_summary_t)) : NULL;
            if (cur_n > 1 && !scratch) {
                for (size_t i = 0; i < cur_n; i++)
                    pb_summary_free(&cur[i]);
                free(cur);
                free(edges);
                fprintf(stderr, "Error: out of memory\n");
                exit_code = 1;
                break;
            }

            while (cur_n > 1) {
                size_t pairs = cur_n / 2;
                compose_task_ctx_t cctx = {
                    .src = cur,
                    .dst = scratch,
                    .failed = 0
                };
                if (workers > 1 && pairs >= 2) {
                    pb_pool_parallel_for(&pool, pairs, run_compose_pair, &cctx);
                } else {
                    for (size_t p = 0; p < pairs; p++)
                        run_compose_pair(p, 0, &cctx);
                }
                if (atomic_load_explicit(&cctx.failed, memory_order_relaxed)) {
                    for (size_t i = 0; i < cur_n; i++)
                        pb_summary_free(&cur[i]);
                    for (size_t p = 0; p < pairs; p++)
                        pb_summary_free(&scratch[p]);
                    free(cur);
                    free(scratch);
                    free(edges);
                    fprintf(stderr, "Error: composition failed\n");
                    exit_code = 1;
                    break;
                }
                for (size_t p = 0; p < pairs; p++) {
                    pb_summary_free(&cur[2 * p]);
                    pb_summary_free(&cur[2 * p + 1]);
                }
                if (cur_n & 1) {
                    scratch[pairs] = cur[cur_n - 1];
                    cur_n = pairs + 1;
                } else {
                    cur_n = pairs;
                }
                pb_summary_t *tmp = cur;
                cur = scratch;
                scratch = tmp;
            }
            if (exit_code != 0)
                break;

            pb_summary_t win_sum = cur[0];
            free(cur);
            free(scratch);

            if (acc_is_identity) {
                pb_summary_free(&acc);
                acc = win_sum;
                acc_is_identity = 0;
            } else {
                pb_summary_t merged;
                if (pb_compose(&merged, &win_sum, &acc) < 0) {
                    pb_summary_free(&win_sum);
                    free(edges);
                    fprintf(stderr, "Error: accumulator composition failed\n");
                    exit_code = 1;
                    break;
                }
                pb_summary_free(&win_sum);
                pb_summary_free(&acc);
                acc = merged;
            }
            compose_seconds += now_mono() - tc;
        }

        free(edges);
        tip = low;
        if (mode == MODE_WINDOWED && width < hist.commit_count) {
            if (width > hist.commit_count / 2)
                width = hist.commit_count;
            else
                width *= 2;
        }
    }

    free(blob_queued);
    free(needed_blobs);
    pb_pool_destroy(&pool);

    if (exit_code != 0) {
        pb_git_close(git_ctx);
        pb_summary_free(&acc);
        pb_history_free(&hist);
        return exit_code;
    }

    if (fmt != FMT_JSON) {
        pb_commit_meta_t *meta = calloc(hist.commit_count, sizeof(pb_commit_meta_t));
        uint8_t *seen_c = calloc(hist.commit_count, 1);
        int32_t *need_c = malloc(hist.commit_count * sizeof(int32_t));
        const char **line_ptrs = head_lines ? malloc((size_t)head_lines * sizeof(char *)) : NULL;
        size_t *line_lens = head_lines ? malloc((size_t)head_lines * sizeof(size_t)) : NULL;
        if (!meta || !seen_c || !need_c || (head_lines && (!line_ptrs || !line_lens))) {
            free(meta); free(seen_c); free(need_c); free(line_ptrs); free(line_lens);
            pb_git_close(git_ctx);
            pb_summary_free(&acc);
            pb_history_free(&hist);
            fprintf(stderr, "Error: out of memory\n");
            return 1;
        }

        size_t need_n = 0;
        for (size_t s = 0; s < acc.count; s++) {
            int32_t c_idx = (acc.segs[s].commit_idx < 0) ? 0 : acc.segs[s].commit_idx;
            if (!seen_c[c_idx]) {
                seen_c[c_idx] = 1;
                need_c[need_n++] = c_idx;
            }
        }
        if (pb_git_load_commit_meta(git_ctx, &hist, path, need_c, need_n, meta, errbuf, sizeof(errbuf)) != PB_OK) {
            fprintf(stderr, "Error: %s\n", errbuf);
            free(seen_c); free(need_c); free(line_ptrs); free(line_lens);
            pb_commit_meta_free(meta, hist.commit_count);
            pb_git_close(git_ctx);
            pb_summary_free(&acc);
            pb_history_free(&hist);
            return 1;
        }
        pb_git_close(git_ctx);
        free(need_c);
        memset(seen_c, 0, hist.commit_count);

        if (head_lines > 0 && head_blob >= 0) {
            const char *hd = hist.unique_blobs[head_blob].data;
            size_t hsz = hist.unique_blobs[head_blob].size;
            size_t pos = 0;
            int32_t li = 0;
            while (pos < hsz && li < head_lines) {
                const char *nl = memchr(hd + pos, '\n', hsz - pos);
                line_ptrs[li] = hd + pos;
                if (nl) {
                    line_lens[li] = (size_t)(nl - (hd + pos));
                    pos = (size_t)(nl - hd) + 1;
                } else {
                    line_lens[li] = hsz - pos;
                    pos = hsz;
                }
                li++;
            }
        }

        size_t head_bytes = (head_blob >= 0) ? hist.unique_blobs[head_blob].size : 0;
        size_t est_cap = (fmt == FMT_LINE_PORCELAIN)
            ? ((size_t)head_lines * 320 + head_bytes + 4096)
            : ((size_t)head_lines * 80 + need_n * 256 + head_bytes + 4096);
        out_buf_t out = { NULL, 0, 0 };
        if (out_ensure(&out, est_cap) < 0) {
            free(seen_c); free(line_ptrs); free(line_lens);
            pb_commit_meta_free(meta, hist.commit_count);
            pb_summary_free(&acc);
            pb_history_free(&hist);
            fprintf(stderr, "Error: out of memory\n");
            return 1;
        }

        /*
         * git blame emits one group per coalesced blame entry: a maximal run of
         * final lines from one commit whose original line numbers are
         * consecutive (blame_coalesce). Each group's first header line carries
         * the group's line count; commit metadata follows the first header
         * that mentions a commit (porcelain) or every header (line-porcelain).
         */
        size_t s = 0;
        while (s < acc.count) {
            const pb_seg_t *head_seg = &acc.segs[s];
            int32_t c_idx = (head_seg->commit_idx < 0) ? 0 : head_seg->commit_idx;
            int32_t next_orig = ((head_seg->commit_idx < 0) ? head_seg->src_start + 1 : head_seg->src_start)
                                + head_seg->len;
            int32_t group_lines = head_seg->len;
            size_t group_end = s + 1;
            while (group_end < acc.count) {
                const pb_seg_t *g = &acc.segs[group_end];
                int32_t g_commit = (g->commit_idx < 0) ? 0 : g->commit_idx;
                int32_t g_orig = (g->commit_idx < 0) ? g->src_start + 1 : g->src_start;
                if (g_commit != c_idx || g_orig != next_orig)
                    break;
                group_lines += g->len;
                next_orig += g->len;
                group_end++;
            }

            const char *commit_hex = hist.commits[c_idx];
            size_t hex_len = strlen(commit_hex);
            const pb_commit_meta_t *cm = &meta[c_idx];
            int group_started = 0;

            for (; s < group_end; s++) {
                const pb_seg_t *seg = &acc.segs[s];
                int32_t orig_base = (seg->commit_idx < 0) ? (seg->src_start + 1) : seg->src_start;
                int32_t final_base = seg->out_start + 1;

                for (int32_t k = 0; k < seg->len; k++) {
                    int32_t fline = final_base + k;
                    size_t llen = line_lens[fline - 1];
                    int emit_meta = (fmt == FMT_LINE_PORCELAIN) || !seen_c[c_idx];
                    if (out_ensure(&out, hex_len + 48 + (emit_meta ? cm->meta_len : 0) + llen + 4) < 0) {
                        free(out.data); free(seen_c); free(line_ptrs); free(line_lens);
                        pb_commit_meta_free(meta, hist.commit_count);
                        pb_summary_free(&acc);
                        pb_history_free(&hist);
                        fprintf(stderr, "Error: out of memory\n");
                        return 1;
                    }
                    out_append_mem(&out, commit_hex, hex_len);
                    out.data[out.len++] = ' ';
                    out_append_u32(&out, (uint32_t)(orig_base + k));
                    out.data[out.len++] = ' ';
                    out_append_u32(&out, (uint32_t)fline);
                    if (!group_started) {
                        out.data[out.len++] = ' ';
                        out_append_u32(&out, (uint32_t)group_lines);
                        group_started = 1;
                    }
                    out.data[out.len++] = '\n';
                    if (emit_meta) {
                        out_append_mem(&out, cm->meta_block, cm->meta_len);
                        seen_c[c_idx] = 1;
                    }
                    out.data[out.len++] = '\t';
                    if (llen > 0)
                        out_append_mem(&out, line_ptrs[fline - 1], llen);
                    out.data[out.len++] = '\n';
                }
            }
        }

        fwrite(out.data, 1, out.len, stdout);
        fflush(stdout);
        free(out.data);
        free(seen_c);
        free(line_ptrs);
        free(line_lens);
        pb_commit_meta_free(meta, hist.commit_count);
        pb_summary_free(&acc);
        pb_history_free(&hist);
        return 0;
    }

    pb_git_close(git_ctx);

    /* Origin resolution & buffered JSON output */
    double t_origin = now_mono();
    out_buf_t out = { NULL, 0, 0 };
    size_t est_cap = (size_t)head_lines * 64 + 4096;
    if (out_ensure(&out, est_cap) < 0) {
        fprintf(stderr, "Error: out of memory\n");
        pb_summary_free(&acc);
        pb_history_free(&hist);
        return 1;
    }

    out_append_mem(&out, "{\"attribution\":[", 16);
    int first = 1;
    for (size_t s = 0; s < acc.count; s++) {
        const pb_seg_t *seg = &acc.segs[s];
        int32_t c_idx = (seg->commit_idx < 0) ? 0 : seg->commit_idx;
        const char *commit_hex = hist.commits[c_idx];
        size_t hex_len = strlen(commit_hex);
        int32_t orig_base = (seg->commit_idx < 0) ? (seg->src_start + 1) : seg->src_start;
        int32_t final_base = seg->out_start + 1;

        if (out_ensure(&out, (size_t)seg->len * (hex_len + 32) + 64) < 0) {
            free(out.data);
            pb_summary_free(&acc);
            pb_history_free(&hist);
            fprintf(stderr, "Error: out of memory\n");
            return 1;
        }
        for (int32_t k = 0; k < seg->len; k++) {
            if (!first)
                out.data[out.len++] = ',';
            first = 0;
            out_append_mem(&out, "[\"", 2);
            out_append_mem(&out, commit_hex, hex_len);
            out_append_mem(&out, "\",", 2);
            out_append_u32(&out, (uint32_t)(orig_base + k));
            out.data[out.len++] = ',';
            out_append_u32(&out, (uint32_t)(final_base + k));
            out.data[out.len++] = ']';
        }
    }
    double t_after_origin = now_mono();
    double origin_seconds = t_after_origin - t_origin;

    fwrite(out.data, 1, out.len, stdout);
    fflush(stdout);
    double t_after_out = now_mono();
    double output_seconds = t_after_out - t_after_origin;
    double total_seconds = t_after_out - t_start;

    printf(
        "],\"stats\":{\"mode\":\"%s\",\"diff_backend\":\"xdiff\",\"io_backend\":\"%s\","
        "\"workers\":%d,\"initial_window\":%zu,\"commits\":%zu,\"unique_blobs\":%zu,"
        "\"blob_bytes\":%zu,\"diffs\":%zu,\"identity_edges\":%zu,\"duplicate_diffs\":0,"
        "\"unprocessed_edges\":%zu,\"windows\":%zu,\"diff_input_bytes\":%zu,\"patch_bytes\":0,"
        "\"history_seconds\":%.9f,\"object_seconds\":%.9f,\"edge_stage_seconds\":%.9f,"
        "\"diff_task_seconds\":%.9f,\"summary_task_seconds\":%.9f,\"compose_seconds\":%.9f,"
        "\"origin_seconds\":%.9f,\"output_seconds\":%.9f,\"total_seconds\":%.9f}}\n",
        mode_name(mode), active_backend, workers, init_window, hist.commit_count,
        hist.unique_blob_count, blob_bytes, diffs, identity_edges, tip, windows,
        diff_input_bytes, history_seconds, object_seconds, edge_stage_seconds,
        diff_task_seconds, summary_task_seconds, compose_seconds, origin_seconds,
        output_seconds, total_seconds);
    fflush(stdout);

    free(out.data);
    pb_summary_free(&acc);
    pb_history_free(&hist);
    return 0;
}
