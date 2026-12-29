// SPDX-License-Identifier: GPL-2.0
#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>
#include <bpf/bpf_core_read.h>
char LICENSE[] SEC("license") = "GPL";
const volatile int aware;
int target, competitor, last;
unsigned int consecutive, boosted, normal, yielded;

SEC("struct_ops/select_cpu")
s32 BPF_PROG(choose, struct task_struct *p, s32 prev, u64 flags)
{
    return prev;
}

/* All participating threads are pinned to one CPU. The controller publishes
 * only the runnable end of the dependency chain. No priority field is edited. */
SEC("struct_ops/enqueue")
void BPF_PROG(enqueue, struct task_struct *p, u64 flags)
{
    int id = BPF_CORE_READ(p, pid);
    if (aware && id == target && id > 0) {
        if (id != last) {
            last = id;
            consecutive = 0;
        }
        if (consecutive < 3) {
            consecutive++;
            boosted++;
            scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, 4000000, flags);
            return;
        }
        yielded++;
        consecutive = 0;
    }
    if (id == competitor || id == target) normal++;
    scx_bpf_dsq_insert(p, SCX_DSQ_GLOBAL, 4000000, flags);
}

SEC(".struct_ops.link")
struct sched_ext_ops chain_ops = {
    .select_cpu = (void *)choose,
    .enqueue = (void *)enqueue,
    .flags = SCX_OPS_SWITCH_PARTIAL,
    .name = "chain_lab",
};
