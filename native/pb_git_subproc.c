#define _POSIX_C_SOURCE 200809L

#include "pb_git.h"
#include "pb_intervals.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static void set_err(char *errbuf, size_t errlen, const char *fmt, ...)
{
    if (!errbuf || errlen == 0)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(errbuf, errlen, fmt, ap);
    va_end(ap);
}

int pb_valid_revision_arg(const char *rev)
{
    return rev && rev[0] != '\0' && rev[0] != '-';
}

int pb_valid_path_arg(const char *path)
{
    if (!path || path[0] == '\0' || path[0] == '-' || path[0] == '/')
        return 0;
    for (const char *p = path; *p; p++) {
        if (*p == ':' || *p == '\n' || *p == '\r')
            return 0;
    }
    const char *seg = path;
    while (*seg) {
        const char *slash = strchr(seg, '/');
        size_t len = slash ? (size_t)(slash - seg) : strlen(seg);
        if (len == 2 && seg[0] == '.' && seg[1] == '.')
            return 0;
        if (!slash)
            break;
        seg = slash + 1;
    }
    return 1;
}

static int is_exec_file(const char *p)
{
    struct stat st;
    if (stat(p, &st) != 0)
        return 0;
    if (!S_ISREG(st.st_mode))
        return 0;
    return access(p, X_OK) == 0;
}

static char *find_in_path(const char *name)
{
    if (strchr(name, '/'))
        return strdup(name);
    const char *path_env = getenv("PATH");
    if (!path_env)
        path_env = "/usr/bin:/bin";
    size_t nlen = strlen(name);
    const char *p = path_env;
    while (*p) {
        const char *colon = strchr(p, ':');
        size_t dlen = colon ? (size_t)(colon - p) : strlen(p);
        const char *dir = dlen ? p : ".";
        size_t actual_dlen = dlen ? dlen : 1;
        char *cand = malloc(actual_dlen + 1 + nlen + 1);
        if (!cand)
            return NULL;
        memcpy(cand, dir, actual_dlen);
        cand[actual_dlen] = '/';
        memcpy(cand + actual_dlen + 1, name, nlen + 1);
        if (is_exec_file(cand))
            return cand;
        free(cand);
        if (!colon)
            break;
        p = colon + 1;
    }
    return strdup(name);
}

static char *resolve_git_binary(void)
{
    const char *override = getenv("PARALLEL_BLAME_GIT");
    if (override && override[0] != '\0')
        return find_in_path(override);

    char *found = find_in_path("git");
    if (!found)
        return NULL;

#ifdef __APPLE__
    char rp[PATH_MAX];
    if (realpath(found, rp) && strcmp(rp, "/usr/bin/git") == 0) {
        char dev_buf[PATH_MAX];
        const char *dev = getenv("DEVELOPER_DIR");
        if (!dev || dev[0] == '\0') {
            if (realpath("/var/db/xcode_select_link", dev_buf))
                dev = dev_buf;
            else
                dev = "/Library/Developer/CommandLineTools";
        }
        size_t dlen = strlen(dev);
        char *real_git = malloc(dlen + 16);
        if (real_git) {
            snprintf(real_git, dlen + 16, "%s/usr/bin/git", dev);
            if (is_exec_file(real_git)) {
                free(found);
                return real_git;
            }
            free(real_git);
        }
    }
#endif
    return found;
}

static char **build_git_env(void)
{
    size_t count = 0;
    for (char **e = environ; e && *e; e++) {
        if (strncmp(*e, "GIT_", 4) != 0)
            count++;
    }
    char **envp = calloc(count + 5, sizeof(char *));
    if (!envp)
        return NULL;
    size_t idx = 0;
    for (char **e = environ; e && *e; e++) {
        if (strncmp(*e, "GIT_", 4) != 0) {
            envp[idx] = strdup(*e);
            if (!envp[idx]) {
                for (size_t k = 0; k < idx; k++)
                    free(envp[k]);
                free(envp);
                return NULL;
            }
            idx++;
        }
    }
    const char *extras[4] = {
        "GIT_CONFIG_NOSYSTEM=1",
        "GIT_CONFIG_GLOBAL=/dev/null",
        "LC_ALL=C",
        "GIT_NO_REPLACE_OBJECTS=1"
    };
    for (int i = 0; i < 4; i++) {
        envp[idx] = strdup(extras[i]);
        if (!envp[idx]) {
            for (size_t k = 0; k < idx; k++)
                free(envp[k]);
            free(envp);
            return NULL;
        }
        idx++;
    }
    envp[idx] = NULL;
    return envp;
}

static void free_env(char **envp)
{
    if (!envp)
        return;
    for (char **e = envp; *e; e++)
        free(*e);
    free(envp);
}

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} buf_t;

static int buf_append(buf_t *b, const char *src, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t ncap = b->cap ? b->cap * 2 : 4096;
        while (ncap < b->len + n + 1)
            ncap *= 2;
        char *grown = realloc(b->data, ncap);
        if (!grown)
            return -1;
        b->data = grown;
        b->cap = ncap;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
    b->data[b->len] = '\0';
    return 0;
}

typedef struct {
    pid_t pid;
    int in_fd;
    int out_fd;
    int err_fd;
    buf_t out;
    buf_t err;
    int status;
    int reaped;
} subproc_t;

