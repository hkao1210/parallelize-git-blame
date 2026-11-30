#define _POSIX_C_SOURCE 200809L

#include "pb_git.h"
#include "pb_intervals.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#define OBJ_COMMIT 1
#define OBJ_TREE 2
#define OBJ_BLOB 3
#define OBJ_TAG 4
#define OBJ_OFS_DELTA 6
#define OBJ_REF_DELTA 7

#define MAX_DELTA_DEPTH 256
#define DELTA_CACHE_MAX_BYTES (128ULL * 1024ULL * 1024ULL)

static void set_err(char *errbuf, size_t errlen, const char *fmt, ...)
{
    if (!errbuf || errlen == 0)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(errbuf, errlen, fmt, ap);
    va_end(ap);
}

static inline uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline uint64_t read_be64(const uint8_t *p)
{
    return ((uint64_t)read_be32(p) << 32) | (uint64_t)read_be32(p + 4);
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int hex_to_oid(const char *hex, uint8_t oid[20])
{
    for (int i = 0; i < 20; i++) {
        int hi = hex_val(hex[2 * i]);
        int lo = hex_val(hex[2 * i + 1]);
        if (hi < 0 || lo < 0)
            return -1;
        oid[i] = (uint8_t)((hi << 4) | lo);
    }
    return 0;
}

static void oid_to_hex(const uint8_t oid[20], char hex[41])
{
    static const char digits[] = "0123456789abcdef";
    for (int i = 0; i < 20; i++) {
        hex[2 * i] = digits[oid[i] >> 4];
        hex[2 * i + 1] = digits[oid[i] & 0x0f];
    }
    hex[40] = '\0';
}

/* ---------------- Packfile & Delta Cache ---------------- */

typedef struct {
    const uint8_t *idx_map;
    size_t idx_size;
    const uint8_t *pack_map;
    size_t pack_size;
    uint32_t num_objects;
    const uint8_t *fanout;
    const uint8_t *oids;
    const uint8_t *ofs32;
    const uint8_t *ofs64;
    size_t num_ofs64;
} packfile_t;

typedef struct {
    int pack_idx;
    uint64_t offset;
    int obj_type;
    char *data;
    size_t size;
    int occupied;
} delta_cache_entry_t;

typedef struct {
    pthread_mutex_t mu;
    delta_cache_entry_t *slots;
    size_t cap;
    size_t count;
    size_t bytes;
} delta_cache_t;

typedef struct {
    pb_git_ctx_t base;
    char *gitdir;
    packfile_t *packs;
    size_t pack_count;
    delta_cache_t dcache;
} native_ctx_t;

static uint64_t hash_pack_ofs(int pack_idx, uint64_t offset)
{
    uint64_t x = ((uint64_t)(uint32_t)pack_idx << 32) ^ offset;
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}

static int dcache_lookup(delta_cache_t *c, int pack_idx, uint64_t offset,
                         int *type_out, char **data_out, size_t *size_out)
{
    pthread_mutex_lock(&c->mu);
    if (c->cap > 0) {
        size_t pos = (size_t)(hash_pack_ofs(pack_idx, offset) & (c->cap - 1));
        while (c->slots[pos].occupied) {
            delta_cache_entry_t *e = &c->slots[pos];
            if (e->pack_idx == pack_idx && e->offset == offset) {
                *type_out = e->obj_type;
                *data_out = e->data;
                *size_out = e->size;
                pthread_mutex_unlock(&c->mu);
                return 1;
            }
            pos = (pos + 1) & (c->cap - 1);
        }
    }
    pthread_mutex_unlock(&c->mu);
    return 0;
}

/* Returns 1 if cached (caller must NOT free *data_inout; it may be updated to existing),
 * 0 if not cached (caller retains ownership of *data_inout). */
static int dcache_insert(delta_cache_t *c, int pack_idx, uint64_t offset,
                         int obj_type, char **data_inout, size_t *size_inout)
{
    pthread_mutex_lock(&c->mu);
    if ((c->count + 1) * 2 >= c->cap) {
        size_t ncap = c->cap ? c->cap * 2 : 256;
        delta_cache_entry_t *nslots = calloc(ncap, sizeof(delta_cache_entry_t));
        if (!nslots) {
            pthread_mutex_unlock(&c->mu);
            return 0;
        }
        for (size_t i = 0; i < c->cap; i++) {
            if (c->slots[i].occupied) {
                size_t p = (size_t)(hash_pack_ofs(c->slots[i].pack_idx, c->slots[i].offset) & (ncap - 1));
                while (nslots[p].occupied)
                    p = (p + 1) & (ncap - 1);
                nslots[p] = c->slots[i];
            }
        }
        free(c->slots);
        c->slots = nslots;
        c->cap = ncap;
    }

    size_t pos = (size_t)(hash_pack_ofs(pack_idx, offset) & (c->cap - 1));
    while (c->slots[pos].occupied) {
        delta_cache_entry_t *e = &c->slots[pos];
        if (e->pack_idx == pack_idx && e->offset == offset) {
            /* Another thread already inserted this base */
            free(*data_inout);
            *data_inout = e->data;
            *size_inout = e->size;
            pthread_mutex_unlock(&c->mu);
            return 1;
        }
        pos = (pos + 1) & (c->cap - 1);
    }

    if (c->bytes + *size_inout > DELTA_CACHE_MAX_BYTES) {
        pthread_mutex_unlock(&c->mu);
        return 0;
    }

    c->slots[pos].pack_idx = pack_idx;
    c->slots[pos].offset = offset;
    c->slots[pos].obj_type = obj_type;
    c->slots[pos].data = *data_inout;
    c->slots[pos].size = *size_inout;
    c->slots[pos].occupied = 1;
    c->count++;
    c->bytes += *size_inout;
    pthread_mutex_unlock(&c->mu);
    return 1;
}

static void dcache_destroy(delta_cache_t *c)
{
    if (c->slots) {
        for (size_t i = 0; i < c->cap; i++) {
            if (c->slots[i].occupied)
                free(c->slots[i].data);
        }
        free(c->slots);
        c->slots = NULL;
    }
    pthread_mutex_destroy(&c->mu);
}

static int find_in_packs(const native_ctx_t *ctx, const uint8_t oid[20],
                         int *pack_idx_out, uint64_t *offset_out)
{
    uint8_t b0 = oid[0];
    for (size_t p = 0; p < ctx->pack_count; p++) {
        const packfile_t *pk = &ctx->packs[p];
        uint32_t lo = (b0 == 0) ? 0 : read_be32(pk->fanout + (size_t)(b0 - 1) * 4);
        uint32_t hi = read_be32(pk->fanout + (size_t)b0 * 4);
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2;
            int cmp = memcmp(pk->oids + (size_t)mid * 20, oid, 20);
            if (cmp < 0)
                lo = mid + 1;
            else if (cmp > 0)
                hi = mid;
            else {
                uint32_t raw_ofs = read_be32(pk->ofs32 + (size_t)mid * 4);
                uint64_t ofs;
                if (raw_ofs & 0x80000000u) {
                    size_t idx64 = (size_t)(raw_ofs & 0x7fffffffu);
                    if (idx64 >= pk->num_ofs64)
                        return -1;
                    ofs = read_be64(pk->ofs64 + idx64 * 8);
                } else {
                    ofs = (uint64_t)raw_ofs;
                }
                *pack_idx_out = (int)p;
                *offset_out = ofs;
                return 1;
            }
        }
    }
    return 0;
}

static int inflate_pack_bytes(z_stream *zs, const uint8_t *src, size_t src_avail,
                              size_t expected_size, char **out_buf)
{
    char *dst = malloc(expected_size + 1);
    if (!dst)
        return -1;

    if (inflateReset(zs) != Z_OK) {
        free(dst);
        return -1;
    }
    zs->next_in = (Bytef *)(uintptr_t)src;
    zs->avail_in = (uInt)(src_avail > (size_t)UINT_MAX ? UINT_MAX : src_avail);
    zs->next_out = (Bytef *)dst;
    zs->avail_out = (uInt)(expected_size > (size_t)UINT_MAX ? UINT_MAX : expected_size);

    for (;;) {
        if (zs->avail_in == 0 && src_avail > 0) {
            size_t consumed = (size_t)(zs->next_in - (const Bytef *)src);
            if (consumed >= src_avail)
                break;
            size_t rem = src_avail - consumed;
            zs->avail_in = (uInt)(rem > (size_t)UINT_MAX ? UINT_MAX : rem);
        }
        int zrc = inflate(zs, Z_FINISH);
        if (zrc == Z_STREAM_END)
            break;
        if (zrc != Z_OK && zrc != Z_BUF_ERROR) {
            free(dst);
            return -1;
        }
        if (zs->avail_out == 0) {
            size_t done = (size_t)(zs->next_out - (Bytef *)dst);
            if (done >= expected_size) {
                free(dst);
                return -1;
            }
            size_t rem = expected_size - done;
            zs->avail_out = (uInt)(rem > (size_t)UINT_MAX ? UINT_MAX : rem);
        }
    }
    if ((size_t)zs->total_out != expected_size) {
        free(dst);
        return -1;
    }
    dst[expected_size] = '\0';
    *out_buf = dst;
    return 0;
}

