#define main pfhist_cli
#include "../labs/task1_memory/user/pfhist.c"
#undef main
#include <assert.h>

int main(void)
{
    __u64 h[64] = {};
    assert(percentile(h, 64, 0, 99) == -1);
    h[0] = h[11] = h[63] = 1;
    assert(percentile(h, 64, 3, 50) == 11);
    assert(percentile(h, 64, 3, 99) == 63);
    interval(0);
    interval(11);
    interval(63);
    return 0;
}
