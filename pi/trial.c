#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#include "event.h"
#include "watch.skel.h"

enum { L, M, H };
static sem_t ready, gate[3];
static pthread_mutex_t lock;
static int tid[3], interference;
static unsigned long long held, request, acquired, release_start, m_start, m_end;

#define CHECK(call) do { int rc = (call); if (rc) { \
    fprintf(stderr, "%s: %s\n", #call, strerror(rc < 0 ? errno : rc)); \
    _exit(1); } } while (0)

static unsigned long long now(clockid_t clock)
{
    struct timespec t;
    CHECK(clock_gettime(clock, &t));
    return t.tv_sec * 1000000000ULL + t.tv_nsec;
}

static void burn(int ms)
{
    unsigned long long stop = now(CLOCK_THREAD_CPUTIME_ID) + ms*1000000ULL;
    while (now(CLOCK_THREAD_CPUTIME_ID) < stop)
        for (int i=0; i<512; ++i) __asm__ volatile("" ::: "memory");
}

static void *worker(void *arg)
{
    long role = (long)arg;
    struct sched_param param = {.sched_priority = 10 + 10*role};
    tid[role] = gettid();
    CHECK(pthread_setschedparam(pthread_self(), SCHED_FIFO, &param));
    CHECK(sem_post(&ready));
    CHECK(sem_wait(&gate[role]));
    if (role == L) {
        CHECK(pthread_mutex_lock(&lock));
        held = now(CLOCK_MONOTONIC);
        CHECK(sem_post(&gate[H]));
        burn(20);
        release_start = now(CLOCK_MONOTONIC);
        CHECK(pthread_mutex_unlock(&lock));
    } else if (role == H) {
        // H outranks M. Even after posting M, H runs until it blocks on R.
        CHECK(sem_post(&gate[M]));
        request = now(CLOCK_MONOTONIC);
        CHECK(pthread_mutex_lock(&lock));
        acquired = now(CLOCK_MONOTONIC);
        CHECK(pthread_mutex_unlock(&lock));
    } else {
        m_start = now(CLOCK_MONOTONIC);
        if (interference) burn(interference);
        m_end = now(CLOCK_MONOTONIC);
    }
    return NULL;
}

static int emit(void *ctx, void *data, size_t size)
{
    (void)ctx;
    if (size != sizeof(struct event)) return -1;
    struct event *e = data;
    printf("event %llu %d %d %d %d %d %d\n",e->ns,e->kind,e->tid,
           e->other,e->before,e->after,e->cpu);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 3 || (strcmp(argv[1],"pi") && strcmp(argv[1],"plain"))) return 2;
    char *end;
    long ms = strtol(argv[2], &end, 10);
    if (*end || end == argv[2] || ms<0 || ms>500) return 2;
    interference = ms;
    alarm(6);
    struct rlimit cap = {700000, 750000};
    CHECK(setrlimit(RLIMIT_RTTIME, &cap));
    cpu_set_t mask;
    CHECK(sched_getaffinity(0, sizeof(mask), &mask));
    if (CPU_COUNT(&mask)<2) return 2;
    int cpu=CPU_SETSIZE-1;
    while (!CPU_ISSET(cpu, &mask)) --cpu;
    CPU_ZERO(&mask);
    CPU_SET(cpu, &mask);
    CHECK(sched_setaffinity(0, sizeof(mask), &mask));

    pthread_mutexattr_t attr;
    CHECK(pthread_mutexattr_init(&attr));
    CHECK(pthread_mutexattr_setprotocol(&attr,
        !strcmp(argv[1],"pi") ? PTHREAD_PRIO_INHERIT : PTHREAD_PRIO_NONE));
    CHECK(pthread_mutex_init(&lock, &attr));
    CHECK(pthread_mutexattr_destroy(&attr));
    CHECK(sem_init(&ready,0,0));
    pthread_t threads[3];
    for (long i=0;i<3;++i) {
        CHECK(sem_init(&gate[i],0,0));
        CHECK(pthread_create(&threads[i],NULL,worker,(void *)i));
        CHECK(sem_wait(&ready));
    }
    struct watch_bpf *obj = watch_bpf__open();
    if (!obj) return 1;
    memcpy((void *)obj->rodata->ids,tid,sizeof(tid));
    if (watch_bpf__load(obj) || watch_bpf__attach(obj)) return 1;
    struct ring_buffer *rb = ring_buffer__new(bpf_map__fd(obj->maps.events),emit,NULL,NULL);
    if (!rb) return 1;
    CHECK(sem_post(&gate[L]));
    for(int i=0;i<3;++i) CHECK(pthread_join(threads[i],NULL));
    watch_bpf__detach(obj);
    printf("threads %d %d %d %d\n",tid[L],tid[M],tid[H],cpu);
    printf("markers %llu %llu %llu %llu %llu %llu\n",
           held,request,release_start,acquired,m_start,m_end);
    int n=ring_buffer__consume(rb);
    int ok=n>0 && !obj->bss->lost;
    if (!ok) fprintf(stderr,"events=%d lost=%u\n",n,obj->bss->lost);
    ring_buffer__free(rb);
    watch_bpf__destroy(obj);
    CHECK(pthread_mutex_destroy(&lock));
    return ok ? 0 : 1;
}