static int decode_delta_varint(const uint8_t **p, const uint8_t *end, size_t *out)
{
    size_t val = 0;
    int shift = 0;
    for (;;) {
        if (*p >= end || shift >= 56)
            return -1;
        uint8_t c = *(*p)++;
        val |= (size_t)(c & 0x7f) << shift;
        if (!(c & 0x80))
            break;
        shift += 7;
    }
    *out = val;
    return 0;
}

static int apply_git_delta(const uint8_t *base, size_t base_size,
                           const uint8_t *delta, size_t delta_size,
                           char **out_buf, size_t *out_size)
{
    const uint8_t *dp = delta;
    const uint8_t *end = delta + delta_size;
    size_t src_sz = 0;
    size_t dst_sz = 0;

    if (decode_delta_varint(&dp, end, &src_sz) < 0 ||
        decode_delta_varint(&dp, end, &dst_sz) < 0)
        return -1;
    if (src_sz != base_size)
        return -1;

    char *dst = malloc(dst_sz + 1);
    if (!dst)
        return -1;

    size_t out_pos = 0;
    while (dp < end) {
        uint8_t cmd = *dp++;
        if (cmd & 0x80) {
            uint32_t cp_off = 0;
            uint32_t cp_size = 0;
            if (cmd & 0x01) { if (dp >= end) goto fail; cp_off = *dp++; }
            if (cmd & 0x02) { if (dp >= end) goto fail; cp_off |= ((uint32_t)*dp++) << 8; }
            if (cmd & 0x04) { if (dp >= end) goto fail; cp_off |= ((uint32_t)*dp++) << 16; }
            if (cmd & 0x08) { if (dp >= end) goto fail; cp_off |= ((uint32_t)*dp++) << 24; }
            if (cmd & 0x10) { if (dp >= end) goto fail; cp_size = *dp++; }
            if (cmd & 0x20) { if (dp >= end) goto fail; cp_size |= ((uint32_t)*dp++) << 8; }
            if (cmd & 0x40) { if (dp >= end) goto fail; cp_size |= ((uint32_t)*dp++) << 16; }
            if (cp_size == 0)
                cp_size = 0x10000u;
            if ((size_t)cp_off + (size_t)cp_size > base_size || out_pos + (size_t)cp_size > dst_sz)
                goto fail;
            memcpy(dst + out_pos, base + cp_off, cp_size);
            out_pos += cp_size;
        } else if (cmd > 0) {
            if ((size_t)(end - dp) < cmd || out_pos + cmd > dst_sz)
                goto fail;
            memcpy(dst + out_pos, dp, cmd);
            dp += cmd;
            out_pos += cmd;
        } else {
            goto fail;
        }
    }
    if (out_pos != dst_sz)
        goto fail;
    dst[dst_sz] = '\0';
    *out_buf = dst;
    *out_size = dst_sz;
    return 0;

fail:
    free(dst);
    return -1;
}

static int read_object_oid(native_ctx_t *ctx, z_stream *zs, const uint8_t oid[20],
                           int *type_out, char **data_out, size_t *size_out,
                           int *borrowed_out, int cache_result, int depth);

static int read_pack_entry(native_ctx_t *ctx, z_stream *zs, int pack_idx, uint64_t offset,
                           int *type_out, char **data_out, size_t *size_out,
                           int *borrowed_out, int cache_result, int depth)
{
    if (depth > MAX_DELTA_DEPTH)
        return -1;

    if (dcache_lookup(&ctx->dcache, pack_idx, offset, type_out, data_out, size_out)) {
        *borrowed_out = 1;
        return 0;
    }

    const packfile_t *pk = &ctx->packs[pack_idx];
    if (offset < 12 || offset >= pk->pack_size - 20)
        return -1;

    size_t pos = (size_t)offset;
    size_t data_end = pk->pack_size - 20;
    uint8_t c = pk->pack_map[pos++];
    int obj_type = (c >> 4) & 7;
    size_t size = c & 0x0f;
    int shift = 4;
    while (c & 0x80) {
        if (pos >= data_end || shift >= 56)
            return -1;
        c = pk->pack_map[pos++];
        size |= (size_t)(c & 0x7f) << shift;
        shift += 7;
    }

    if (obj_type >= OBJ_COMMIT && obj_type <= OBJ_TAG) {
        char *buf = NULL;
        if (inflate_pack_bytes(zs, pk->pack_map + pos, data_end - pos, size, &buf) < 0)
            return -1;
        *type_out = obj_type;
        *size_out = size;
        *data_out = buf;
        if (cache_result && dcache_insert(&ctx->dcache, pack_idx, offset, obj_type, data_out, size_out))
            *borrowed_out = 1;
        else
            *borrowed_out = 0;
        return 0;
    }

    if (obj_type == OBJ_OFS_DELTA) {
        if (pos >= data_end)
            return -1;
        c = pk->pack_map[pos++];
        uint64_t neg = c & 0x7f;
        while (c & 0x80) {
            if (pos >= data_end)
                return -1;
            c = pk->pack_map[pos++];
            neg = ((neg + 1) << 7) | (uint64_t)(c & 0x7f);
        }
        if (neg == 0 || neg >= offset)
            return -1;
        uint64_t base_ofs = offset - neg;

        char *delta_buf = NULL;
        if (inflate_pack_bytes(zs, pk->pack_map + pos, data_end - pos, size, &delta_buf) < 0)
            return -1;

        int base_type = 0;
        char *base_data = NULL;
        size_t base_size = 0;
        int base_borrowed = 0;
        if (read_pack_entry(ctx, zs, pack_idx, base_ofs, &base_type, &base_data,
                            &base_size, &base_borrowed, 1, depth + 1) < 0) {
            free(delta_buf);
            return -1;
        }

        char *resolved = NULL;
        size_t resolved_size = 0;
        int rc = apply_git_delta((const uint8_t *)base_data, base_size,
                                 (const uint8_t *)delta_buf, size,
                                 &resolved, &resolved_size);
        free(delta_buf);
        if (!base_borrowed)
            free(base_data);
        if (rc < 0)
            return -1;

        *type_out = base_type;
        *size_out = resolved_size;
        *data_out = resolved;
        if (cache_result && dcache_insert(&ctx->dcache, pack_idx, offset, base_type, data_out, size_out))
            *borrowed_out = 1;
        else
            *borrowed_out = 0;
        return 0;
    }

    if (obj_type == OBJ_REF_DELTA) {
        if (pos + 20 > data_end)
            return -1;
        uint8_t base_oid[20];
        memcpy(base_oid, pk->pack_map + pos, 20);
        pos += 20;

        char *delta_buf = NULL;
        if (inflate_pack_bytes(zs, pk->pack_map + pos, data_end - pos, size, &delta_buf) < 0)
            return -1;

        int base_type = 0;
        char *base_data = NULL;
        size_t base_size = 0;
        int base_borrowed = 0;
        if (read_object_oid(ctx, zs, base_oid, &base_type, &base_data,
                            &base_size, &base_borrowed, 1, depth + 1) < 0) {
            free(delta_buf);
            return -1;
        }

        char *resolved = NULL;
        size_t resolved_size = 0;
        int rc = apply_git_delta((const uint8_t *)base_data, base_size,
                                 (const uint8_t *)delta_buf, size,
                                 &resolved, &resolved_size);
        free(delta_buf);
        if (!base_borrowed)
            free(base_data);
        if (rc < 0)
            return -1;

        *type_out = base_type;
        *size_out = resolved_size;
        *data_out = resolved;
        if (cache_result && dcache_insert(&ctx->dcache, pack_idx, offset, base_type, data_out, size_out))
            *borrowed_out = 1;
        else
            *borrowed_out = 0;
        return 0;
    }

    return -1;
}

