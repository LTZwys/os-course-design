#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
typedef unsigned long long u64;
#include "slice.skel.h"

static volatile sig_atomic_t stop;
static void finish(int sig) { (void)sig; stop = 1; }
int main(int argc, char **argv)
{
    if (argc != 2 || (strcmp(argv[1],"fixed") && strcmp(argv[1],"adaptive")))
        return 2;
    signal(SIGINT, finish);
    signal(SIGTERM, finish);
    struct slice_bpf *obj = slice_bpf__open();
    if (!obj) return 1;
    obj->rodata->adaptive = !strcmp(argv[1],"adaptive");
    int rc = 1;
    if (slice_bpf__load(obj)) goto out;
    struct bpf_link *link = bpf_map__attach_struct_ops(obj->maps.os_slice);
    if (!link) { perror("attach"); goto out; }
    puts("ready");
    fflush(stdout);
    while (!stop) usleep(100000);
    bpf_link__destroy(link);
    const struct slice_bpf__bss *s = obj->bss;
    printf("2ms=%llu 4ms=%llu 8ms=%llu skipped=%llu samples=%llu errors=%llu\n",
           s->short_count,s->normal_count,s->long_count,s->skipped,s->samples,s->errors);
    rc = s->errors || !s->samples;
out:
    slice_bpf__destroy(obj);
    return rc;
}