static int spawn_git(subproc_t *sp, const char *git_bin, char *const envp[],
                     const char *repo, int need_stdin, int capture_err,
                     const char *const extra_args[])
{
    memset(sp, 0, sizeof(*sp));
    sp->pid = -1;
    sp->in_fd = -1;
    sp->out_fd = -1;
    sp->err_fd = -1;

    int extra_n = 0;
    while (extra_args[extra_n])
        extra_n++;

    const char **argv = malloc((size_t)(extra_n + 6) * sizeof(char *));
    if (!argv)
        return -1;
    argv[0] = git_bin;
    argv[1] = "-c";
    argv[2] = "core.attributesFile=/dev/null";
    argv[3] = "-C";
    argv[4] = repo;
    for (int i = 0; i <= extra_n; i++)
        argv[5 + i] = extra_args[i];

    int in_p[2] = { -1, -1 };
    int out_p[2] = { -1, -1 };
    int err_p[2] = { -1, -1 };

    if (need_stdin && pipe(in_p) < 0)
        goto fail;
    if (pipe(out_p) < 0)
        goto fail;
    if (capture_err && pipe(err_p) < 0)
        goto fail;

    pid_t pid = fork();
    if (pid < 0)
        goto fail;
    if (pid == 0) {
        if (need_stdin) {
            dup2(in_p[0], STDIN_FILENO);
            close(in_p[0]);
            close(in_p[1]);
        } else {
            int dn = open("/dev/null", O_RDONLY);
            if (dn >= 0) {
                dup2(dn, STDIN_FILENO);
                close(dn);
            }
        }
        dup2(out_p[1], STDOUT_FILENO);
        close(out_p[0]);
        close(out_p[1]);
        if (capture_err) {
            dup2(err_p[1], STDERR_FILENO);
            close(err_p[0]);
            close(err_p[1]);
        } else {
            int dn = open("/dev/null", O_WRONLY);
            if (dn >= 0) {
                dup2(dn, STDERR_FILENO);
                close(dn);
            }
        }
        execve(git_bin, (char *const *)argv, envp);
        _exit(127);
    }

    free(argv);
    sp->pid = pid;
    if (need_stdin) {
        close(in_p[0]);
        sp->in_fd = in_p[1];
    }
    close(out_p[1]);
    sp->out_fd = out_p[0];
    if (capture_err) {
        close(err_p[1]);
        sp->err_fd = err_p[0];
    }
    return 0;

fail:
    free(argv);
    if (in_p[0] >= 0) close(in_p[0]);
    if (in_p[1] >= 0) close(in_p[1]);
    if (out_p[0] >= 0) close(out_p[0]);
    if (out_p[1] >= 0) close(out_p[1]);
    if (err_p[0] >= 0) close(err_p[0]);
    if (err_p[1] >= 0) close(err_p[1]);
    return -1;
}

static void close_subproc(subproc_t *sp)
{
    if (sp->in_fd >= 0) {
        close(sp->in_fd);
        sp->in_fd = -1;
    }
    if (sp->out_fd >= 0) {
        close(sp->out_fd);
        sp->out_fd = -1;
    }
    if (sp->err_fd >= 0) {
        close(sp->err_fd);
        sp->err_fd = -1;
    }
    if (sp->pid > 0 && !sp->reaped) {
        int st = 0;
        while (waitpid(sp->pid, &st, 0) < 0 && errno == EINTR)
            ;
        sp->status = st;
        sp->reaped = 1;
    }
    free(sp->out.data);
    free(sp->err.data);
    sp->out.data = NULL;
    sp->err.data = NULL;
}

