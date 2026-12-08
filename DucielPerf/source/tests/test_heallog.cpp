// Test for the heal log body parser and spell memo (src/modules/heallog_core.h).
#include <stdio.h>

#include "../src/modules/heallog_core.h"

using namespace heallog;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-62s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static SpellMemo g_memo; // static: zeroed like the DLL's

int main() {
    printf("test_heallog\n");
    // target 0x1234 (mask 0x03), caster 0xF130000000ABCDEF (mask 0xC7),
    // spell 30000, amount 2, crit 0.
    const uint8_t body[] = {0x03, 0x34, 0x12,                               // target
                            0xC7, 0xEF, 0xCD, 0xAB, 0x30, 0xF1,             // caster: bytes 0,1,2,6,7
                            0x30, 0x75, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, // spell, amount
                            0x00};                                          // crit
    Heal h;
    check("full body parses", parse(body, sizeof body, &h));
    check("target guid", h.target == 0x1234);
    check("caster guid", h.caster == 0xF130000000ABCDEFull);
    check("spell and amount", h.spell == 30000 && h.amount == 2 && !h.crit);
    bool all = true;
    for (uint32_t n = 0; n < sizeof body; n++) all &= !parse(body, n, &h);
    check("every truncated body is refused", all);
    const uint8_t zero[] = {0x00, 0x00, 1, 0, 0, 0, 5, 0, 0, 0, 1};
    check("empty guids, crit", parse(zero, sizeof zero, &h) && h.target == 0 && h.caster == 0 && h.spell == 1 &&
                                    h.amount == 5 && h.crit);

    check("name Vampirism hidden", hiddenName("Vampirism"));
    check("other names, null shown", !hiddenName("Flash of Light") && !hiddenName("vampirism") &&
                                        !hiddenName("Vampiric Embrace") && !hiddenName(nullptr));

    g_memo.clear();
    check("memo: unknown at first", g_memo.get(30000) == SpellMemo::UNKNOWN);
    check("memo: spell 0 unknown in a fresh table", g_memo.get(0) == SpellMemo::UNKNOWN);
    g_memo.put(30000, true);
    g_memo.put(19750, false);
    check("memo: kept", g_memo.get(30000) == SpellMemo::HIDE && g_memo.get(19750) == SpellMemo::SHOW);
    check("memo: a colliding id is unknown", g_memo.get(30000 + SpellMemo::SIZE) == SpellMemo::UNKNOWN);
    g_memo.put(30000 + SpellMemo::SIZE, false);
    check("memo: collision replaces", g_memo.get(30000) == SpellMemo::UNKNOWN);

    // A message as ProcessMessage gets it: read position at the opcode, buffer base 0x10.
    uint8_t wire[2 + sizeof body];
    wire[0] = 0x50, wire[1] = 0x01;
    memcpy(wire + 2, body, sizeof body);
    uint16_t op = 0;
    const uint8_t *b = nullptr;
    uint32_t n = 0;
    check("peek: opcode and body", peek(wire, 0x10, 0x10 + sizeof wire, 0x10, &op, &b, &n) && op == 0x150 &&
                                       b == wire + 2 && n == sizeof body && parse(b, n, &h) && h.spell == 30000);
    check("peek: read past the opcode is refused", !peek(wire, 0x10, 0x10 + 1, 0x10, &op, &b, &n));
    check("peek: read before the base, past the end, no buffer",
          !peek(wire, 0x10, 0x30, 0x0F, &op, &b, &n) && !peek(wire, 0x10, 0x30, 0x31, &op, &b, &n) &&
              !peek(nullptr, 0, 0x30, 0, &op, &b, &n));

    printf(g_failures ? "test_heallog: %d FAILED\n" : "test_heallog: all ok\n", g_failures);
    return g_failures ? 1 : 0;
}