static int read_loose_object(native_ctx_t *ctx, z_stream *zs, const uint8_t oid[20],
                             int *type_out, char **data_out, size_t *size_out)
{
    char hex[41];
    oid_to_hex(oid, hex);
    size_t gdir_len = strlen(ctx->gitdir);
    char *obj_path = malloc(gdir_len + 64);
    if (!obj_path)
        return -1;
    snprintf(obj_path, gdir_len + 64, "%s/objects/%.2s/%s", ctx->gitdir, hex, hex + 2);

    int fd = open(obj_path, O_RDONLY);
    free(obj_path);
    if (fd < 0)
        return -1;

    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size <= 0) {
        close(fd);
        return -1;
    }
    size_t comp_len = (size_t)st.st_size;
    uint8_t *comp = malloc(comp_len);
    if (!comp) {
        close(fd);
        return -1;
    }
    size_t done = 0;
    while (done < comp_len) {
        ssize_t r = read(fd, comp + done, comp_len - done);
        if (r <= 0) {
            if (r < 0 && errno == EINTR)
                continue;
            free(comp);
            close(fd);
            return -1;
        }
        done += (size_t)r;
    }
    close(fd);

    if (inflateReset(zs) != Z_OK) {
        free(comp);
        return -1;
    }

    size_t out_cap = comp_len * 4 + 256;
    if (out_cap < 4096)
        out_cap = 4096;
    char *out = malloc(out_cap);
    if (!out) {
        free(comp);
        return -1;
    }
    zs->next_in = (Bytef *)comp;
    zs->avail_in = (uInt)comp_len;
    zs->next_out = (Bytef *)out;
    zs->avail_out = (uInt)(out_cap - 1);

    for (;;) {
        int zrc = inflate(zs, Z_FINISH);
        if (zrc == Z_STREAM_END)
            break;
        if (zrc != Z_OK && zrc != Z_BUF_ERROR) {
            free(out);
            free(comp);
            return -1;
        }
        if (zs->avail_out == 0) {
            size_t cur = (size_t)zs->total_out;
            size_t ncap = out_cap * 2;
            char *grown = realloc(out, ncap);
            if (!grown) {
                free(out);
                free(comp);
                return -1;
            }
            out = grown;
            out_cap = ncap;
            zs->next_out = (Bytef *)(out + cur);
            zs->avail_out = (uInt)(out_cap - 1 - cur);
        }
    }
    size_t total = (size_t)zs->total_out;
    free(comp);

    char *nul = memchr(out, '\0', total);
    if (!nul) {
        free(out);
        return -1;
    }
    char *sp = memchr(out, ' ', (size_t)(nul - out));
    if (!sp) {
        free(out);
        return -1;
    }
    *sp = '\0';
    int obj_type = 0;
    if (strcmp(out, "commit") == 0) obj_type = OBJ_COMMIT;
    else if (strcmp(out, "tree") == 0) obj_type = OBJ_TREE;
    else if (strcmp(out, "blob") == 0) obj_type = OBJ_BLOB;
    else if (strcmp(out, "tag") == 0) obj_type = OBJ_TAG;
    else {
        free(out);
        return -1;
    }

    char *endptr = NULL;
    unsigned long long payload_sz = strtoull(sp + 1, &endptr, 10);
    size_t hdr_len = (size_t)(nul - out) + 1;
    if (!endptr || endptr != nul || hdr_len + (size_t)payload_sz != total) {
        free(out);
        return -1;
    }

    memmove(out, out + hdr_len, (size_t)payload_sz);
    out[payload_sz] = '\0';
    *type_out = obj_type;
    *data_out = out;
    *size_out = (size_t)payload_sz;
    return 0;
}

static int read_object_oid(native_ctx_t *ctx, z_stream *zs, const uint8_t oid[20],
                           int *type_out, char **data_out, size_t *size_out,
                           int *borrowed_out, int cache_result, int depth)
{
    int pack_idx = -1;
    uint64_t offset = 0;
    int found = find_in_packs(ctx, oid, &pack_idx, &offset);
    if (found < 0)
        return -1;
    if (found > 0)
        return read_pack_entry(ctx, zs, pack_idx, offset, type_out, data_out,
                               size_out, borrowed_out, cache_result, depth);

    *borrowed_out = 0;
    return read_loose_object(ctx, zs, oid, type_out, data_out, size_out);
}

/* ---------------- Scope checks & config/ref parsing ---------------- */

static int stat_exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0;
}

static int read_small_file(const char *p, char **data_out, size_t *len_out)
{
    int fd = open(p, O_RDONLY);
    if (fd < 0)
        return -1;
    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return -1;
    }
    size_t sz = (size_t)st.st_size;
    char *buf = malloc(sz + 1);
    if (!buf) {
        close(fd);
        return -1;
    }
    size_t done = 0;
    while (done < sz) {
        ssize_t r = read(fd, buf + done, sz - done);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            free(buf);
            close(fd);
            return -1;
        }
        if (r == 0)
            break;
        done += (size_t)r;
    }
    close(fd);
    buf[done] = '\0';
    *data_out = buf;
    if (len_out)
        *len_out = done;
    return 0;
}

static int check_dir_has_entries(const char *dirpath)
{
    DIR *d = opendir(dirpath);
    if (!d)
        return 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        size_t plen = strlen(dirpath) + strlen(de->d_name) + 2;
        char *sub = malloc(plen);
        if (!sub) {
            closedir(d);
            return -1;
        }
        snprintf(sub, plen, "%s/%s", dirpath, de->d_name);
        struct stat st;
        if (lstat(sub, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                int r = check_dir_has_entries(sub);
                free(sub);
                if (r != 0) {
                    closedir(d);
                    return r;
                }
            } else {
                free(sub);
                closedir(d);
                return 1;
            }
        } else {
            free(sub);
        }
    }
    closedir(d);
    return 0;
}

static int check_local_config(const char *config_path, char *errbuf, size_t errlen)
{
    char *data = NULL;
    size_t len = 0;
    if (read_small_file(config_path, &data, &len) < 0)
        return PB_OK; /* missing local config is fine */

    char section[64] = { 0 };
    char *p = data;
    while (*p) {
        char *nl = strchr(p, '\n');
        if (nl)
            *nl = '\0';
        char *line = p;
        while (*line && isspace((unsigned char)*line))
            line++;

        if (*line == '\0' || *line == '#' || *line == ';') {
            /* comment or empty */
        } else if (*line == '[') {
            char *close = strchr(line + 1, ']');
            if (!close) {
                free(data);
                return PB_ERR_FALLBACK;
            }
            const char *s = line + 1;
            while (s < close && isspace((unsigned char)*s))
                s++;
            size_t slen = 0;
            while (s < close && !isspace((unsigned char)*s) && *s != '"' && slen + 1 < sizeof(section))
                section[slen++] = (char)tolower((unsigned char)*s++);
            section[slen] = '\0';
        } else {
            /* Parse key (up to '=', whitespace, '#', ';') */
            char key[128] = { 0 };
            size_t klen = 0;
            const char *k = line;
            while (*k && *k != '=' && !isspace((unsigned char)*k) && *k != '#' && *k != ';') {
                if (klen + 1 < sizeof(key))
                    key[klen++] = (char)tolower((unsigned char)*k);
                k++;
            }
            key[klen] = '\0';

            if (strcmp(section, "diff") == 0 ||
                strcmp(section, "blame") == 0 ||
                strcmp(section, "include") == 0 ||
                strcmp(section, "includeif") == 0 ||
                (strcmp(section, "core") == 0 && strcmp(key, "attributesfile") == 0)) {
                free(data);
                set_err(errbuf, errlen, "custom diff/blame/attribute/include configuration");
                return PB_ERR_UNSUPPORTED;
            }

            if (strcmp(section, "extensions") == 0) {
                free(data);
                return PB_ERR_FALLBACK;
            }
            if (strcmp(section, "core") == 0 && strcmp(key, "repositoryformatversion") == 0) {
                const char *eq = strchr(k, '=');
                if (eq) {
                    eq++;
                    while (*eq && isspace((unsigned char)*eq))
                        eq++;
                    if (*eq != '0' || (eq[1] != '\0' && !isspace((unsigned char)eq[1]) &&
                                      eq[1] != '#' && eq[1] != ';')) {
                        free(data);
                        return PB_ERR_FALLBACK;
                    }
                }
            }
        }

        if (!nl)
            break;
        p = nl + 1;
    }

    free(data);
    return PB_OK;
}

