// SPDX-License-Identifier: GPL-2.0
#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include "event.h"
char LICENSE[] SEC("license") = "GPL";

#ifndef WATCH_COUNT
#define WATCH_COUNT 3
#endif
const volatile int ids[WATCH_COUNT] = {};
unsigned int lost;
struct {
    __uint(type, BPF_MAP_TYPE_RINGBUF);
    __uint(max_entries, 256 * 1024);
} events SEC(".maps");

static __always_inline int ours(int tid)
{
    if (tid <= 0) return 0;
#pragma unroll
    for (int i = 0; i < WATCH_COUNT; i++)
        if (tid == ids[i]) return 1;
    return 0;
}

static __always_inline int record(int kind, int tid, int other, int before, int after)
{
    struct event *e = bpf_ringbuf_reserve(&events, sizeof(*e), 0);
    if (!e) {
        __sync_fetch_and_add(&lost, 1);
        return 0;
    }
    e->ns = bpf_ktime_get_ns();
    e->cpu = bpf_get_smp_processor_id();
    e->kind = kind;
    e->tid = tid;
    e->other = other;
    e->before = before;
    e->after = after;
    bpf_ringbuf_submit(e, 0);
    return 0;
}

SEC("tp/sched/sched_switch")
int switched(struct trace_event_raw_sched_switch *ctx)
{
    int a = ctx->prev_pid, b = ctx->next_pid;
    if (!ours(a) && !ours(b)) return 0;
    return record(SWITCH, ours(a) ? a : -1, ours(b) ? b : -1,
                  ctx->prev_prio, ctx->next_prio);
}

SEC("tp/sched/sched_wakeup")
int woken(struct trace_event_raw_sched_wakeup_template *ctx)
{
    if (!ours(ctx->pid)) return 0;
    return record(WAKE, ctx->pid, 0, ctx->prio, ctx->prio);
}

SEC("tp/sched/sched_pi_setprio")
int boosted(struct trace_event_raw_sched_pi_setprio *ctx)
{
    if (!ours(ctx->pid)) return 0;
    return record(PRIORITY, ctx->pid, 0, ctx->oldprio, ctx->newprio);
}
