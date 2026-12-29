/* SPDX-License-Identifier: MIT */
/* A small thread pool (Windows threads or pthreads; none with LXAAC_NO_THREADS) and run-once. */
#ifndef LXAAC_THREADS_H
#define LXAAC_THREADS_H
typedef struct lxa_pool lxa_pool;
typedef void (*lxa_task)(void* ctx, int worker, int i);

int lxa_cpu_count(void);
lxa_pool* lxa_pool_new(int threads);               /* NULL: out of memory. The caller is worker 0. */
void lxa_pool_free(lxa_pool* p);
int lxa_pool_size(const lxa_pool* p);
/* fn(ctx, worker, i) for i in 0..n-1, handed out in runs of `grain` */
void lxa_parallel(lxa_pool* p, int n, int grain, lxa_task fn, void* ctx);
void lxa_once(void (*fn)(void));                   /* the same function every time */
#endif