static int drain_all(subproc_t *procs, size_t n)
{
    struct pollfd pfds[16];
    buf_t *bufs[16];
    int *fdptrs[16];
    if (n * 2 > 16)
        return -1;

    for (;;) {
        nfds_t nfds = 0;
        for (size_t i = 0; i < n; i++) {
            if (procs[i].out_fd >= 0) {
                pfds[nfds].fd = procs[i].out_fd;
                pfds[nfds].events = POLLIN;
                pfds[nfds].revents = 0;
                bufs[nfds] = &procs[i].out;
                fdptrs[nfds] = &procs[i].out_fd;
                nfds++;
            }
            if (procs[i].err_fd >= 0) {
                pfds[nfds].fd = procs[i].err_fd;
                pfds[nfds].events = POLLIN;
                pfds[nfds].revents = 0;
                bufs[nfds] = &procs[i].err;
                fdptrs[nfds] = &procs[i].err_fd;
                nfds++;
            }
        }
        if (nfds == 0)
            break;
        int rc = poll(pfds, nfds, -1);
        if (rc < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        char tmp[16384];
        for (nfds_t i = 0; i < nfds; i++) {
            if (pfds[i].revents & (POLLIN | POLLHUP | POLLERR)) {
                ssize_t r = read(pfds[i].fd, tmp, sizeof(tmp));
                if (r > 0) {
                    if (buf_append(bufs[i], tmp, (size_t)r) < 0)
                        return -1;
                } else if (r == 0 || (r < 0 && errno != EINTR)) {
                    close(*fdptrs[i]);
                    *fdptrs[i] = -1;
                }
            }
        }
    }

    for (size_t i = 0; i < n; i++) {
        if (procs[i].pid > 0 && !procs[i].reaped) {
            int st = 0;
            while (waitpid(procs[i].pid, &st, 0) < 0 && errno == EINTR)
                ;
            procs[i].status = st;
            procs[i].reaped = 1;
        }
    }
    return 0;
}

static int proc_ok(const subproc_t *sp)
{
    return WIFEXITED(sp->status) && WEXITSTATUS(sp->status) == 0;
}

static int ci_starts_with(const char *s, const char *prefix)
{
    while (*prefix) {
        if (tolower((unsigned char)*s) != (unsigned char)*prefix)
            return 0;
        s++;
        prefix++;
    }
    return 1;
}

static int path_exists_stat(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0;
}

int pb_check_working_tree_attributes(const char *root, const char *path,
                                     char *errbuf, size_t errlen)
{
    size_t root_len = strlen(root);
    size_t path_len = strlen(path);
    char *attr_path = malloc(root_len + path_len + 32);
    if (!attr_path) {
        set_err(errbuf, errlen, "out of memory");
        return PB_ERR_RUNTIME;
    }
    snprintf(attr_path, root_len + path_len + 32, "%s/.gitattributes", root);
    if (path_exists_stat(attr_path)) {
        free(attr_path);
        set_err(errbuf, errlen, "working-tree attributes");
        return PB_ERR_UNSUPPORTED;
    }
    for (size_t i = 0; i < path_len; i++) {
        if (path[i] == '/') {
            memcpy(attr_path, root, root_len);
            attr_path[root_len] = '/';
            memcpy(attr_path + root_len + 1, path, i);
            memcpy(attr_path + root_len + 1 + i, "/.gitattributes", 16);
            if (path_exists_stat(attr_path)) {
                free(attr_path);
                set_err(errbuf, errlen, "working-tree attributes");
                return PB_ERR_UNSUPPORTED;
            }
        }
    }
    free(attr_path);
    return PB_OK;
}

static uint64_t hash_oid(const char *oid)
{
    uint64_t h = 14695981039346656037ULL;
    for (int i = 0; oid[i]; i++) {
        h ^= (unsigned char)oid[i];
        h *= 1099511628211ULL;
    }
    return h;
}

int pb_intern_blob_oid(pb_history_t *hist, pb_oid_map_t *map, size_t *blob_cap,
                       const char *oid, size_t oid_len)
{
    if (oid_len > PB_MAX_OID_HEX)
        return -1;
    char key[PB_MAX_OID_HEX + 1];
    memcpy(key, oid, oid_len);
    key[oid_len] = '\0';

    if ((map->count + 1) * 2 >= map->cap) {
        size_t ncap = map->cap ? map->cap * 2 : 64;
        int32_t *nslots = malloc(ncap * sizeof(int32_t));
        if (!nslots)
            return -1;
        for (size_t i = 0; i < ncap; i++)
            nslots[i] = -1;
        for (size_t i = 0; i < map->cap; i++) {
            int32_t idx = map->slots[i];
            if (idx >= 0) {
                size_t pos = (size_t)(hash_oid(hist->unique_blobs[idx].oid) & (ncap - 1));
                while (nslots[pos] >= 0)
                    pos = (pos + 1) & (ncap - 1);
                nslots[pos] = idx;
            }
        }
        free(map->slots);
        map->slots = nslots;
        map->cap = ncap;
    }

    size_t pos = (size_t)(hash_oid(key) & (map->cap - 1));
    while (map->slots[pos] >= 0) {
        int32_t idx = map->slots[pos];
        if (strcmp(hist->unique_blobs[idx].oid, key) == 0)
            return idx;
        pos = (pos + 1) & (map->cap - 1);
    }

    if (hist->unique_blob_count == *blob_cap) {
        size_t ncap = *blob_cap ? (*blob_cap * 2) : 64;
        pb_blob_t *grown = realloc(hist->unique_blobs, ncap * sizeof(pb_blob_t));
        if (!grown)
            return -1;
        hist->unique_blobs = grown;
        *blob_cap = ncap;
    }
    int32_t new_idx = (int32_t)hist->unique_blob_count++;
    memset(&hist->unique_blobs[new_idx], 0, sizeof(pb_blob_t));
    memcpy(hist->unique_blobs[new_idx].oid, key, oid_len + 1);
    map->slots[pos] = new_idx;
    map->count++;
    return new_idx;
}

void pb_oid_map_free(pb_oid_map_t *map)
{
    if (!map)
        return;
    free(map->slots);
    map->slots = NULL;
    map->cap = 0;
    map->count = 0;
}

static int parse_and_validate_log(const char *raw, size_t raw_len, const char *target,
                                  const char *head, pb_history_t *hist,
                                  char *errbuf, size_t errlen)
{
    size_t target_len = strlen(target);
    size_t commit_cap = 0;
    size_t blob_cap = 0;
    pb_oid_map_t map = { NULL, 0, 0 };

    int has_current = 0;
    char cur_commit[PB_MAX_OID_HEX + 1];
    int cur_parents = 0;
    int64_t entries = 0;
    int32_t found_blob = -1;
    int seen = 0;

    size_t pos = 0;
    int expect_path = 0;
    char pending_status = 0;
    char pending_mode[16];
    char pending_oid[PB_MAX_OID_HEX + 1];

    while (pos <= raw_len) {
        const char *nul = (pos < raw_len) ? memchr(raw + pos, '\0', raw_len - pos) : NULL;
        size_t tok_end = nul ? (size_t)(nul - raw) : raw_len;
        const char *tok = raw + pos;
        size_t tok_len = tok_end - pos;
        pos = tok_end + 1;

        if (expect_path) {
            expect_path = 0;
            if (pending_status == 'A')
                entries++;
            else if (pending_status == 'D')
                entries--;

            /* Check basename == .gitattributes for non-D */
            if (pending_status != 'D') {
                const char *base = tok;
                for (size_t k = 0; k < tok_len; k++) {
                    if (tok[k] == '/')
                        base = tok + k + 1;
                }
                size_t base_len = (size_t)((tok + tok_len) - base);
                if (base_len == 14 && memcmp(base, ".gitattributes", 14) == 0) {
                    set_err(errbuf, errlen, "historical attributes");
                    free(map.slots);
                    return PB_ERR_UNSUPPORTED;
                }
            }

            if (tok_len == target_len && memcmp(tok, target, target_len) == 0) {
                if (pending_status == 'D') {
                    found_blob = -1;
                } else {
                    if (strcmp(pending_mode, "100644") != 0 && strcmp(pending_mode, "100755") != 0) {
                        set_err(errbuf, errlen, "non-regular file");
                        free(map.slots);
                        return PB_ERR_UNSUPPORTED;
                    }
                    found_blob = pb_intern_blob_oid(hist, &map, &blob_cap, pending_oid, strlen(pending_oid));
                    if (found_blob < 0) {
                        set_err(errbuf, errlen, "out of memory");
                        free(map.slots);
                        return PB_ERR_RUNTIME;
                    }
                }
            }
            continue;
        }

        while (tok_len > 0 && *tok == '\n') {
            tok++;
            tok_len--;
        }
        if (tok_len == 0)
            continue;

        if (tok[0] == '\x01') {
            if (has_current) {
                if (found_blob < 0 && entries > 0) {
                    set_err(errbuf, errlen, "target absent from a nonempty tree; possible rename ancestry");
                    free(map.slots);
                    return PB_ERR_UNSUPPORTED;
                }
                if (found_blob < 0 && seen) {
                    set_err(errbuf, errlen, "whole-file deletion/recreation");
                    free(map.slots);
                    return PB_ERR_UNSUPPORTED;
                }
                seen |= (found_blob >= 0);
                if (hist->commit_count == commit_cap) {
                    size_t ncap = commit_cap ? commit_cap * 2 : 64;
                    char (*nc)[PB_MAX_OID_HEX + 1] = realloc(hist->commits, ncap * sizeof(*hist->commits));
                    int32_t *nb = realloc(hist->blob_idx, ncap * sizeof(int32_t));
                    if (!nc || !nb) {
                        free(nc ? nc : hist->commits);
                        free(nb ? nb : hist->blob_idx);
                        hist->commits = NULL;
                        hist->blob_idx = NULL;
                        free(map.slots);
                        set_err(errbuf, errlen, "out of memory");
                        return PB_ERR_RUNTIME;
                    }
                    hist->commits = nc;
                    hist->blob_idx = nb;
                    commit_cap = ncap;
                }
                memcpy(hist->commits[hist->commit_count], cur_commit, strlen(cur_commit) + 1);
                hist->blob_idx[hist->commit_count] = found_blob;
                hist->commit_count++;
            }

            /* Parse "%x01<commit> [parent1 [parent2...]]" */
            const char *p = tok + 1;
            const char *end = tok + tok_len;
            while (p < end && *p == ' ')
                p++;
            const char *sp = memchr(p, ' ', (size_t)(end - p));
            size_t clen = sp ? (size_t)(sp - p) : (size_t)(end - p);
            if (clen == 0 || clen > PB_MAX_OID_HEX) {
                set_err(errbuf, errlen, "invalid commit hash in raw log");
                free(map.slots);
                return PB_ERR_RUNTIME;
            }
            memcpy(cur_commit, p, clen);
            cur_commit[clen] = '\0';
            cur_parents = 0;
            if (sp) {
                const char *q = sp;
                while (q < end) {
                    while (q < end && *q == ' ')
                        q++;
                    if (q < end) {
                        cur_parents++;
                        while (q < end && *q != ' ')
                            q++;
                    }
                }
            }
            if (cur_parents > 1) {
                set_err(errbuf, errlen, "merge commits");
                free(map.slots);
                return PB_ERR_UNSUPPORTED;
            }
            has_current = 1;
        } else if (tok[0] == ':') {
            /* Format: :old_mode new_mode old_oid new_oid status */
            const char *p = tok + 1;
            const char *end = tok + tok_len;
            const char *fields[5];
            size_t flens[5];
            int f = 0;
            while (f < 5 && p < end) {
                const char *sp = memchr(p, ' ', (size_t)(end - p));
                fields[f] = p;
                flens[f] = sp ? (size_t)(sp - p) : (size_t)(end - p);
                f++;
                if (!sp)
                    break;
                p = sp + 1;
            }
            if (f != 5 || flens[1] >= sizeof(pending_mode) || flens[3] > PB_MAX_OID_HEX || flens[4] == 0) {
                set_err(errbuf, errlen, "malformed raw diff line");
                free(map.slots);
                return PB_ERR_RUNTIME;
            }
            memcpy(pending_mode, fields[1], flens[1]);
            pending_mode[flens[1]] = '\0';
            memcpy(pending_oid, fields[3], flens[3]);
            pending_oid[flens[3]] = '\0';
            pending_status = fields[4][0];
            expect_path = 1;
        } else {
            set_err(errbuf, errlen, "unexpected raw log token");
            free(map.slots);
            return PB_ERR_RUNTIME;
        }
    }

    if (has_current) {
        if (found_blob < 0 && entries > 0) {
            set_err(errbuf, errlen, "target absent from a nonempty tree; possible rename ancestry");
            free(map.slots);
            return PB_ERR_UNSUPPORTED;
        }
        if (found_blob < 0 && seen) {
            set_err(errbuf, errlen, "whole-file deletion/recreation");
            free(map.slots);
            return PB_ERR_UNSUPPORTED;
        }
        seen |= (found_blob >= 0);
        if (hist->commit_count == commit_cap) {
            size_t ncap = commit_cap ? commit_cap * 2 : 64;
            char (*nc)[PB_MAX_OID_HEX + 1] = realloc(hist->commits, ncap * sizeof(*hist->commits));
            int32_t *nb = realloc(hist->blob_idx, ncap * sizeof(int32_t));
            if (!nc || !nb) {
                free(nc ? nc : hist->commits);
                free(nb ? nb : hist->blob_idx);
                hist->commits = NULL;
                hist->blob_idx = NULL;
                free(map.slots);
                set_err(errbuf, errlen, "out of memory");
                return PB_ERR_RUNTIME;
            }
            hist->commits = nc;
            hist->blob_idx = nb;
            commit_cap = ncap;
        }
        memcpy(hist->commits[hist->commit_count], cur_commit, strlen(cur_commit) + 1);
        hist->blob_idx[hist->commit_count] = found_blob;
        hist->commit_count++;
    }

    free(map.slots);

    if (hist->commit_count == 0 || strcmp(hist->commits[hist->commit_count - 1], head) != 0) {
        set_err(errbuf, errlen, "log and rev-parse disagree on the revision");
        return PB_ERR_RUNTIME;
    }
    if (!seen) {
        set_err(errbuf, errlen, "target file does not exist");
        return PB_ERR_UNSUPPORTED;
    }
    return PB_OK;
}

typedef struct {
    pb_git_ctx_t base;
    subproc_t catfile;
    char *rbuf;
    size_t rlen;
    size_t rcap;
    size_t rpos;
} subproc_ctx_t;

static int read_exact_catfile(subproc_ctx_t *ctx, char *dst, size_t n, char *errbuf, size_t errlen)
{
    size_t done = 0;
    size_t avail = ctx->rlen - ctx->rpos;
    if (avail > 0) {
        size_t take = avail < n ? avail : n;
        memcpy(dst, ctx->rbuf + ctx->rpos, take);
        ctx->rpos += take;
        done += take;
    }
    while (done < n) {
        ssize_t r = read(ctx->catfile.out_fd, dst + done, n - done);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            set_err(errbuf, errlen, "cat-file read error: %s", strerror(errno));
            return PB_ERR_RUNTIME;
        }
        if (r == 0) {
            set_err(errbuf, errlen, "cat-file unexpected EOF");
            return PB_ERR_RUNTIME;
        }
        done += (size_t)r;
    }
    return PB_OK;
}