static int check_packed_refs(const char *packed_refs_path, const char *target_ref,
                             int *found_ref, uint8_t oid_out[20],
                             char *errbuf, size_t errlen)
{
    if (found_ref)
        *found_ref = 0;
    char *data = NULL;
    if (read_small_file(packed_refs_path, &data, NULL) < 0)
        return PB_OK;

    char *p = data;
    while (*p) {
        char *nl = strchr(p, '\n');
        if (nl)
            *nl = '\0';
        size_t llen = strlen(p);
        if (llen > 0 && p[llen - 1] == '\r')
            p[--llen] = '\0';
        if (p[0] != '#' && p[0] != '^' && llen > 41) {
            char *sp = strchr(p, ' ');
            if (sp && (sp - p) == 40) {
                char *refname = sp + 1;
                while (*refname == ' ')
                    refname++;
                if (strncmp(refname, "refs/replace/", 13) == 0) {
                    free(data);
                    set_err(errbuf, errlen, "replacement objects");
                    return PB_ERR_UNSUPPORTED;
                }
                if (target_ref && found_ref && !*found_ref && strcmp(refname, target_ref) == 0) {
                    *sp = '\0';
                    if (hex_to_oid(p, oid_out) == 0)
                        *found_ref = 1;
                }
            }
        }
        if (!nl)
            break;
        p = nl + 1;
    }
    free(data);
    return PB_OK;
}

static int resolve_ref_file(const char *gitdir, const char *refname, uint8_t oid_out[20])
{
    size_t gdir_len = strlen(gitdir);
    char cur[512];
    if (strlen(refname) >= sizeof(cur))
        return 0;
    strcpy(cur, refname);

    for (int depth = 0; depth < 8; depth++) {
        size_t plen = gdir_len + strlen(cur) + 4;
        char *p = malloc(plen);
        if (!p)
            return 0;
        snprintf(p, plen, "%s/%s", gitdir, cur);
        char *data = NULL;
        if (read_small_file(p, &data, NULL) == 0) {
            free(p);
            size_t len = strlen(data);
            while (len > 0 && (data[len - 1] == '\n' || data[len - 1] == '\r' || data[len - 1] == ' '))
                data[--len] = '\0';
            if (strncmp(data, "ref:", 4) == 0) {
                const char *next = data + 4;
                while (*next == ' ')
                    next++;
                if (strlen(next) >= sizeof(cur)) {
                    free(data);
                    return 0;
                }
                strcpy(cur, next);
                free(data);
                continue;
            }
            int ok = (len == 40 && hex_to_oid(data, oid_out) == 0);
            free(data);
            return ok;
        }
        free(p);

        /* Check packed-refs */
        char *pr = malloc(gdir_len + 32);
        if (!pr)
            return 0;
        snprintf(pr, gdir_len + 32, "%s/packed-refs", gitdir);
        int found = 0;
        check_packed_refs(pr, cur, &found, oid_out, NULL, 0);
        free(pr);
        return found;
    }
    return 0;
}

static int resolve_revision(const char *gitdir, const char *revision, uint8_t oid_out[20])
{
    size_t rlen = strlen(revision);
    if (rlen == 40 && hex_to_oid(revision, oid_out) == 0)
        return 1;

    if (strcmp(revision, "HEAD") == 0)
        return resolve_ref_file(gitdir, "HEAD", oid_out);

    /*
     * Git's ref_rev_parse_rules, in order: the first match wins, so a tag
     * shadows a branch of the same name. The bare "%s" rule only resolves
     * names Git considers safe outside refs/ (all-caps root refs such as
     * ORIG_HEAD), or full refs/... names.
     */
    static const char *const rules[] = {
        "%s", "refs/%s", "refs/tags/%s", "refs/heads/%s", "refs/remotes/%s", "refs/remotes/%s/HEAD"
    };
    int root_ref_syntax = rlen > 0;
    for (size_t i = 0; i < rlen; i++) {
        char ch = revision[i];
        if (!((ch >= 'A' && ch <= 'Z') || ch == '_' || ch == '-'))
            root_ref_syntax = 0;
    }
    char cand[512];
    for (size_t i = 0; i < sizeof(rules) / sizeof(rules[0]); i++) {
        if (i == 0 && !root_ref_syntax && strncmp(revision, "refs/", 5) != 0)
            continue;
        if (strlen(rules[i]) + rlen + 1 >= sizeof(cand))
            continue;
        snprintf(cand, sizeof(cand), rules[i], revision);
        if (resolve_ref_file(gitdir, cand, oid_out))
            return 1;
    }
    return 0;
}

static int load_packs(native_ctx_t *ctx)
{
    size_t gdir_len = strlen(ctx->gitdir);
    char *pack_dir = malloc(gdir_len + 32);
    if (!pack_dir)
        return PB_ERR_RUNTIME;
    snprintf(pack_dir, gdir_len + 32, "%s/objects/pack", ctx->gitdir);

    DIR *d = opendir(pack_dir);
    if (!d) {
        free(pack_dir);
        return PB_OK; /* no pack dir: loose objects only */
    }

    size_t cap = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        size_t nlen = strlen(de->d_name);
        if (nlen <= 4 || strcmp(de->d_name + nlen - 4, ".idx") != 0)
            continue;

        size_t base_len = strlen(pack_dir) + 1 + nlen + 8;
        char *idx_path = malloc(base_len);
        char *pack_path = malloc(base_len);
        if (!idx_path || !pack_path) {
            free(idx_path);
            free(pack_path);
            closedir(d);
            free(pack_dir);
            return PB_ERR_RUNTIME;
        }
        snprintf(idx_path, base_len, "%s/%s", pack_dir, de->d_name);
        snprintf(pack_path, base_len, "%s/%.*s.pack", pack_dir, (int)(nlen - 4), de->d_name);

        int idx_fd = open(idx_path, O_RDONLY);
        int pack_fd = open(pack_path, O_RDONLY);
        free(idx_path);
        free(pack_path);
        if (idx_fd < 0 || pack_fd < 0) {
            if (idx_fd >= 0) close(idx_fd);
            if (pack_fd >= 0) close(pack_fd);
            closedir(d);
            free(pack_dir);
            return PB_ERR_FALLBACK;
        }

        struct stat st_idx, st_pack;
        if (fstat(idx_fd, &st_idx) < 0 || fstat(pack_fd, &st_pack) < 0 ||
            st_idx.st_size < (off_t)(8 + 256 * 4 + 40) || st_pack.st_size < 32) {
            close(idx_fd);
            close(pack_fd);
            closedir(d);
            free(pack_dir);
            return PB_ERR_FALLBACK;
        }

        void *idx_map = mmap(NULL, (size_t)st_idx.st_size, PROT_READ, MAP_PRIVATE, idx_fd, 0);
        void *pack_map = mmap(NULL, (size_t)st_pack.st_size, PROT_READ, MAP_PRIVATE, pack_fd, 0);
        close(idx_fd);
        close(pack_fd);
        if (idx_map == MAP_FAILED || pack_map == MAP_FAILED) {
            if (idx_map != MAP_FAILED) munmap(idx_map, (size_t)st_idx.st_size);
            if (pack_map != MAP_FAILED) munmap(pack_map, (size_t)st_pack.st_size);
            closedir(d);
            free(pack_dir);
            return PB_ERR_FALLBACK;
        }

        const uint8_t *im = idx_map;
        const uint8_t *pm = pack_map;
        if (memcmp(im, "\xfftOc", 4) != 0 || read_be32(im + 4) != 2 ||
            memcmp(pm, "PACK", 4) != 0 || read_be32(pm + 4) != 2) {
            munmap(idx_map, (size_t)st_idx.st_size);
            munmap(pack_map, (size_t)st_pack.st_size);
            closedir(d);
            free(pack_dir);
            return PB_ERR_FALLBACK;
        }

        const uint8_t *fanout = im + 8;
        uint32_t num_obj = read_be32(fanout + 255 * 4);
        size_t min_idx_sz = 1032 + (size_t)num_obj * 28 + 40;
        if ((size_t)st_idx.st_size < min_idx_sz) {
            munmap(idx_map, (size_t)st_idx.st_size);
            munmap(pack_map, (size_t)st_pack.st_size);
            closedir(d);
            free(pack_dir);
            return PB_ERR_FALLBACK;
        }

        if (ctx->pack_count == cap) {
            size_t ncap = cap ? cap * 2 : 4;
            packfile_t *grown = realloc(ctx->packs, ncap * sizeof(packfile_t));
            if (!grown) {
                munmap(idx_map, (size_t)st_idx.st_size);
                munmap(pack_map, (size_t)st_pack.st_size);
                closedir(d);
                free(pack_dir);
                return PB_ERR_RUNTIME;
            }
            ctx->packs = grown;
            cap = ncap;
        }

        packfile_t *pk = &ctx->packs[ctx->pack_count++];
        pk->idx_map = im;
        pk->idx_size = (size_t)st_idx.st_size;
        pk->pack_map = pm;
        pk->pack_size = (size_t)st_pack.st_size;
        pk->num_objects = num_obj;
        pk->fanout = fanout;
        pk->oids = im + 1032;
        pk->ofs32 = pk->oids + (size_t)num_obj * 20 + (size_t)num_obj * 4;
        pk->ofs64 = pk->ofs32 + (size_t)num_obj * 4;
        size_t rem_bytes = pk->idx_size - min_idx_sz;
        pk->num_ofs64 = rem_bytes / 8;
    }

    closedir(d);
    free(pack_dir);
    return PB_OK;
}

