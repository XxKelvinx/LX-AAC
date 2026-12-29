/* SPDX-License-Identifier: MIT */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif
#include "threads.h"

#include <stdlib.h>

#if defined(LXAAC_NO_THREADS)
typedef int mutex_t;
#define LOCK(m) ((void)(m))
#define UNLOCK(m) ((void)(m))
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <process.h>
typedef SRWLOCK mutex_t;
#define LOCK(m) AcquireSRWLockExclusive(m)
#define UNLOCK(m) ReleaseSRWLockExclusive(m)
#else
#include <pthread.h>
#include <unistd.h>
typedef pthread_mutex_t mutex_t;
#define LOCK(m) pthread_mutex_lock(m)
#define UNLOCK(m) pthread_mutex_unlock(m)
#endif

struct lxa_pool {
    int size, n, grain, next, busy, quit;
    unsigned job;
    lxa_task fn;
    void* ctx;
    mutex_t m;
#if !defined(LXAAC_NO_THREADS)
#if defined(_WIN32)
    CONDITION_VARIABLE start, done;
    HANDLE* th;
#else
    pthread_cond_t start, done;
    pthread_t* th;
#endif
    struct arg { struct lxa_pool* p; int id; }* args;
#endif
};

static void run(lxa_pool* p, int id) {
    for (;;) {
        LOCK(&p->m);
        const int i0 = p->next, i1 = p->n - i0 < p->grain ? p->n : i0 + p->grain;
        p->next = i1;
        UNLOCK(&p->m);
        if (i0 >= i1) return;
        for (int i = i0; i < i1; ++i) p->fn(p->ctx, id, i);
    }
}

#if !defined(LXAAC_NO_THREADS)
#if defined(_WIN32)
#define WAIT(c, m) SleepConditionVariableSRW(c, m, INFINITE, 0)
#define WAKE(c) WakeAllConditionVariable(c)
static unsigned __stdcall worker(void* v)
#else
#define WAIT(c, m) pthread_cond_wait(c, m)
#define WAKE(c) pthread_cond_broadcast(c)
static void* worker(void* v)
#endif
{
    lxa_pool* p = ((struct arg*)v)->p;
    const int id = ((struct arg*)v)->id;
    unsigned seen = 0;
    LOCK(&p->m);
    for (;;) {
        while (!p->quit && p->job == seen) WAIT(&p->start, &p->m);
        if (p->quit) break;
        seen = p->job;
        UNLOCK(&p->m);
        run(p, id);
        LOCK(&p->m);
        if (--p->busy == 0) WAKE(&p->done);
    }
    UNLOCK(&p->m);
    return 0;
}
#endif

int lxa_cpu_count(void) {
#if defined(LXAAC_NO_THREADS)
    return 1;
#elif defined(_WIN32)
    SYSTEM_INFO s;
    GetSystemInfo(&s);
    return (int)s.dwNumberOfProcessors;
#else
    const long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
#endif
}

lxa_pool* lxa_pool_new(int threads) {
    lxa_pool* p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->size = 1;
#if !defined(LXAAC_NO_THREADS)
    p->th = calloc((size_t)threads, sizeof *p->th);
    p->args = calloc((size_t)threads, sizeof *p->args);
    if (!p->th || !p->args) { free(p->th); free(p->args); free(p); return NULL; }
#if defined(_WIN32)
    InitializeSRWLock(&p->m); InitializeConditionVariable(&p->start); InitializeConditionVariable(&p->done);
#else
    pthread_mutex_init(&p->m, NULL); pthread_cond_init(&p->start, NULL); pthread_cond_init(&p->done, NULL);
#endif
    /* the stack must hold the scratch of the encoder; some systems default to 128 KB. If a thread cannot be started, the
     * others do the work. */
    for (int i = 1; i < threads; ++i) {
        p->args[i].p = p; p->args[i].id = p->size;
#if defined(_WIN32)
        HANDLE h = (HANDLE)_beginthreadex(NULL, 1 << 20, worker, &p->args[i], 0, NULL);
        if (!h) break;
        p->th[p->size++] = h;
#else
        pthread_attr_t at;
        pthread_attr_init(&at); pthread_attr_setstacksize(&at, 1 << 20);
        const int bad = pthread_create(&p->th[p->size], &at, worker, &p->args[i]);
        pthread_attr_destroy(&at);
        if (bad) break;
        p->size++;
#endif
    }
#else
    (void)threads;
#endif
    return p;
}

void lxa_pool_free(lxa_pool* p) {
    if (!p) return;
#if !defined(LXAAC_NO_THREADS)
    LOCK(&p->m); p->quit = 1; UNLOCK(&p->m);
    WAKE(&p->start);
    for (int i = 1; i < p->size; ++i) {
#if defined(_WIN32)
        WaitForSingleObject(p->th[i], INFINITE); CloseHandle(p->th[i]);
#else
        pthread_join(p->th[i], NULL);
#endif
    }
#if !defined(_WIN32)
    pthread_mutex_destroy(&p->m); pthread_cond_destroy(&p->start); pthread_cond_destroy(&p->done);
#endif
    free(p->th); free(p->args);
#endif
    free(p);
}

int lxa_pool_size(const lxa_pool* p) { return p->size; }

void lxa_parallel(lxa_pool* p, int n, int grain, lxa_task fn, void* ctx) {
    if (n <= 0) return;
    LOCK(&p->m);
    p->fn = fn; p->ctx = ctx; p->n = n; p->grain = grain; p->next = 0; p->busy = p->size - 1; p->job++;
    UNLOCK(&p->m);
#if !defined(LXAAC_NO_THREADS)
    if (p->size > 1) WAKE(&p->start);
#endif
    run(p, 0);
#if !defined(LXAAC_NO_THREADS)
    LOCK(&p->m);
    while (p->busy > 0) WAIT(&p->done, &p->m);
    UNLOCK(&p->m);
#endif
}

#if defined(LXAAC_NO_THREADS)
void lxa_once(void (*fn)(void)) { static int done; if (!done) { done = 1; fn(); } }
#elif defined(_WIN32)
static BOOL CALLBACK once_cb(PINIT_ONCE o, PVOID fn, PVOID* x) { (void)o; (void)x; (*(void (**)(void))fn)(); return TRUE; }
void lxa_once(void (*fn)(void)) { static INIT_ONCE once = INIT_ONCE_STATIC_INIT; InitOnceExecuteOnce(&once, once_cb, &fn, NULL); }
#else
void lxa_once(void (*fn)(void)) { static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, fn); }
#endif