static int read_line_catfile(subproc_ctx_t *ctx, char *line, size_t cap, char *errbuf, size_t errlen)
{
    size_t out_len = 0;
    for (;;) {
        if (ctx->rpos < ctx->rlen) {
            char *nl = memchr(ctx->rbuf + ctx->rpos, '\n', ctx->rlen - ctx->rpos);
            if (nl) {
                size_t seg = (size_t)(nl - (ctx->rbuf + ctx->rpos));
                if (out_len + seg >= cap) {
                    set_err(errbuf, errlen, "cat-file header line too long");
                    return PB_ERR_RUNTIME;
                }
                memcpy(line + out_len, ctx->rbuf + ctx->rpos, seg);
                out_len += seg;
                line[out_len] = '\0';
                ctx->rpos += seg + 1;
                return PB_OK;
            }
            size_t seg = ctx->rlen - ctx->rpos;
            if (out_len + seg >= cap) {
                set_err(errbuf, errlen, "cat-file header line too long");
                return PB_ERR_RUNTIME;
            }
            memcpy(line + out_len, ctx->rbuf + ctx->rpos, seg);
            out_len += seg;
            ctx->rpos = ctx->rlen = 0;
        }
        ssize_t r = read(ctx->catfile.out_fd, ctx->rbuf, ctx->rcap);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            set_err(errbuf, errlen, "cat-file read error: %s", strerror(errno));
            return PB_ERR_RUNTIME;
        }
        if (r == 0) {
            set_err(errbuf, errlen, "cat-file unexpected EOF");
            return PB_ERR_RUNTIME;
        }
        ctx->rpos = 0;
        ctx->rlen = (size_t)r;
    }
}