/* ---------------- Tree OID memoization set & traversal ---------------- */

typedef struct {
    uint8_t oid[20];
    int occupied;
} tree_slot_t;

typedef struct {
    tree_slot_t *slots;
    size_t cap;
    size_t count;
} tree_set_t;

static uint64_t hash_raw_oid(const uint8_t oid[20])
{
    uint64_t h;
    memcpy(&h, oid, sizeof(h));
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    return h;
}

static int tree_set_contains(const tree_set_t *s, const uint8_t oid[20])
{
    if (s->cap == 0)
        return 0;
    size_t pos = (size_t)(hash_raw_oid(oid) & (s->cap - 1));
    while (s->slots[pos].occupied) {
        if (memcmp(s->slots[pos].oid, oid, 20) == 0)
            return 1;
        pos = (pos + 1) & (s->cap - 1);
    }
    return 0;
}

static int tree_set_insert(tree_set_t *s, const uint8_t oid[20])
{
    if ((s->count + 1) * 2 >= s->cap) {
        size_t ncap = s->cap ? s->cap * 2 : 256;
        tree_slot_t *nslots = calloc(ncap, sizeof(tree_slot_t));
        if (!nslots)
            return -1;
        for (size_t i = 0; i < s->cap; i++) {
            if (s->slots[i].occupied) {
                size_t p = (size_t)(hash_raw_oid(s->slots[i].oid) & (ncap - 1));
                while (nslots[p].occupied)
                    p = (p + 1) & (ncap - 1);
                nslots[p] = s->slots[i];
            }
        }
        free(s->slots);
        s->slots = nslots;
        s->cap = ncap;
    }
    size_t pos = (size_t)(hash_raw_oid(oid) & (s->cap - 1));
    while (s->slots[pos].occupied) {
        if (memcmp(s->slots[pos].oid, oid, 20) == 0)
            return 0;
        pos = (pos + 1) & (s->cap - 1);
    }
    memcpy(s->slots[pos].oid, oid, 20);
    s->slots[pos].occupied = 1;
    s->count++;
    return 0;
}

static int mode_is_dir(const char *mode, size_t mlen)
{
    return (mlen == 5 && memcmp(mode, "40000", 5) == 0) ||
           (mlen == 6 && memcmp(mode, "040000", 6) == 0);
}

static int mode_is_regular(const char *mode, size_t mlen)
{
    return mlen == 6 && (memcmp(mode, "100644", 6) == 0 || memcmp(mode, "100755", 6) == 0);
}

static int verify_tree_no_gitattributes(native_ctx_t *ctx, z_stream *zs,
                                        const uint8_t tree_oid[20], tree_set_t *clean,
                                        char *errbuf, size_t errlen)
{
    if (tree_set_contains(clean, tree_oid))
        return PB_OK;

    int type = 0;
    char *data = NULL;
    size_t size = 0;
    int borrowed = 0;
    if (read_object_oid(ctx, zs, tree_oid, &type, &data, &size, &borrowed, 1, 0) < 0 ||
        type != OBJ_TREE) {
        if (!borrowed)
            free(data);
        set_err(errbuf, errlen, "failed reading tree object");
        return PB_ERR_RUNTIME;
    }

    const uint8_t *p = (const uint8_t *)data;
    const uint8_t *end = p + size;
    while (p < end) {
        const uint8_t *sp = memchr(p, ' ', (size_t)(end - p));
        if (!sp) {
            if (!borrowed) free(data);
            set_err(errbuf, errlen, "malformed tree entry");
            return PB_ERR_RUNTIME;
        }
        const char *mode = (const char *)p;
        size_t mlen = (size_t)(sp - p);
        const uint8_t *name_p = sp + 1;
        const uint8_t *nul = memchr(name_p, '\0', (size_t)(end - name_p));
        if (!nul || (size_t)(end - (nul + 1)) < 20) {
            if (!borrowed) free(data);
            set_err(errbuf, errlen, "malformed tree entry");
            return PB_ERR_RUNTIME;
        }
        const char *name = (const char *)name_p;
        size_t nlen = (size_t)(nul - name_p);
        const uint8_t *entry_oid = nul + 1;
        p = entry_oid + 20;

        if (mode_is_dir(mode, mlen)) {
            int rc = verify_tree_no_gitattributes(ctx, zs, entry_oid, clean, errbuf, errlen);
            if (rc != PB_OK) {
                if (!borrowed) free(data);
                return rc;
            }
        } else if (nlen == 14 && memcmp(name, ".gitattributes", 14) == 0) {
            if (!borrowed) free(data);
            set_err(errbuf, errlen, "historical attributes");
            return PB_ERR_UNSUPPORTED;
        }
    }

    if (!borrowed)
        free(data);
    if (tree_set_insert(clean, tree_oid) < 0) {
        set_err(errbuf, errlen, "out of memory");
        return PB_ERR_RUNTIME;
    }
    return PB_OK;
}

static int lookup_target_in_tree(native_ctx_t *ctx, z_stream *zs,
                                 const uint8_t root_tree[20],
                                 const char *const *parts, const size_t *part_lens,
                                 size_t depth, int *tree_nonempty_out,
                                 uint8_t blob_oid_out[20], int *found_out,
                                 char *errbuf, size_t errlen)
{
    uint8_t cur_oid[20];
    memcpy(cur_oid, root_tree, 20);
    *found_out = 0;

    for (size_t level = 0; level < depth; level++) {
        int type = 0;
        char *data = NULL;
        size_t size = 0;
        int borrowed = 0;
        if (read_object_oid(ctx, zs, cur_oid, &type, &data, &size, &borrowed, 1, 0) < 0 ||
            type != OBJ_TREE) {
            if (!borrowed) free(data);
            set_err(errbuf, errlen, "failed reading tree object");
            return PB_ERR_RUNTIME;
        }
        if (level == 0)
            *tree_nonempty_out = (size > 0);

        const uint8_t *p = (const uint8_t *)data;
        const uint8_t *end = p + size;
        int matched = 0;
        while (p < end) {
            const uint8_t *sp = memchr(p, ' ', (size_t)(end - p));
            if (!sp) {
                if (!borrowed) free(data);
                return PB_ERR_RUNTIME;
            }
            const char *mode = (const char *)p;
            size_t mlen = (size_t)(sp - p);
            const uint8_t *name_p = sp + 1;
            const uint8_t *nul = memchr(name_p, '\0', (size_t)(end - name_p));
            if (!nul || (size_t)(end - (nul + 1)) < 20) {
                if (!borrowed) free(data);
                return PB_ERR_RUNTIME;
            }
            const char *name = (const char *)name_p;
            size_t nlen = (size_t)(nul - name_p);
            const uint8_t *entry_oid = nul + 1;
            p = entry_oid + 20;

            if (nlen == part_lens[level] && memcmp(name, parts[level], nlen) == 0) {
                if (level + 1 < depth) {
                    if (!mode_is_dir(mode, mlen)) {
                        if (!borrowed) free(data);
                        return PB_OK; /* component is not a directory -> absent */
                    }
                    memcpy(cur_oid, entry_oid, 20);
                    matched = 1;
                } else {
                    if (mode_is_dir(mode, mlen)) {
                        if (!borrowed) free(data);
                        return PB_OK; /* target is a directory -> absent */
                    }
                    if (!mode_is_regular(mode, mlen)) {
                        if (!borrowed) free(data);
                        set_err(errbuf, errlen, "non-regular file");
                        return PB_ERR_UNSUPPORTED;
                    }
                    memcpy(blob_oid_out, entry_oid, 20);
                    *found_out = 1;
                    matched = 1;
                }
                break;
            }
        }
        if (!borrowed)
            free(data);
        if (!matched)
            return PB_OK;
    }
    return PB_OK;
}

/* ---------------- Open / Commit Walk / Close ---------------- */

typedef struct {
    uint8_t commit_oid[20];
    uint8_t tree_oid[20];
} commit_rec_t;

