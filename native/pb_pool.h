#ifndef PB_POOL_H
#define PB_POOL_H

#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef void (*pb_pool_task_fn)(size_t idx, int worker_id, void *ctx);

typedef struct pb_pool pb_pool_t;

typedef struct {
    pb_pool_t *pool;
    int worker_id;
} pb_pool_worker_arg_t;

struct pb_pool {
    int num_workers;
    int num_helpers;
    pthread_t *threads;
    pb_pool_worker_arg_t *worker_args;

    pthread_mutex_t mu;
    pthread_cond_t cv_work;
    pthread_cond_t cv_done;

    uint64_t generation;
    int stop;
    size_t active_helpers;

    pb_pool_task_fn fn;
    void *ctx;
    size_t task_count;
    atomic_size_t next_idx;
};

static inline void pb_pool_run_slice(pb_pool_t *pool, int worker_id)
{
    for (;;) {
        size_t idx = atomic_fetch_add_explicit(&pool->next_idx, 1, memory_order_relaxed);
        if (idx >= pool->task_count)
            break;
        pool->fn(idx, worker_id, pool->ctx);
    }
}

static inline void *pb_pool_worker_main(void *arg)
{
    pb_pool_worker_arg_t *wa = arg;
    pb_pool_t *pool = wa->pool;
    int worker_id = wa->worker_id;
    uint64_t my_gen = 0;

    pthread_mutex_lock(&pool->mu);
    for (;;) {
        while (!pool->stop && pool->generation == my_gen)
            pthread_cond_wait(&pool->cv_work, &pool->mu);
        if (pool->stop) {
            pthread_mutex_unlock(&pool->mu);
            return NULL;
        }
        my_gen = pool->generation;
        pthread_mutex_unlock(&pool->mu);

        pb_pool_run_slice(pool, worker_id);

        pthread_mutex_lock(&pool->mu);
        pool->active_helpers--;
        if (pool->active_helpers == 0)
            pthread_cond_signal(&pool->cv_done);
    }
}

static inline int pb_pool_init(pb_pool_t *pool, int workers)
{
    memset(pool, 0, sizeof(*pool));
    pool->num_workers = workers;
    pool->num_helpers = workers > 1 ? workers - 1 : 0;
    pthread_mutex_init(&pool->mu, NULL);
    pthread_cond_init(&pool->cv_work, NULL);
    pthread_cond_init(&pool->cv_done, NULL);

    if (pool->num_helpers > 0) {
        pool->threads = calloc((size_t)pool->num_helpers, sizeof(pthread_t));
        pool->worker_args = calloc((size_t)pool->num_helpers, sizeof(pb_pool_worker_arg_t));
        if (!pool->threads || !pool->worker_args) {
            free(pool->threads);
            free(pool->worker_args);
            pool->threads = NULL;
            pool->worker_args = NULL;
            return -1;
        }
        for (int i = 0; i < pool->num_helpers; i++) {
            pool->worker_args[i].pool = pool;
            pool->worker_args[i].worker_id = i + 1;
            if (pthread_create(&pool->threads[i], NULL, pb_pool_worker_main,
                               &pool->worker_args[i]) != 0) {
                pthread_mutex_lock(&pool->mu);
                pool->stop = 1;
                pthread_cond_broadcast(&pool->cv_work);
                pthread_mutex_unlock(&pool->mu);
                for (int k = 0; k < i; k++)
                    pthread_join(pool->threads[k], NULL);
                free(pool->threads);
                free(pool->worker_args);
                pool->threads = NULL;
                pool->worker_args = NULL;
                return -1;
            }
        }
    }
    return 0;
}

static inline void pb_pool_parallel_for(pb_pool_t *pool, size_t count,
                                        pb_pool_task_fn fn, void *ctx)
{
    if (count == 0)
        return;
    if (!pool || pool->num_helpers == 0 || count == 1) {
        for (size_t i = 0; i < count; i++)
            fn(i, 0, ctx);
        return;
    }

    pthread_mutex_lock(&pool->mu);
    pool->fn = fn;
    pool->ctx = ctx;
    pool->task_count = count;
    atomic_store_explicit(&pool->next_idx, 0, memory_order_relaxed);
    pool->active_helpers = (size_t)pool->num_helpers;
    pool->generation++;
    pthread_cond_broadcast(&pool->cv_work);
    pthread_mutex_unlock(&pool->mu);

    pb_pool_run_slice(pool, 0);

    pthread_mutex_lock(&pool->mu);
    while (pool->active_helpers > 0)
        pthread_cond_wait(&pool->cv_done, &pool->mu);
    pthread_mutex_unlock(&pool->mu);
}

static inline void pb_pool_destroy(pb_pool_t *pool)
{
    if (pool->num_helpers > 0 && pool->threads) {
        pthread_mutex_lock(&pool->mu);
        pool->stop = 1;
        pthread_cond_broadcast(&pool->cv_work);
        pthread_mutex_unlock(&pool->mu);
        for (int i = 0; i < pool->num_helpers; i++)
            pthread_join(pool->threads[i], NULL);
        free(pool->threads);
        free(pool->worker_args);
        pool->threads = NULL;
        pool->worker_args = NULL;
    }
    pthread_cond_destroy(&pool->cv_work);
    pthread_cond_destroy(&pool->cv_done);
    pthread_mutex_destroy(&pool->mu);
}

#endif