static int write_all(int fd, const char *buf, size_t n)
{
    size_t done = 0;
    while (done < n) {
        ssize_t w = write(fd, buf + done, n - done);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        done += (size_t)w;
    }
    return 0;
}

static int subproc_load_blobs(pb_git_ctx_t *base_ctx, pb_history_t *hist,
                              const int32_t *blob_indices, size_t count, pb_pool_t *pool,
                              size_t *bytes_loaded_out, char *errbuf, size_t errlen);
static int subproc_load_commit_meta(pb_git_ctx_t *base_ctx, const pb_history_t *hist,
                                    const char *path, const int32_t *commit_indices, size_t count,
                                    pb_commit_meta_t *out_meta, char *errbuf, size_t errlen);
static void subproc_close(pb_git_ctx_t *base_ctx);

int pb_git_subproc_open(pb_git_ctx_t **ctx_out, const char *repo,
                        const char *revision, const char *path, pb_pool_t *pool,
                        pb_history_t *hist, char *errbuf, size_t errlen)
{
    (void)pool;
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

    char *git_bin = resolve_git_binary();
    char **envp = build_git_env();
    if (!git_bin || !envp) {
        free(git_bin);
        free_env(envp);
        set_err(errbuf, errlen, "out of memory");
        return PB_ERR_RUNTIME;
    }

    size_t rev_len = strlen(revision);
    char *rev_commit = malloc(rev_len + 10);
    if (!rev_commit) {
        free(git_bin);
        free_env(envp);
        set_err(errbuf, errlen, "out of memory");
        return PB_ERR_RUNTIME;
    }
    memcpy(rev_commit, revision, rev_len);
    memcpy(rev_commit + rev_len, "^{commit}", 10);

    subproc_t procs[4];
    memset(procs, 0, sizeof(procs));
    subproc_t catfile;
    memset(&catfile, 0, sizeof(catfile));

    const char *info_args[] = {
        "rev-parse", "--show-toplevel", "--is-shallow-repository",
        "--path-format=absolute", "--git-path", "info/grafts",
        "--git-path", "info/attributes", "--verify", "--end-of-options",
        rev_commit, NULL
    };
    const char *cfg_args[] = { "config", "--local", "--list", NULL };
    const char *rep_args[] = { "for-each-ref", "refs/replace", NULL };
    const char *log_args[] = {
        "log", "--reverse", "--root", "-r", "--raw", "-z", "--no-renames",
        "--no-abbrev", "--no-color", "--no-show-signature", "--ignore-submodules=none",
        "--format=%x01%H %P", "--end-of-options", rev_commit, NULL
    };
    const char *cat_args[] = { "cat-file", "--batch", NULL };

    int rc = PB_ERR_RUNTIME;
    if (spawn_git(&procs[0], git_bin, envp, repo, 0, 1, info_args) < 0 ||
        spawn_git(&procs[1], git_bin, envp, repo, 0, 1, cfg_args) < 0 ||
        spawn_git(&procs[2], git_bin, envp, repo, 0, 1, rep_args) < 0 ||
        spawn_git(&procs[3], git_bin, envp, repo, 0, 1, log_args) < 0 ||
        spawn_git(&catfile, git_bin, envp, repo, 1, 0, cat_args) < 0) {
        set_err(errbuf, errlen, "failed to spawn git subprocesses: %s", strerror(errno));
        goto cleanup_err;
    }

    free(git_bin);
    git_bin = NULL;
    free_env(envp);
    envp = NULL;
    free(rev_commit);
    rev_commit = NULL;

    if (drain_all(procs, 4) < 0) {
        set_err(errbuf, errlen, "failed draining git subprocesses");
        goto cleanup_err;
    }

    /* 1. Validate rev-parse */
    if (!proc_ok(&procs[0])) {
        set_err(errbuf, errlen, "git rev-parse failed: %s", procs[0].err.data ? procs[0].err.data : "");
        goto cleanup_err;
    }
    char *lines[5] = { NULL, NULL, NULL, NULL, NULL };
    int nlines = 0;
    char *p = procs[0].out.data ? procs[0].out.data : "";
    while (*p && nlines < 5) {
        lines[nlines++] = p;
        char *nl = strchr(p, '\n');
        if (!nl)
            break;
        *nl = '\0';
        p = nl + 1;
    }
    if (nlines != 5) {
        set_err(errbuf, errlen, "unexpected rev-parse output");
        goto cleanup_err;
    }
    const char *root = lines[0];
    const char *shallow = lines[1];
    const char *grafts = lines[2];
    const char *attrs = lines[3];
    const char *head = lines[4];

    /* Working-tree .gitattributes along path hierarchy */
    rc = pb_check_working_tree_attributes(root, path, errbuf, errlen);
    if (rc != PB_OK)
        goto cleanup_err;

    /* 2. Validate local config */
    if (!proc_ok(&procs[1])) {
        set_err(errbuf, errlen, "git config failed");
        goto cleanup_err;
    }
    if (procs[1].out.data) {
        char *c = procs[1].out.data;
        while (*c) {
            char *nl = strchr(c, '\n');
            if (nl)
                *nl = '\0';
            if (ci_starts_with(c, "diff.") ||
                ci_starts_with(c, "blame.") ||
                ci_starts_with(c, "core.attributesfile") ||
                ci_starts_with(c, "include.") ||
                ci_starts_with(c, "includeif.")) {
                set_err(errbuf, errlen, "custom diff/blame/attribute/include configuration");
                rc = PB_ERR_UNSUPPORTED;
                goto cleanup_err;
            }
            if (!nl)
                break;
            c = nl + 1;
        }
    }

    /* 3. Shallow */
    if (strcmp(shallow, "false") != 0) {
        set_err(errbuf, errlen, "shallow history");
        rc = PB_ERR_UNSUPPORTED;
        goto cleanup_err;
    }

    /* 4. Replace refs */
    if (!proc_ok(&procs[2])) {
        set_err(errbuf, errlen, "git for-each-ref failed");
        goto cleanup_err;
    }
    if (procs[2].out.data) {
        for (const char *s = procs[2].out.data; *s; s++) {
            if (!isspace((unsigned char)*s)) {
                set_err(errbuf, errlen, "replacement objects");
                rc = PB_ERR_UNSUPPORTED;
                goto cleanup_err;
            }
        }
    }

    /* 5. Grafts or repo attributes */
    if (path_exists_stat(grafts) || path_exists_stat(attrs)) {
        set_err(errbuf, errlen, "grafts or repository attributes");
        rc = PB_ERR_UNSUPPORTED;
        goto cleanup_err;
    }

    /* 6. Parse raw log */
    if (!proc_ok(&procs[3])) {
        set_err(errbuf, errlen, "git log failed");
        goto cleanup_err;
    }
    rc = parse_and_validate_log(procs[3].out.data ? procs[3].out.data : "",
                                procs[3].out.len, path, head, hist, errbuf, errlen);
    if (rc != PB_OK)
        goto cleanup_err;

    for (int i = 0; i < 4; i++)
        close_subproc(&procs[i]);

    subproc_ctx_t *ctx = calloc(1, sizeof(subproc_ctx_t));
    if (!ctx) {
        close_subproc(&catfile);
        pb_history_free(hist);
        set_err(errbuf, errlen, "out of memory");
        return PB_ERR_RUNTIME;
    }
    ctx->base.backend_name = "subproc";
    ctx->base.load_blobs = subproc_load_blobs;
    ctx->base.load_commit_meta = subproc_load_commit_meta;
    ctx->base.close_fn = subproc_close;
    ctx->catfile = catfile;
    ctx->rcap = 65536;
    ctx->rbuf = malloc(ctx->rcap);
    if (!ctx->rbuf) {
        subproc_close(&ctx->base);
        pb_history_free(hist);
        set_err(errbuf, errlen, "out of memory");
        return PB_ERR_RUNTIME;
    }
    *ctx_out = &ctx->base;
    return PB_OK;

cleanup_err:
    free(git_bin);
    free_env(envp);
    free(rev_commit);
    for (int i = 0; i < 4; i++)
        close_subproc(&procs[i]);
    close_subproc(&catfile);
    pb_history_free(hist);
    return rc;
}

