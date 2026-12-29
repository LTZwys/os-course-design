/* Measure the reader, independently of the driver's notification counters. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <sys/wait.h>
#include "../labs/task3_pipe/include/kpipe.h"
#include "../common/bpf/event.h"
#include "../common/bpf/watch.skel.h"

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr,"failed: %s\n",#x); exit(1); } } while (0)
static int wakes, runs;
static int collect(void *ctx, void *data, size_t len)
{
    const struct event *event = data;
    (void)ctx;
    if (len != sizeof(*event)) return -1;
    wakes += event->kind == WAKE;
    runs += event->kind == SWITCH && event->other > 0;
    return 0;
}

static void measure(int fd, unsigned low)
{
    struct kpipe_wmark wm = { .low=low, .high=1 };
    struct kpipe_stats before, after;
    int gate[2], status;
    char bytes[64];
    REQUIRE(!ioctl(fd, KPIPE_IOC_SET_WMARK, &wm));
    REQUIRE(!ioctl(fd, KPIPE_IOC_GET_STATS, &before));
    REQUIRE(!pipe(gate));
    pid_t pid = fork();
    REQUIRE(pid >= 0);
    if (!pid) {
        char data[4096];
        alarm(6);
        close(gate[1]);
        if (read(gate[0], data, 1) != 1) _exit(2);
        for (int offset=0; offset<512*64;) {
            int n = read(fd, data, sizeof(data));
            if (n <= 0) _exit(3);
            for (int i=0; i<n; i++)
                if ((unsigned char)data[i] != ((offset+i)/64)%256) _exit(4);
            offset += n;
        }
        _exit(0);
    }
    close(gate[0]);
    struct watch_bpf *watch = watch_bpf__open();
    REQUIRE(watch);
    memcpy((void *)watch->rodata->ids, &pid, sizeof(pid));
    REQUIRE(!watch_bpf__load(watch) && !watch_bpf__attach(watch));
    struct ring_buffer *rb = ring_buffer__new(bpf_map__fd(watch->maps.events),
                                              collect, NULL, NULL);
    REQUIRE(rb);
    REQUIRE(write(gate[1], "x", 1) == 1);
    close(gate[1]);
    for (int i=0; i<512; i++) {
        memset(bytes, i, sizeof(bytes));
        REQUIRE(write(fd, bytes, sizeof(bytes)) == sizeof(bytes));
        usleep(100);
    }
    REQUIRE(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
    watch_bpf__detach(watch);
    wakes = runs = 0;
    REQUIRE(ring_buffer__consume(rb)>0 && !watch->bss->lost && runs>0);
    REQUIRE(!ioctl(fd, KPIPE_IOC_GET_STATS, &after));
    REQUIRE(after.bytes_read-before.bytes_read == 512*64);
    printf("low=%u calls=%llu reader_wakeups=%d reader_switch_ins=%d\n",
           low, after.wakeups_reader-before.wakeups_reader, wakes, runs);
    ring_buffer__free(rb);
    watch_bpf__destroy(watch);
}

int main(void)
{
    alarm(18);
    int fd = open("/dev/kpipe0", O_RDWR);
    REQUIRE(fd>=0);
    unsigned avail;
    REQUIRE(!ioctl(fd, KPIPE_IOC_GET_AVAIL, &avail) && !avail);
    measure(fd, 1);
    measure(fd, 4096);
    close(fd);
    return 0;
}
