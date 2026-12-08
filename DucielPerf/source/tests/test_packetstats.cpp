// Test for the server message tally by opcode (src/modules/packetstats_core.h).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/modules/packetstats_core.h"

using namespace packetstats;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

// A CDataStore as the client lays it out: vtable, buffer, base, alloc, size, read.
struct Store {
    uint32_t vtbl;
    const uint8_t *buf;
    uint32_t base, alloc, size, read;
};

int main() {
    printf("test_packetstats\n");
    uint8_t data[8] = {0xA9, 0x00, 1, 2, 3, 0xF6, 0x01, 0};
    Store s{0, data, 0, 8, 8, 0};
    check("opcode at read position 0", peekOpcode((const uint8_t *)&s) == 0x0A9);
    s.read = 5;
    check("opcode further in", peekOpcode((const uint8_t *)&s) == 0x1F6);
    s.read = 7;
    check("not enough bytes left", peekOpcode((const uint8_t *)&s) == -1);
    s.read = 2, s.base = 4;
    check("read before the buffer's base", peekOpcode((const uint8_t *)&s) == -1);
    s.read = 6, s.base = 4, s.alloc = 3;
    check("past the allocated part", peekOpcode((const uint8_t *)&s) == -1);
    s.read = 5, s.base = 4, s.alloc = 4;
    check("base offset applied", peekOpcode((const uint8_t *)&s) == (data[1] | (data[2] << 8)));
    Store z{0, nullptr, 0, 8, 8, 0};
    check("no buffer", peekOpcode((const uint8_t *)&z) == -1);

    FrameOps f;
    f.clear();
    for (int i = 0; i < 3; i++) f.add(0x0A9, 10);
    f.add(0x096, 50);
    f.add(0x132, 5);
    int idx[FrameOps::N];
    int n = f.order(idx);
    check("frame: three opcodes, most time first",
          n == 3 && f.op[idx[0]] == 0x096 && f.op[idx[1]] == 0x0A9 && f.calls[idx[1]] == 3 && f.op[idx[2]] == 0x132);
    for (int i = 0; i < 40; i++) f.add(0x200 + i, 1);
    check("frame: beyond 16 distinct opcodes counted as more", f.n == FrameOps::N && f.more_calls == 40 - 13 &&
                                                                  f.more_ticks == 40 - 13);
    f.clear();
    check("frame: clear", f.n == 0 && f.more_calls == 0 && f.order(idx) == 0);

    Totals t{(Op *)calloc(OPS, sizeof(Op)), 0, 0};
    for (int i = 0; i < 100; i++) t.add(0x0A9, 2);           // 200 in all, longest 2
    t.add(0x096, 150);                                        // 150, longest 150
    for (int i = 0; i < 10; i++) t.add(0x0DD, 3);            // 30
    t.add(0x5000, 7);                                         // high opcode: last slot
    uint32_t top[3];
    n = t.top(top, 3, false);
    check("totals: by time", n == 3 && top[0] == 0x0A9 && top[1] == 0x096 && top[2] == 0x0DD);
    n = t.top(top, 2, true);
    check("totals: by longest message", n == 2 && top[0] == 0x096 && top[1] == OTHER);
    check("totals: sums", t.calls == 112 && t.ticks == 200 + 150 + 30 + 7 && t.op[0x0A9].max == 2);
    check("high opcodes share the last slot", t.op[OTHER].calls == 1 && slot(0xFFFF) == OTHER && slot(0x0A9) == 0x0A9);
    uint32_t top10[10];
    check("fewer opcodes than asked", t.top(top10, 10, false) == 4);
    t.clear();
    check("totals: clear", t.calls == 0 && t.top(top, 3, false) == 0);
    check("names", !strcmp(name(0x0A9), "SMSG_UPDATE_OBJECT") && name(0x123) == nullptr);

    printf(g_failures ? "FAILED (%d)\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