static int subproc_load_blobs(pb_git_ctx_t *base_ctx, pb_history_t *hist,
                              const int32_t *blob_indices, size_t count, pb_pool_t *pool,
                              size_t *bytes_loaded_out, char *errbuf, size_t errlen)
{
    (void)pool;
    subproc_ctx_t *ctx = (subproc_ctx_t *)base_ctx;
    if (bytes_loaded_out)
        *bytes_loaded_out = 0;
    if (!count)
        return PB_OK;

    const size_t CHUNK = 64;
    char req_buf[64 * (PB_MAX_OID_HEX + 2)];
    char hdr[256];
    size_t loaded_bytes = 0;

    size_t pos = 0;
    while (pos < count) {
        size_t req_len = 0;
        int32_t batch_idx[64];
        size_t batch_n = 0;
        while (pos < count && batch_n < CHUNK) {
            int32_t idx = blob_indices[pos++];
            if (idx < 0 || (size_t)idx >= hist->unique_blob_count)
                continue;
            if (hist->unique_blobs[idx].loaded)
                continue;
            size_t olen = strlen(hist->unique_blobs[idx].oid);
            memcpy(req_buf + req_len, hist->unique_blobs[idx].oid, olen);
            req_buf[req_len + olen] = '\n';
            req_len += olen + 1;
            batch_idx[batch_n++] = idx;
        }
        if (batch_n == 0)
            break;

        if (write_all(ctx->catfile.in_fd, req_buf, req_len) < 0) {
            set_err(errbuf, errlen, "failed writing to cat-file --batch: %s", strerror(errno));
            return PB_ERR_RUNTIME;
        }

        for (size_t i = 0; i < batch_n; i++) {
            pb_blob_t *b = &hist->unique_blobs[batch_idx[i]];
            int rc = read_line_catfile(ctx, hdr, sizeof(hdr), errbuf, errlen);
            if (rc != PB_OK)
                return rc;

            char *sp1 = strchr(hdr, ' ');
            char *sp2 = sp1 ? strchr(sp1 + 1, ' ') : NULL;
            if (!sp1 || !sp2) {
                set_err(errbuf, errlen, "cat-file --batch: unexpected header '%s'", hdr);
                return PB_ERR_RUNTIME;
            }
            *sp1 = '\0';
            *sp2 = '\0';
            if (strcmp(hdr, b->oid) != 0 || strcmp(sp1 + 1, "blob") != 0) {
                set_err(errbuf, errlen, "cat-file --batch: unexpected object for %s", b->oid);
                return PB_ERR_RUNTIME;
            }
            char *endptr = NULL;
            unsigned long long sz_ull = strtoull(sp2 + 1, &endptr, 10);
            if (!endptr || *endptr != '\0') {
                set_err(errbuf, errlen, "cat-file --batch: invalid size");
                return PB_ERR_RUNTIME;
            }
            size_t sz = (size_t)sz_ull;
            char *data = malloc(sz + 1);
            if (!data) {
                set_err(errbuf, errlen, "out of memory allocating blob");
                return PB_ERR_RUNTIME;
            }
            rc = read_exact_catfile(ctx, data, sz, errbuf, errlen);
            if (rc != PB_OK) {
                free(data);
                return rc;
            }
            char lf;
            rc = read_exact_catfile(ctx, &lf, 1, errbuf, errlen);
            if (rc != PB_OK) {
                free(data);
                return rc;
            }
            data[sz] = '\0';
            if (sz > 0 && memchr(data, '\0', sz) != NULL) {
                free(data);
                set_err(errbuf, errlen, "binary NUL content");
                return PB_ERR_UNSUPPORTED;
            }
            b->data = data;
            b->size = sz;
            b->line_count = pb_line_count(data, sz);
            b->loaded = 1;
            loaded_bytes += sz;
        }
    }

    if (bytes_loaded_out)
        *bytes_loaded_out = loaded_bytes;
    return PB_OK;
}

