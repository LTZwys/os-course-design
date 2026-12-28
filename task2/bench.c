#define _GNU_SOURCE
#include <errno.h>
#include <inttypes.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#ifndef SCHED_EXT
#define SCHED_EXT 7
#endif
static uint64_t ns(clockid_t clock)
{
    struct timespec t;
    if (clock_gettime(clock, &t)) { perror("clock"); exit(1); }
    return t.tv_sec * 1000000000ULL + t.tv_nsec;
}
static uint64_t work(uint64_t x, unsigned n)
{
    for (unsigned i=0; i<n; ++i)
        x = x * 6364136223846793005ULL + 1442695040888963407ULL;
    return x;
}
// Arguments: class, kind, CPU, ready pipe, gate pipe, duration (seconds).
int main(int argc, char **argv)
{
    if (argc != 7) return 2;
    int policy = !strcmp(argv[1],"default") ? SCHED_OTHER : SCHED_EXT;
    int periodic = !strcmp(argv[2],"periodic"), fixed = !strcmp(argv[2],"fixed");
    int cpu = atoi(argv[3]), sec = atoi(argv[6]);
    if (cpu < 0 || cpu >= CPU_SETSIZE || sec < 1 || sec > 300) return 2;
    cpu_set_t mask;
    CPU_ZERO(&mask);
    CPU_SET(cpu,&mask);
    struct sched_param param = {0};
    if (sched_setaffinity(0,sizeof(mask),&mask) ||
        sched_setscheduler(0,policy,&param) || sched_getscheduler(0)!=policy) {
        perror("scheduler"); return 1;
    }
    uint64_t *late = calloc(sec*100,sizeof(*late)), start;
    if (!late || write(atoi(argv[4]),"R",1)!=1 ||
        read(atoi(argv[5]),&start,sizeof(start))!=sizeof(start)) return 1;
    uint64_t until = start + sec*1000000000ULL, x=1, units=0;
    uint64_t cpu0 = ns(CLOCK_PROCESS_CPUTIME_ID);
    if (periodic) {
        for (int i=0;i<sec*100;) {
            uint64_t at = start + i*10000000ULL;
            struct timespec t = {at/1000000000,at%1000000000};
            int err;
            do { err=clock_nanosleep(CLOCK_MONOTONIC,TIMER_ABSTIME,&t,NULL); }
            while (err==EINTR);
            if (err) return 1;
            uint64_t delay=ns(CLOCK_MONOTONIC)-at;
            late[units]=delay;
            // Skip expired releases instead of replaying a growing backlog.
            i += 1 + delay/10000000ULL;
            x=work(x,100000);
            units++;
        }
    } else {
        do {
            x=work(x,1000000);
            units++;
        } while (fixed ? units < 400 : ns(CLOCK_MONOTONIC)<until);
    }
    uint64_t elapsed = ns(CLOCK_MONOTONIC)-start;
    uint64_t used = ns(CLOCK_PROCESS_CPUTIME_ID)-cpu0;
    struct rusage r;
    if (getrusage(RUSAGE_SELF,&r)) return 1;
    printf("%"PRIu64" %"PRIu64" %"PRIu64" %"PRIu64" %ld %ld %d\n",
           elapsed,used,units,x,r.ru_nvcsw,r.ru_nivcsw,sched_getscheduler(0));
    if (periodic)
        for (uint64_t i=0;i<units;i++) printf("%"PRIu64"\n",late[i]);
    free(late);
    return 0;
}