static void native_close(pb_git_ctx_t *base_ctx)
{
    native_ctx_t *ctx = (native_ctx_t *)base_ctx;
    if (!ctx)
        return;
    for (size_t i = 0; i < ctx->pack_count; i++) {
        if (ctx->packs[i].idx_map)
            munmap((void *)(uintptr_t)ctx->packs[i].idx_map, ctx->packs[i].idx_size);
        if (ctx->packs[i].pack_map)
            munmap((void *)(uintptr_t)ctx->packs[i].pack_map, ctx->packs[i].pack_size);
    }
    free(ctx->packs);
    dcache_destroy(&ctx->dcache);
    free(ctx->gitdir);
    free(ctx);
}

static int native_load_blobs(pb_git_ctx_t *base_ctx, pb_history_t *hist,
                             const int32_t *blob_indices, size_t count, pb_pool_t *pool,
                             size_t *bytes_loaded_out, char *errbuf, size_t errlen);
static int native_load_commit_meta(pb_git_ctx_t *base_ctx, const pb_history_t *hist,
                                    const char *path, const int32_t *commit_indices, size_t count,
                                    pb_commit_meta_t *out_meta, char *errbuf, size_t errlen);

typedef struct {
    uint8_t blob_oid[20];
    int found;
    int tree_nonempty;
    int rc;
    char err[128];
} tree_check_res_t;

typedef struct {
    native_ctx_t *ctx;
    const commit_rec_t *rev_commits;
    size_t rev_count;
    size_t chunks;
    const char *const *parts;
    const size_t *part_lens;
    size_t depth;
    z_stream *streams;
    tree_set_t *cleans;
    tree_check_res_t *results;
} tree_check_ctx_t;

static void check_trees_slice(size_t chunk_idx, int worker_id, void *arg)
{
    tree_check_ctx_t *tctx = arg;
    size_t start = (chunk_idx * tctx->rev_count) / tctx->chunks;
    size_t end = ((chunk_idx + 1) * tctx->rev_count) / tctx->chunks;
    z_stream *zs = &tctx->streams[worker_id];
    tree_set_t *clean = &tctx->cleans[worker_id];

    int has_prev = 0;
    uint8_t prev_tree[20];

    for (size_t i = start; i < end; i++) {
        const commit_rec_t *rec = &tctx->rev_commits[tctx->rev_count - 1 - i];
        tree_check_res_t *res = &tctx->results[i];
        if (has_prev && memcmp(rec->tree_oid, prev_tree, 20) == 0) {
            *res = tctx->results[i - 1];
            continue;
        }
        int rc = verify_tree_no_gitattributes(tctx->ctx, zs, rec->tree_oid, clean,
                                              res->err, sizeof(res->err));
        if (rc != PB_OK) {
            res->rc = rc;
            return;
        }
        rc = lookup_target_in_tree(tctx->ctx, zs, rec->tree_oid, tctx->parts,
                                   tctx->part_lens, tctx->depth,
                                   &res->tree_nonempty, res->blob_oid,
                                   &res->found, res->err, sizeof(res->err));
        res->rc = rc;
        if (rc != PB_OK)
            return;
        memcpy(prev_tree, rec->tree_oid, 20);
        has_prev = 1;
    }
}

