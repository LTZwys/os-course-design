// SPDX-License-Identifier: GPL-2.0
#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>
#include <bpf/bpf_core_read.h>

char LICENSE[] SEC("license") = "GPL";
const volatile int adaptive = 0;
struct history { u64 start, budget; u32 ema; };
struct {
    __uint(type, BPF_MAP_TYPE_TASK_STORAGE);
    __uint(map_flags, BPF_F_NO_PREALLOC);
    __type(key, int);
    __type(value, struct history);
} histories SEC(".maps");

u64 short_count, normal_count, long_count, skipped, samples, errors;

SEC("struct_ops/select_cpu")
s32 BPF_PROG(choose, struct task_struct *p, s32 prev, u64 flags)
{
    return prev;
}

SEC("struct_ops/enqueue")
void BPF_PROG(queue_task, struct task_struct *p, u64 flags)
{
    struct history initial = { .ema = 500 };
    struct history *h = bpf_task_storage_get(&histories, p, &initial,
                                             BPF_LOCAL_STORAGE_GET_F_CREATE);
    u64 budget = 4000000;
    if (!h)
        __sync_fetch_and_add(&errors, 1);
    if (adaptive && h && h->ema < 300) {
        budget = 2000000;
        __sync_fetch_and_add(&short_count, 1);
    } else if (adaptive && h && h->ema >= 800) {
        budget = 8000000;
        __sync_fetch_and_add(&long_count, 1);
    } else {
        __sync_fetch_and_add(&normal_count, 1);
    }
    if (h)
        h->budget = budget;
    scx_bpf_dsq_insert(p, SCX_DSQ_GLOBAL, budget, flags);
}

SEC("struct_ops/running")
void BPF_PROG(begin_run, struct task_struct *p)
{
    struct history *h = bpf_task_storage_get(&histories, p, NULL, 0);
    if (h)
        h->start = BPF_CORE_READ(p, se.sum_exec_runtime);
}

SEC("struct_ops/stopping")
void BPF_PROG(end_run, struct task_struct *p, bool runnable)
{
    struct history *h = bpf_task_storage_get(&histories, p, NULL, 0);
    if (!h)
        return;
    u64 budget = h->budget, now = BPF_CORE_READ(p, se.sum_exec_runtime);
    if (!budget || now < h->start)
        return;
    u64 used = now - h->start;
    // Ignore partial runs while still runnable, e.g. higher-class preemption.
    if (runnable && used < budget && BPF_CORE_READ(p, scx.slice)) {
        __sync_fetch_and_add(&skipped, 1);
        return;
    }
    u32 ratio = used >= budget ? 1000 : used * 1000 / budget;
    h->ema = (3 * h->ema + ratio) / 4;
    __sync_fetch_and_add(&samples, 1);
}

SEC(".struct_ops.link")
struct sched_ext_ops os_slice = {
    .select_cpu = (void *)choose,
    .enqueue = (void *)queue_task,
    .running = (void *)begin_run,
    .stopping = (void *)end_run,
    .flags = SCX_OPS_SWITCH_PARTIAL,
    .name = "os_slice",
};