static void append_ident_lines(buf_t *b, const char *role, const char *val, size_t vlen)
{
    /* Format: "<name> <<mail>> <time> <tz>" */
    const char *end = val + vlen;
    while (end > val && isspace((unsigned char)end[-1]))
        end--;
    const char *tz_start = end;
    while (tz_start > val && tz_start[-1] != ' ')
        tz_start--;
    const char *sp2 = tz_start;
    while (sp2 > val && sp2[-1] == ' ')
        sp2--;
    const char *tm_start = sp2;
    while (tm_start > val && tm_start[-1] != ' ')
        tm_start--;
    const char *sp1 = tm_start;
    while (sp1 > val && sp1[-1] == ' ')
        sp1--;
    const char *gt = (sp1 > val && sp1[-1] == '>') ? (sp1 - 1) : NULL;
    const char *lt = NULL;
    if (gt) {
        for (const char *q = gt; q > val; q--) {
            if (q[-1] == '<') {
                lt = q - 1;
                break;
            }
        }
    }
    const char *name_end = lt ? lt : sp1;
    while (name_end > val && name_end[-1] == ' ')
        name_end--;

    buf_append(b, role, strlen(role));
    buf_append(b, " ", 1);
    buf_append(b, val, (size_t)(name_end - val));
    buf_append(b, "\n", 1);

    buf_append(b, role, strlen(role));
    buf_append(b, "-mail ", 6);
    if (lt && gt)
        buf_append(b, lt, (size_t)(gt - lt + 1));
    else
        buf_append(b, "<>", 2);
    buf_append(b, "\n", 1);

    buf_append(b, role, strlen(role));
    buf_append(b, "-time ", 6);
    buf_append(b, tm_start, (size_t)(sp2 - tm_start));
    buf_append(b, "\n", 1);

    buf_append(b, role, strlen(role));
    buf_append(b, "-tz ", 4);
    buf_append(b, tz_start, (size_t)(end - tz_start));
    buf_append(b, "\n", 1);
}

int pb_format_commit_meta(const char *commit_data, size_t commit_size,
                          const pb_history_t *hist, int32_t commit_idx,
                          const char *path, pb_commit_meta_t *out)
{
    const char *author = NULL;
    size_t author_len = 0;
    const char *committer = NULL;
    size_t committer_len = 0;
    const char *msg = "";
    size_t msg_len = 0;

    const char *p = commit_data;
    const char *end = commit_data + commit_size;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t llen = nl ? (size_t)(nl - p) : (size_t)(end - p);
        if (llen == 0) {
            if (nl && nl + 1 < end) {
                msg = nl + 1;
                const char *mnl = memchr(msg, '\n', (size_t)(end - msg));
                msg_len = mnl ? (size_t)(mnl - msg) : (size_t)(end - msg);
                if (msg_len > 0 && msg[msg_len - 1] == '\r')
                    msg_len--;
            }
            break;
        }
        if (llen > 7 && memcmp(p, "author ", 7) == 0) {
            author = p + 7;
            author_len = llen - 7;
        } else if (llen > 10 && memcmp(p, "committer ", 10) == 0) {
            committer = p + 10;
            committer_len = llen - 10;
        }
        if (!nl)
            break;
        p = nl + 1;
    }

    buf_t b = { NULL, 0, 0 };
    if (author)
        append_ident_lines(&b, "author", author, author_len);
    if (committer)
        append_ident_lines(&b, "committer", committer, committer_len);
    buf_append(&b, "summary ", 8);
    buf_append(&b, msg, msg_len);
    buf_append(&b, "\n", 1);

    if (commit_idx > 0 && hist->blob_idx[commit_idx - 1] >= 0) {
        buf_append(&b, "previous ", 9);
        buf_append(&b, hist->commits[commit_idx - 1], strlen(hist->commits[commit_idx - 1]));
        buf_append(&b, " ", 1);
        buf_append(&b, path, strlen(path));
        buf_append(&b, "\n", 1);
    } else if (commit_idx == 0) {
        buf_append(&b, "boundary\n", 9);
    }
    buf_append(&b, "filename ", 9);
    buf_append(&b, path, strlen(path));
    buf_append(&b, "\n", 1);

    if (!b.data)
        return -1;
    out->meta_block = b.data;
    out->meta_len = b.len;
    return 0;
}

