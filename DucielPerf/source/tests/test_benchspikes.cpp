// Test for the benchmark's slowest-frame keeper (src/modules/benchspikes_core.h).
#include <stdio.h>

#include "../src/modules/benchspikes_core.h"

using namespace benchspikes;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

int main() {
    printf("test_benchspikes\n");
    Slowest<3> k;
    check("first values fill the slots", k.offer(5) == 0 && k.offer(9) == 1 && k.offer(7) == 2);
    check("not slower than the fastest kept: refused", k.offer(5) == -1 && k.offer(4) == -1);
    int s = k.offer(8); // replaces 5 (slot 0)
    check("slower: replaces the fastest kept", s == 0 && k.v[0] == 8);
    int o[3];
    int n = k.sorted(o);
    check("sorted slowest first", n == 3 && k.v[o[0]] == 9 && k.v[o[1]] == 8 && k.v[o[2]] == 7);
    k.clear();
    check("clear", k.n == 0 && k.offer(1) == 0);

    // Many values: the K largest stay.
    Slowest<4> m;
    for (int i = 0; i < 1000; i++) m.offer((double)((i * 7919) % 1000));
    int q[4];
    n = m.sorted(q);
    check("1000 values: the 4 largest", n == 4 && m.v[q[0]] == 999 && m.v[q[1]] == 998 && m.v[q[2]] == 997 &&
                                            m.v[q[3]] == 996);

    Slowest<8> c;
    c.cap = 2;
    c.offer(1), c.offer(3), c.offer(2);
    check("runtime cap: the 2 largest of 1, 3, 2", c.n == 2 && ((c.v[0] == 2 && c.v[1] == 3) || (c.v[0] == 3 && c.v[1] == 2)));
    c.cap = 0;
    c.clear();
    check("cap 0: nothing kept", c.offer(5) == -1 && c.n == 0);

    check("excess: spike mean minus all mean", excess(30, 3, 100, 20) == 5.0);
    check("excess: no frames", excess(30, 0, 100, 20) == 0 && excess(30, 3, 100, 0) == 0);

    printf(g_failures ? "FAILED (%d)\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
