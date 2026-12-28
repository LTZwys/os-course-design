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
#include "../pi/event.h"
#include "watch.skel.h"

#include "policy.skel.h"

enum { MAX_LOCKS=5, MAX_THREADS=7 };
static struct policy_bpf *policy;
static int depth, cycle, tid[MAX_THREADS];
static int owner[MAX_LOCKS], waiting[MAX_THREADS];
static pthread_mutex_t locks[MAX_LOCKS], guard=PTHREAD_MUTEX_INITIALIZER;
static sem_t ready, gate[MAX_THREADS], established, run_low;
struct action {
    unsigned long long ns;
    const char *op;
    int thread, lock, holder, tip;
};
static struct action logbuf[64];
static int count;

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

/* Under guard, follow thread -> requested mutex -> holder.
 * -2 denotes a cycle and -1 an inactive or incomplete dependency. */
static int terminal(int t)
{
    unsigned seen=0;
    if (waiting[t]<0) return -1;
    while (t>=0 && waiting[t]>=0) {
        if (seen & (1u<<t)) return -2;
        seen |= 1u<<t;
        int next=owner[waiting[t]];
        /* Each lock has one waiter. During unlock handoff that waiter
         * is the next thread that can advance the chain. */
        if (next<0) return t==depth ? -1 : t;
        t=next;
    }
    return t;
}

static void record(const char *op, int i, int k)
{
    int tip=terminal(depth);
    if (policy)
        __atomic_store_n(&policy->bss->target,tip>=0 ? tid[tip] : 0,__ATOMIC_RELEASE);
    if (count>=64) _exit(3);
    logbuf[count++]=(struct action){now(CLOCK_MONOTONIC),op,i,k,owner[k],tip};
}

static int take(int i, int k)
{
    CHECK(pthread_mutex_lock(&guard));
    if (owner[k]>=0) {
        waiting[i]=k;
        if (terminal(i)==-2) {
            waiting[i]=-1;
            record("reject",i,k);
            CHECK(pthread_mutex_unlock(&guard));
            return EDEADLK;
        }
        record("wait",i,k);
    }
    CHECK(pthread_mutex_unlock(&guard));
    if (i==depth) {
        CHECK(sem_post(&gate[depth+1]));
        CHECK(sem_post(&run_low));
    } else if (i>0 && k==i-1) {
        CHECK(sem_post(&established));
    }

    CHECK(pthread_mutex_lock(&locks[k]));
    CHECK(pthread_mutex_lock(&guard));
    waiting[i]=-1;
    owner[k]=i;
    record("got",i,k);
    CHECK(pthread_mutex_unlock(&guard));
    return 0;
}

static void drop(int i, int k)
{
    CHECK(pthread_mutex_lock(&guard));
    if (owner[k]!=i) _exit(3);
    owner[k]=-1;
    record("release",i,k);
    CHECK(pthread_mutex_unlock(&guard));
    /* No fresh requests during unwind. A woken RT successor must never
     * wait on bookkeeping while its predecessor has lost inherited prio. */
    CHECK(pthread_mutex_unlock(&locks[k]));
}

static void *worker(void *arg)
{
    int i=(long)arg;
    tid[i]=gettid();
    if (!cycle) {
        struct sched_param p={.sched_priority=policy ? 0 :
            i==depth ? 30 : i>depth ? 20 : 10+i};
        CHECK(sched_setscheduler(0,policy ? 7 : SCHED_FIFO,&p));
    }
    CHECK(sem_post(&ready));
    CHECK(sem_wait(&gate[i]));
    if (i>depth) {
        burn(100);
    } else if (i==depth) {
        CHECK(take(i,i-1));
        drop(i,i-1);
    } else {
        CHECK(take(i,i));
        if (!i) {
            CHECK(sem_post(&established));
            CHECK(sem_wait(&run_low));
            if (cycle) {
                if (take(i,depth-1)!=EDEADLK) _exit(3);
            } else burn(20);
        } else {
            CHECK(take(i,i-1));
            drop(i,i-1);
        }
        drop(i,i);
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
    if (argc!=3 || strlen(argv[2])!=1) return 2;
    depth=argv[2][0]-'0';
    if (depth<2 || depth>MAX_LOCKS) return 2;
    cycle=!strcmp(argv[1],"cycle");
    int aware=!strcmp(argv[1],"aware"), ext=aware || !strcmp(argv[1],"fifo");
    if (!cycle && !ext && strcmp(argv[1],"pi") && strcmp(argv[1],"plain")) return 2;
    int nthreads=cycle ? depth : depth+2;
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
    memset(waiting,-1,sizeof(waiting));
    memset(owner,-1,sizeof(owner));
    for (int i=0;i<depth;i++) CHECK(pthread_mutex_init(&locks[i],&attr));
    CHECK(pthread_mutexattr_destroy(&attr));
    struct bpf_link *link=NULL;
    if (ext) {
        policy=policy_bpf__open();
        if (!policy) return 1;
        policy->rodata->aware=aware;
        if (policy_bpf__load(policy)) return 1;
        link=bpf_map__attach_struct_ops(policy->maps.chain_ops);
        if (!link) return 1;
    }
    CHECK(sem_init(&run_low,0,0));
    CHECK(sem_init(&established,0,0));
    CHECK(sem_init(&ready,0,0));
    pthread_t threads[MAX_THREADS];
    for (long i=0;i<nthreads;++i) {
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
    if (policy) policy->bss->competitor=tid[depth+1];
    for (int i=0;i<depth;i++) {
        CHECK(sem_post(&gate[i]));
        CHECK(sem_wait(&established));
        usleep(1000);
    }
    CHECK(sem_post(cycle ? &run_low : &gate[depth]));
    for (int i=0;i<nthreads;i++) CHECK(pthread_join(threads[i],NULL));
    watch_bpf__detach(obj);
    if (policy) {
        if (bpf_link__fd(link)<0) return 1;
        printf("stats %u %u %u\n",policy->bss->boosted,policy->bss->normal,policy->bss->yielded);
        bpf_link__destroy(link);
        policy_bpf__destroy(policy);
    }
    printf("ids");
    for (int i=0;i<nthreads;i++) {
        if (waiting[i]!=-1) return 1;
        printf(" %d",tid[i]);
    }
    puts("");
    for (int i=0;i<count;i++) {
        struct action a=logbuf[i];
        printf("action %llu %s %d %d %d %d\n",a.ns,a.op,a.thread,a.lock,a.holder,a.tip);
    }
    for (int i=0;i<depth;i++) {
        if (owner[i]!=-1) return 1;
        CHECK(pthread_mutex_destroy(&locks[i]));
    }
    int n=ring_buffer__consume(rb);
    int ok=n>0 && !obj->bss->lost;
    if (!ok) fprintf(stderr,"events=%d lost=%u\n",n,obj->bss->lost);
    ring_buffer__free(rb);
    watch_bpf__destroy(obj);
    return ok ? 0 : 1;
}