static int subproc_load_commit_meta(pb_git_ctx_t *base_ctx, const pb_history_t *hist,
                                    const char *path, const int32_t *commit_indices, size_t count,
                                    pb_commit_meta_t *out_meta, char *errbuf, size_t errlen)
{
    subproc_ctx_t *ctx = (subproc_ctx_t *)base_ctx;
    if (!count)
        return PB_OK;

    const size_t CHUNK = 64;
    char req_buf[64 * (PB_MAX_OID_HEX + 2)];
    char hdr[256];
    size_t pos = 0;

    while (pos < count) {
        size_t req_len = 0;
        int32_t batch_idx[64];
        size_t batch_n = 0;
        while (pos < count && batch_n < CHUNK) {
            int32_t cidx = commit_indices[pos++];
            if (cidx < 0 || (size_t)cidx >= hist->commit_count || out_meta[cidx].meta_block)
                continue;
            size_t olen = strlen(hist->commits[cidx]);
            memcpy(req_buf + req_len, hist->commits[cidx], olen);
            req_buf[req_len + olen] = '\n';
            req_len += olen + 1;
            batch_idx[batch_n++] = cidx;
        }
        if (batch_n == 0)
            break;

        if (write_all(ctx->catfile.in_fd, req_buf, req_len) < 0) {
            set_err(errbuf, errlen, "failed writing to cat-file --batch");
            return PB_ERR_RUNTIME;
        }

        for (size_t i = 0; i < batch_n; i++) {
            int32_t cidx = batch_idx[i];
            int rc = read_line_catfile(ctx, hdr, sizeof(hdr), errbuf, errlen);
            if (rc != PB_OK)
                return rc;
            char *sp1 = strchr(hdr, ' ');
            char *sp2 = sp1 ? strchr(sp1 + 1, ' ') : NULL;
            if (!sp1 || !sp2) {
                set_err(errbuf, errlen, "cat-file --batch: unexpected header '%s'", hdr);
                return PB_ERR_RUNTIME;
            }
            *sp1 = '\0';
            *sp2 = '\0';
            if (strcmp(hdr, hist->commits[cidx]) != 0 || strcmp(sp1 + 1, "commit") != 0) {
                set_err(errbuf, errlen, "cat-file --batch: unexpected commit object");
                return PB_ERR_RUNTIME;
            }
            size_t sz = (size_t)strtoull(sp2 + 1, NULL, 10);
            char *data = malloc(sz + 1);
            if (!data)
                return PB_ERR_RUNTIME;
            rc = read_exact_catfile(ctx, data, sz, errbuf, errlen);
            if (rc != PB_OK) {
                free(data);
                return rc;
            }
            char lf;
            rc = read_exact_catfile(ctx, &lf, 1, errbuf, errlen);
            if (rc != PB_OK) {
                free(data);
                return rc;
            }
            data[sz] = '\0';
            if (pb_format_commit_meta(data, sz, hist, cidx, path, &out_meta[cidx]) < 0) {
                free(data);
                return PB_ERR_RUNTIME;
            }
            free(data);
        }
    }
    return PB_OK;
}

static void subproc_close(pb_git_ctx_t *base_ctx)
{
    subproc_ctx_t *ctx = (subproc_ctx_t *)base_ctx;
    if (!ctx)
        return;
    close_subproc(&ctx->catfile);
    free(ctx->rbuf);
    free(ctx);
}

int pb_git_open(pb_git_ctx_t **ctx_out, const char *backend_name, const char *repo,
                const char *revision, const char *path, pb_pool_t *pool,
                pb_history_t *hist, char *errbuf, size_t errlen)
{
    if (!backend_name || strcmp(backend_name, "native") == 0) {
        int rc = pb_git_native_open(ctx_out, repo, revision, path, pool, hist, errbuf, errlen);
        if (rc != PB_ERR_FALLBACK)
            return rc;
        if (errbuf && errlen > 0)
            errbuf[0] = '\0';
        pb_history_free(hist);
        return pb_git_subproc_open(ctx_out, repo, revision, path, pool, hist, errbuf, errlen);
    }
    if (strcmp(backend_name, "subproc") == 0)
        return pb_git_subproc_open(ctx_out, repo, revision, path, pool, hist, errbuf, errlen);

    set_err(errbuf, errlen, "unknown backend: %s", backend_name);
    return PB_ERR_RUNTIME;
}

int pb_git_load_blobs(pb_git_ctx_t *ctx, pb_history_t *hist,
                      const int32_t *blob_indices, size_t count, pb_pool_t *pool,
                      size_t *bytes_loaded_out, char *errbuf, size_t errlen)
{
    return ctx->load_blobs(ctx, hist, blob_indices, count, pool, bytes_loaded_out, errbuf, errlen);
}

int pb_git_load_commit_meta(pb_git_ctx_t *ctx, const pb_history_t *hist,
                            const char *path, const int32_t *commit_indices, size_t count,
                            pb_commit_meta_t *out_meta, char *errbuf, size_t errlen)
{
    return ctx->load_commit_meta(ctx, hist, path, commit_indices, count, out_meta, errbuf, errlen);
}

const char *pb_git_active_backend(const pb_git_ctx_t *ctx)
{
    return ctx ? ctx->backend_name : "none";
}

void pb_git_close(pb_git_ctx_t *ctx)
{
    if (ctx && ctx->close_fn)
        ctx->close_fn(ctx);
}

void pb_commit_meta_free(pb_commit_meta_t *meta, size_t count)
{
    if (!meta)
        return;
    for (size_t i = 0; i < count; i++)
        free(meta[i].meta_block);
    free(meta);
}

void pb_history_free(pb_history_t *hist)
{
    if (!hist)
        return;
    free(hist->commits);
    free(hist->blob_idx);
    if (hist->unique_blobs) {
        for (size_t i = 0; i < hist->unique_blob_count; i++)
            free(hist->unique_blobs[i].data);
        free(hist->unique_blobs);
    }
    memset(hist, 0, sizeof(*hist));
}