int pb_git_native_open(pb_git_ctx_t **ctx_out, const char *repo,
                       const char *revision, const char *path, pb_pool_t *pool,
                       pb_history_t *hist, char *errbuf, size_t errlen)
{
    memset(hist, 0, sizeof(*hist));
    *ctx_out = NULL;

    if (!pb_valid_revision_arg(revision)) {
        set_err(errbuf, errlen, "revision must not be an option");
        return PB_ERR_UNSUPPORTED;
    }
    if (!pb_valid_path_arg(path)) {
        set_err(errbuf, errlen, "requires a simple repository-relative path");
        return PB_ERR_UNSUPPORTED;
    }

    size_t repo_len = strlen(repo);
    char *gitdir = malloc(repo_len + 16);
    if (!gitdir) {
        set_err(errbuf, errlen, "out of memory");
        return PB_ERR_RUNTIME;
    }
    snprintf(gitdir, repo_len + 16, "%s/.git", repo);

    struct stat st;
    if (stat(gitdir, &st) != 0 || !S_ISDIR(st.st_mode)) {
        free(gitdir);
        return PB_ERR_FALLBACK;
    }

    int rc = pb_check_working_tree_attributes(repo, path, errbuf, errlen);
    if (rc != PB_OK) {
        free(gitdir);
        return rc;
    }

    size_t gdir_len = strlen(gitdir);
    char *pbuf = malloc(gdir_len + 64);
    if (!pbuf) {
        free(gitdir);
        set_err(errbuf, errlen, "out of memory");
        return PB_ERR_RUNTIME;
    }

    snprintf(pbuf, gdir_len + 64, "%s/shallow", gitdir);
    if (stat_exists(pbuf)) {
        free(pbuf);
        free(gitdir);
        set_err(errbuf, errlen, "shallow history");
        return PB_ERR_UNSUPPORTED;
    }

    snprintf(pbuf, gdir_len + 64, "%s/info/grafts", gitdir);
    if (stat_exists(pbuf)) {
        free(pbuf);
        free(gitdir);
        set_err(errbuf, errlen, "grafts or repository attributes");
        return PB_ERR_UNSUPPORTED;
    }

    snprintf(pbuf, gdir_len + 64, "%s/info/attributes", gitdir);
    if (stat_exists(pbuf)) {
        free(pbuf);
        free(gitdir);
        set_err(errbuf, errlen, "grafts or repository attributes");
        return PB_ERR_UNSUPPORTED;
    }

    snprintf(pbuf, gdir_len + 64, "%s/objects/info/alternates", gitdir);
    if (stat_exists(pbuf)) {
        free(pbuf);
        free(gitdir);
        return PB_ERR_FALLBACK;
    }

    snprintf(pbuf, gdir_len + 64, "%s/config", gitdir);
    rc = check_local_config(pbuf, errbuf, errlen);
    if (rc != PB_OK) {
        free(pbuf);
        free(gitdir);
        return rc;
    }

    snprintf(pbuf, gdir_len + 64, "%s/refs/replace", gitdir);
    int has_rep = check_dir_has_entries(pbuf);
    if (has_rep < 0) {
        free(pbuf);
        free(gitdir);
        set_err(errbuf, errlen, "out of memory");
        return PB_ERR_RUNTIME;
    }
    if (has_rep > 0) {
        free(pbuf);
        free(gitdir);
        set_err(errbuf, errlen, "replacement objects");
        return PB_ERR_UNSUPPORTED;
    }

    snprintf(pbuf, gdir_len + 64, "%s/packed-refs", gitdir);
    rc = check_packed_refs(pbuf, NULL, NULL, NULL, errbuf, errlen);
    if (rc != PB_OK) {
        free(pbuf);
        free(gitdir);
        return rc;
    }
    free(pbuf);

    uint8_t head_oid[20];
    if (!resolve_revision(gitdir, revision, head_oid)) {
        free(gitdir);
        return PB_ERR_FALLBACK;
    }

    native_ctx_t *ctx = calloc(1, sizeof(native_ctx_t));
    if (!ctx) {
        free(gitdir);
        set_err(errbuf, errlen, "out of memory");
        return PB_ERR_RUNTIME;
    }
    ctx->base.backend_name = "native";
    ctx->base.load_blobs = native_load_blobs;
    ctx->base.load_commit_meta = native_load_commit_meta;
    ctx->base.close_fn = native_close;
    ctx->gitdir = gitdir;
    pthread_mutex_init(&ctx->dcache.mu, NULL);

    rc = load_packs(ctx);
    if (rc != PB_OK) {
        native_close(&ctx->base);
        return rc;
    }

    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (inflateInit(&zs) != Z_OK) {
        native_close(&ctx->base);
        set_err(errbuf, errlen, "zlib init failed");
        return PB_ERR_RUNTIME;
    }

    /* Peel tag if needed */
    uint8_t cur_oid[20];
    memcpy(cur_oid, head_oid, 20);
    for (int peel = 0; peel < 8; peel++) {
        int type = 0;
        char *data = NULL;
        size_t size = 0;
        int borrowed = 0;
        if (read_object_oid(ctx, &zs, cur_oid, &type, &data, &size, &borrowed, 0, 0) < 0) {
            if (!borrowed) free(data);
            inflateEnd(&zs);
            native_close(&ctx->base);
            return PB_ERR_FALLBACK;
        }
        if (type == OBJ_COMMIT) {
            if (!borrowed) free(data);
            break;
        }
        if (type == OBJ_TAG && size >= 48 && strncmp(data, "object ", 7) == 0) {
            int ok = (hex_to_oid(data + 7, cur_oid) == 0);
            if (!borrowed) free(data);
            if (!ok) {
                inflateEnd(&zs);
                native_close(&ctx->base);
                return PB_ERR_FALLBACK;
            }
            continue;
        }
        if (!borrowed) free(data);
        inflateEnd(&zs);
        native_close(&ctx->base);
        return PB_ERR_FALLBACK;
    }

    /* Walk backward from HEAD commit to root */
    commit_rec_t *rev_commits = NULL;
    size_t rev_count = 0;
    size_t rev_cap = 0;

    for (;;) {
        int type = 0;
        char *data = NULL;
        size_t size = 0;
        int borrowed = 0;
        if (read_object_oid(ctx, &zs, cur_oid, &type, &data, &size, &borrowed, 0, 0) < 0 ||
            type != OBJ_COMMIT) {
            if (!borrowed) free(data);
            free(rev_commits);
            inflateEnd(&zs);
            native_close(&ctx->base);
            set_err(errbuf, errlen, "failed reading commit object");
            return PB_ERR_RUNTIME;
        }

        uint8_t tree_oid[20];
        uint8_t parent_oid[20];
        int has_tree = 0;
        int parents = 0;
        const char *p = data;
        const char *end = data + size;
        while (p < end) {
            const char *nl = memchr(p, '\n', (size_t)(end - p));
            size_t llen = nl ? (size_t)(nl - p) : (size_t)(end - p);
            if (llen == 0)
                break; /* blank line ends commit header */
            if (llen == 45 && memcmp(p, "tree ", 5) == 0) {
                if (hex_to_oid(p + 5, tree_oid) == 0)
                    has_tree = 1;
            } else if (llen == 47 && memcmp(p, "parent ", 7) == 0) {
                parents++;
                if (parents > 1) {
                    if (!borrowed) free(data);
                    free(rev_commits);
                    inflateEnd(&zs);
                    native_close(&ctx->base);
                    set_err(errbuf, errlen, "merge commits");
                    return PB_ERR_UNSUPPORTED;
                }
                if (hex_to_oid(p + 7, parent_oid) < 0) {
                    if (!borrowed) free(data);
                    free(rev_commits);
                    inflateEnd(&zs);
                    native_close(&ctx->base);
                    return PB_ERR_RUNTIME;
                }
            }
            if (!nl)
                break;
            p = nl + 1;
        }
        if (!borrowed)
            free(data);

        if (!has_tree) {
            free(rev_commits);
            inflateEnd(&zs);
            native_close(&ctx->base);
            set_err(errbuf, errlen, "commit missing tree");
            return PB_ERR_RUNTIME;
        }

        if (rev_count == rev_cap) {
            size_t ncap = rev_cap ? rev_cap * 2 : 128;
            commit_rec_t *grown = realloc(rev_commits, ncap * sizeof(commit_rec_t));
            if (!grown) {
                free(rev_commits);
                inflateEnd(&zs);
                native_close(&ctx->base);
                set_err(errbuf, errlen, "out of memory");
                return PB_ERR_RUNTIME;
            }
            rev_commits = grown;
            rev_cap = ncap;
        }
        memcpy(rev_commits[rev_count].commit_oid, cur_oid, 20);
        memcpy(rev_commits[rev_count].tree_oid, tree_oid, 20);
        rev_count++;

        if (parents == 0)
            break;
        memcpy(cur_oid, parent_oid, 20);
    }

    /* Split path into components */
    size_t depth = 1;
    for (const char *s = path; *s; s++) {
        if (*s == '/')
            depth++;
    }
    const char **parts = malloc(depth * sizeof(char *));
    size_t *part_lens = malloc(depth * sizeof(size_t));
    if (!parts || !part_lens) {
        free(parts);
        free(part_lens);
        free(rev_commits);
        inflateEnd(&zs);
        native_close(&ctx->base);
        set_err(errbuf, errlen, "out of memory");
        return PB_ERR_RUNTIME;
    }
    {
        const char *seg = path;
        for (size_t i = 0; i < depth; i++) {
            const char *sl = strchr(seg, '/');
            parts[i] = seg;
            part_lens[i] = sl ? (size_t)(sl - seg) : strlen(seg);
            if (sl)
                seg = sl + 1;
        }
    }

    hist->commit_count = rev_count;
    hist->commits = malloc(rev_count * sizeof(*hist->commits));
    hist->blob_idx = malloc(rev_count * sizeof(int32_t));
    if (!hist->commits || !hist->blob_idx) {
        free(parts);
        free(part_lens);
        free(rev_commits);
        inflateEnd(&zs);
        pb_history_free(hist);
        native_close(&ctx->base);
        set_err(errbuf, errlen, "out of memory");
        return PB_ERR_RUNTIME;
    }

    tree_set_t clean = { NULL, 0, 0 };
    pb_oid_map_t blob_map = { NULL, 0, 0 };
    size_t blob_cap = 0;

    int seen = 0;
    int nw = (pool && pool->num_workers > 0) ? pool->num_workers : 1;

    if (nw > 1 && rev_count >= 16) {
        size_t chunks = (size_t)nw;
        if (chunks > rev_count / 2)
            chunks = rev_count / 2;
        if (chunks < 2)
            chunks = 2;

        tree_check_res_t *results = calloc(rev_count, sizeof(tree_check_res_t));
        z_stream *t_streams = calloc((size_t)nw, sizeof(z_stream));
        tree_set_t *t_cleans = calloc((size_t)nw, sizeof(tree_set_t));
        if (!results || !t_streams || !t_cleans) {
            free(results);
            free(t_streams);
            free(t_cleans);
            set_err(errbuf, errlen, "out of memory");
            rc = PB_ERR_RUNTIME;
            goto tree_fail;
        }
        for (int w = 0; w < nw; w++) {
            if (inflateInit(&t_streams[w]) != Z_OK) {
                for (int k = 0; k < w; k++)
                    inflateEnd(&t_streams[k]);
                free(results);
                free(t_streams);
                free(t_cleans);
                set_err(errbuf, errlen, "zlib init failed");
                rc = PB_ERR_RUNTIME;
                goto tree_fail;
            }
        }

        tree_check_ctx_t tctx = {
            .ctx = ctx,
            .rev_commits = rev_commits,
            .rev_count = rev_count,
            .chunks = chunks,
            .parts = parts,
            .part_lens = part_lens,
            .depth = depth,
            .streams = t_streams,
            .cleans = t_cleans,
            .results = results
        };
        pb_pool_parallel_for(pool, chunks, check_trees_slice, &tctx);

        for (int w = 0; w < nw; w++) {
            inflateEnd(&t_streams[w]);
            free(t_cleans[w].slots);
        }
        free(t_streams);
        free(t_cleans);

        for (size_t i = 0; i < rev_count; i++) {
            const commit_rec_t *rec = &rev_commits[rev_count - 1 - i];
            oid_to_hex(rec->commit_oid, hist->commits[i]);

            const tree_check_res_t *res = &results[i];
            if (res->rc != PB_OK) {
                set_err(errbuf, errlen, "%s", res->err);
                rc = res->rc;
                free(results);
                goto tree_fail;
            }
            int32_t found_idx = -1;
            if (res->found) {
                char bhex[41];
                oid_to_hex(res->blob_oid, bhex);
                found_idx = pb_intern_blob_oid(hist, &blob_map, &blob_cap, bhex, 40);
                if (found_idx < 0) {
                    set_err(errbuf, errlen, "out of memory");
                    rc = PB_ERR_RUNTIME;
                    free(results);
                    goto tree_fail;
                }
            }
            if (found_idx < 0 && res->tree_nonempty) {
                set_err(errbuf, errlen, "target absent from a nonempty tree; possible rename ancestry");
                rc = PB_ERR_UNSUPPORTED;
                free(results);
                goto tree_fail;
            }
            if (found_idx < 0 && seen) {
                set_err(errbuf, errlen, "whole-file deletion/recreation");
                rc = PB_ERR_UNSUPPORTED;
                free(results);
                goto tree_fail;
            }
            seen |= (found_idx >= 0);
            hist->blob_idx[i] = found_idx;
        }
        free(results);
    } else {
        int32_t prev_found_idx = -1;
        int prev_nonempty = 0;
        uint8_t prev_tree[20];
        int has_prev = 0;

        for (size_t i = 0; i < rev_count; i++) {
            const commit_rec_t *rec = &rev_commits[rev_count - 1 - i];
            oid_to_hex(rec->commit_oid, hist->commits[i]);

            int32_t found_idx = -1;
            int tree_nonempty = 0;

            if (has_prev && memcmp(rec->tree_oid, prev_tree, 20) == 0) {
                found_idx = prev_found_idx;
                tree_nonempty = prev_nonempty;
            } else {
                rc = verify_tree_no_gitattributes(ctx, &zs, rec->tree_oid, &clean, errbuf, errlen);
                if (rc != PB_OK)
                    goto tree_fail;

                uint8_t blob_oid[20];
                int found = 0;
                rc = lookup_target_in_tree(ctx, &zs, rec->tree_oid, parts, part_lens, depth,
                                           &tree_nonempty, blob_oid, &found, errbuf, errlen);
                if (rc != PB_OK)
                    goto tree_fail;

                if (found) {
                    char bhex[41];
                    oid_to_hex(blob_oid, bhex);
                    found_idx = pb_intern_blob_oid(hist, &blob_map, &blob_cap, bhex, 40);
                    if (found_idx < 0) {
                        set_err(errbuf, errlen, "out of memory");
                        rc = PB_ERR_RUNTIME;
                        goto tree_fail;
                    }
                }
                memcpy(prev_tree, rec->tree_oid, 20);
                prev_found_idx = found_idx;
                prev_nonempty = tree_nonempty;
                has_prev = 1;
            }

            if (found_idx < 0 && tree_nonempty) {
                set_err(errbuf, errlen, "target absent from a nonempty tree; possible rename ancestry");
                rc = PB_ERR_UNSUPPORTED;
                goto tree_fail;
            }
            if (found_idx < 0 && seen) {
                set_err(errbuf, errlen, "whole-file deletion/recreation");
                rc = PB_ERR_UNSUPPORTED;
                goto tree_fail;
            }
            seen |= (found_idx >= 0);
            hist->blob_idx[i] = found_idx;
        }
    }

    if (!seen) {
        set_err(errbuf, errlen, "target file does not exist");
        rc = PB_ERR_UNSUPPORTED;
        goto tree_fail;
    }

    free(clean.slots);
    pb_oid_map_free(&blob_map);
    free(parts);
    free(part_lens);
    free(rev_commits);
    inflateEnd(&zs);
    *ctx_out = &ctx->base;
    return PB_OK;

tree_fail:
    free(clean.slots);
    pb_oid_map_free(&blob_map);
    free(parts);
    free(part_lens);
    free(rev_commits);
    inflateEnd(&zs);
    pb_history_free(hist);
    native_close(&ctx->base);
    return rc;
}

