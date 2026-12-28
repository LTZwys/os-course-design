enum kind { SWITCH, WAKE, PRIORITY };
struct event {
    unsigned long long ns;
    int kind, tid, other, before, after, cpu;
};
