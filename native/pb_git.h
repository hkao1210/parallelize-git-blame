#ifndef PB_GIT_H
#define PB_GIT_H

#include "pb_pool.h"

#include <stddef.h>
#include <stdint.h>

#define PB_OK 0
#define PB_ERR_RUNTIME 1
#define PB_ERR_UNSUPPORTED 2
#define PB_ERR_FALLBACK 3

#define PB_MAX_OID_HEX 64

typedef struct {
    char oid[PB_MAX_OID_HEX + 1];
    char *data;
    size_t size;
    int32_t line_count;
    int loaded;
} pb_blob_t;

typedef struct {
    size_t commit_count;
    char (*commits)[PB_MAX_OID_HEX + 1];
    int32_t *blob_idx; /* index into unique_blobs, or -1 if absent */
    pb_blob_t *unique_blobs;
    size_t unique_blob_count;
} pb_history_t;

typedef struct {
    char *meta_block;
    size_t meta_len;
} pb_commit_meta_t;

typedef struct pb_git_ctx pb_git_ctx_t;

struct pb_git_ctx {
    const char *backend_name;
    int (*load_blobs)(pb_git_ctx_t *ctx, pb_history_t *hist,
                      const int32_t *blob_indices, size_t count, pb_pool_t *pool,
                      size_t *bytes_loaded_out, char *errbuf, size_t errlen);
    int (*load_commit_meta)(pb_git_ctx_t *ctx, const pb_history_t *hist,
                            const char *path, const int32_t *commit_indices, size_t count,
                            pb_commit_meta_t *out_meta, char *errbuf, size_t errlen);
    void (*close_fn)(pb_git_ctx_t *ctx);
};

int pb_git_open(pb_git_ctx_t **ctx, const char *backend_name, const char *repo,
                const char *revision, const char *path, pb_pool_t *pool,
                pb_history_t *hist, char *errbuf, size_t errlen);

int pb_git_load_blobs(pb_git_ctx_t *ctx, pb_history_t *hist,
                      const int32_t *blob_indices, size_t count, pb_pool_t *pool,
                      size_t *bytes_loaded_out, char *errbuf, size_t errlen);

int pb_git_load_commit_meta(pb_git_ctx_t *ctx, const pb_history_t *hist,
                            const char *path, const int32_t *commit_indices, size_t count,
                            pb_commit_meta_t *out_meta, char *errbuf, size_t errlen);

const char *pb_git_active_backend(const pb_git_ctx_t *ctx);
void pb_git_close(pb_git_ctx_t *ctx);
void pb_history_free(pb_history_t *hist);
void pb_commit_meta_free(pb_commit_meta_t *meta, size_t count);

/* Backend entry points and shared helpers */
int pb_git_subproc_open(pb_git_ctx_t **ctx_out, const char *repo,
                        const char *revision, const char *path, pb_pool_t *pool,
                        pb_history_t *hist, char *errbuf, size_t errlen);
int pb_git_native_open(pb_git_ctx_t **ctx_out, const char *repo,
                       const char *revision, const char *path, pb_pool_t *pool,
                       pb_history_t *hist, char *errbuf, size_t errlen);

int pb_valid_revision_arg(const char *rev);
int pb_valid_path_arg(const char *path);
int pb_check_working_tree_attributes(const char *root, const char *path,
                                     char *errbuf, size_t errlen);

int pb_format_commit_meta(const char *commit_data, size_t commit_size,
                          const pb_history_t *hist, int32_t commit_idx,
                          const char *path, pb_commit_meta_t *out);

typedef struct {
    int32_t *slots;
    size_t cap;
    size_t count;
} pb_oid_map_t;

int pb_intern_blob_oid(pb_history_t *hist, pb_oid_map_t *map, size_t *blob_cap,
                       const char *oid, size_t oid_len);
void pb_oid_map_free(pb_oid_map_t *map);

#endif