/* ---------------- Parallel Blob Decompression ---------------- */

typedef struct {
    native_ctx_t *ctx;
    pb_history_t *hist;
    const int32_t *todo;
    z_stream *streams;
    atomic_size_t bytes_loaded;
    atomic_int found_nul;
    atomic_int failed;
} blob_load_ctx_t;

static void load_blob_task(size_t i, int worker_id, void *arg)
{
    blob_load_ctx_t *bctx = arg;
    if (atomic_load_explicit(&bctx->failed, memory_order_relaxed) ||
        atomic_load_explicit(&bctx->found_nul, memory_order_relaxed))
        return;

    int32_t bidx = bctx->todo[i];
    pb_blob_t *b = &bctx->hist->unique_blobs[bidx];
    uint8_t oid[20];
    if (hex_to_oid(b->oid, oid) < 0) {
        atomic_store_explicit(&bctx->failed, 1, memory_order_relaxed);
        return;
    }

    int type = 0;
    char *data = NULL;
    size_t size = 0;
    int borrowed = 0;
    if (read_object_oid(bctx->ctx, &bctx->streams[worker_id], oid,
                        &type, &data, &size, &borrowed, 1, 0) < 0 ||
        type != OBJ_BLOB) {
        if (!borrowed)
            free(data);
        atomic_store_explicit(&bctx->failed, 1, memory_order_relaxed);
        return;
    }

    if (size > 0 && memchr(data, '\0', size) != NULL) {
        if (!borrowed)
            free(data);
        atomic_store_explicit(&bctx->found_nul, 1, memory_order_relaxed);
        return;
    }

    if (borrowed) {
        char *copy = malloc(size + 1);
        if (!copy) {
            atomic_store_explicit(&bctx->failed, 1, memory_order_relaxed);
            return;
        }
        memcpy(copy, data, size);
        copy[size] = '\0';
        data = copy;
    }

    b->data = data;
    b->size = size;
    b->line_count = pb_line_count(data, size);
    b->loaded = 1;
    atomic_fetch_add_explicit(&bctx->bytes_loaded, size, memory_order_relaxed);
}

static int native_load_blobs(pb_git_ctx_t *base_ctx, pb_history_t *hist,
                             const int32_t *blob_indices, size_t count, pb_pool_t *pool,
                             size_t *bytes_loaded_out, char *errbuf, size_t errlen)
{
    native_ctx_t *ctx = (native_ctx_t *)base_ctx;
    if (bytes_loaded_out)
        *bytes_loaded_out = 0;
    if (!count)
        return PB_OK;

    int32_t *todo = malloc(count * sizeof(int32_t));
    if (!todo) {
        set_err(errbuf, errlen, "out of memory");
        return PB_ERR_RUNTIME;
    }
    size_t todo_n = 0;
    for (size_t i = 0; i < count; i++) {
        int32_t idx = blob_indices[i];
        if (idx >= 0 && (size_t)idx < hist->unique_blob_count && !hist->unique_blobs[idx].loaded)
            todo[todo_n++] = idx;
    }
    if (todo_n == 0) {
        free(todo);
        return PB_OK;
    }

    int nw = (pool && pool->num_workers > 0) ? pool->num_workers : 1;
    z_stream *streams = calloc((size_t)nw, sizeof(z_stream));
    if (!streams) {
        free(todo);
        set_err(errbuf, errlen, "out of memory");
        return PB_ERR_RUNTIME;
    }
    for (int w = 0; w < nw; w++) {
        if (inflateInit(&streams[w]) != Z_OK) {
            for (int k = 0; k < w; k++)
                inflateEnd(&streams[k]);
            free(streams);
            free(todo);
            set_err(errbuf, errlen, "zlib init failed");
            return PB_ERR_RUNTIME;
        }
    }

    blob_load_ctx_t bctx = {
        .ctx = ctx,
        .hist = hist,
        .todo = todo,
        .streams = streams,
        .bytes_loaded = 0,
        .found_nul = 0,
        .failed = 0
    };
    pb_pool_parallel_for(pool, todo_n, load_blob_task, &bctx);

    for (int w = 0; w < nw; w++)
        inflateEnd(&streams[w]);
    free(streams);
    free(todo);

    if (atomic_load_explicit(&bctx.found_nul, memory_order_relaxed)) {
        set_err(errbuf, errlen, "binary NUL content");
        return PB_ERR_UNSUPPORTED;
    }
    if (atomic_load_explicit(&bctx.failed, memory_order_relaxed)) {
        set_err(errbuf, errlen, "failed reading blob object");
        return PB_ERR_RUNTIME;
    }

    if (bytes_loaded_out)
        *bytes_loaded_out = atomic_load_explicit(&bctx.bytes_loaded, memory_order_relaxed);
    return PB_OK;
}

static int native_load_commit_meta(pb_git_ctx_t *base_ctx, const pb_history_t *hist,
                                   const char *path, const int32_t *commit_indices, size_t count,
                                   pb_commit_meta_t *out_meta, char *errbuf, size_t errlen)
{
    native_ctx_t *ctx = (native_ctx_t *)base_ctx;
    if (!count)
        return PB_OK;

    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (inflateInit(&zs) != Z_OK) {
        set_err(errbuf, errlen, "zlib init failed");
        return PB_ERR_RUNTIME;
    }

    for (size_t i = 0; i < count; i++) {
        int32_t cidx = commit_indices[i];
        if (cidx < 0 || (size_t)cidx >= hist->commit_count || out_meta[cidx].meta_block)
            continue;
        uint8_t oid[20];
        if (hex_to_oid(hist->commits[cidx], oid) < 0) {
            inflateEnd(&zs);
            set_err(errbuf, errlen, "invalid commit hex");
            return PB_ERR_RUNTIME;
        }
        int type = 0;
        char *data = NULL;
        size_t size = 0;
        int borrowed = 0;
        if (read_object_oid(ctx, &zs, oid, &type, &data, &size, &borrowed, 0, 0) < 0 ||
            type != OBJ_COMMIT) {
            if (!borrowed) free(data);
            inflateEnd(&zs);
            set_err(errbuf, errlen, "failed reading commit metadata");
            return PB_ERR_RUNTIME;
        }
        int rc = pb_format_commit_meta(data, size, hist, cidx, path, &out_meta[cidx]);
        if (!borrowed) free(data);
        if (rc < 0) {
            inflateEnd(&zs);
            set_err(errbuf, errlen, "out of memory formatting commit metadata");
            return PB_ERR_RUNTIME;
        }
    }

    inflateEnd(&zs);
    return PB_OK;
}
