// Server messages by opcode (0.9.48; pure logic, tested by
// tests/test_packetstats.cpp). Used by framestats.cpp's packet counter.
//
// NetClient::ProcessMessage (0x537AA0) reads the opcode as the message's
// first uint16 (CDataStore: +4 buffer, +8 base offset, +0x10 size, +0x14
// read position) and calls that opcode's handler, which fires the addons'
// events. The `packet` counter only gave the total; freeze reports with
// 0.5-1.5 s in packet handlers could not say which messages they were.
//
//   FrameOps  the opcodes of one frame (most time first in a freeze report)
//   Totals    per opcode for the session part since the last log: calls,
//             time, longest single message
//
// Only outermost messages are counted (a handler that dispatches another
// message counts it inside its own time).
#pragma once

#include <stdint.h>
#include <string.h>

namespace packetstats {

constexpr uint32_t OPS = 0x1000; // opcodes kept apart; higher ones share the last slot
constexpr uint32_t OTHER = OPS - 1;
inline uint32_t slot(uint32_t op) { return op < OTHER ? op : OTHER; }

// Opcode at the read position of a CDataStore, or -1 when it cannot be read.
inline int peekOpcode(const uint8_t *store) {
    const uint8_t *buf;
    uint32_t base, alloc, size, read;
    memcpy(&buf, store + 4, sizeof buf);
    memcpy(&base, store + 8, 4);
    memcpy(&alloc, store + 0xC, 4);
    memcpy(&size, store + 0x10, 4);
    memcpy(&read, store + 0x14, 4);
    if (!buf || read + 2 > size || read < base || read - base + 2 > alloc) return -1;
    return buf[read - base] | (buf[read - base + 1] << 8);
}

struct FrameOps {
    static constexpr int N = 16;
    uint16_t op[N];
    uint32_t calls[N];
    int64_t ticks[N];
    uint32_t n;
    uint32_t more_calls; // opcodes beyond N distinct ones
    int64_t more_ticks;

    void clear() { n = more_calls = 0, more_ticks = 0; }
    void add(uint32_t o, int64_t t) {
        for (uint32_t i = 0; i < n; i++)
            if (op[i] == o) {
                calls[i]++;
                ticks[i] += t;
                return;
            }
        if (n < (uint32_t)N) {
            op[n] = (uint16_t)o, calls[n] = 1, ticks[n] = t;
            n++;
            return;
        }
        more_calls++;
        more_ticks += t;
    }
    // Indices into op/calls/ticks, most time first.
    int order(int *idx) const {
        for (uint32_t i = 0; i < n; i++) {
            int j = (int)i;
            while (j > 0 && ticks[idx[j - 1]] < ticks[i]) {
                idx[j] = idx[j - 1];
                j--;
            }
            idx[j] = (int)i;
        }
        return (int)n;
    }
};

struct Op {
    uint32_t calls;
    int64_t ticks, max;
};

struct Totals {
    Op *op; // OPS entries, zeroed
    uint32_t calls;
    int64_t ticks;

    void add(uint32_t o, int64_t t) {
        Op &x = op[slot(o)];
        x.calls++;
        x.ticks += t;
        if (t > x.max) x.max = t;
        calls++;
        ticks += t;
    }
    // The n opcodes with the most time (byMax: the longest single message), most first.
    int top(uint32_t *out, int n, bool byMax) const {
        int k = 0;
        for (uint32_t i = 0; i < OPS; i++) {
            if (!op[i].calls) continue;
            int64_t v = byMax ? op[i].max : op[i].ticks;
            int j = k < n ? k++ : n;
            if (j == n) {
                const Op &last = op[out[n - 1]];
                if (v <= (byMax ? last.max : last.ticks)) continue;
                j = n - 1;
            }
            while (j > 0 && (byMax ? op[out[j - 1]].max : op[out[j - 1]].ticks) < v) {
                out[j] = out[j - 1];
                j--;
            }
            out[j] = i;
        }
        return k;
    }
    void clear() {
        memset(op, 0, sizeof(Op) * OPS);
        calls = 0;
        ticks = 0;
    }
};

// Names of common 1.12 server messages (vMaNGOS opcode list); others are shown in hex.
inline const char *name(uint32_t o) {
    switch (o) {
    case 0x051: return "SMSG_NAME_QUERY_RESPONSE";
    case 0x058: return "SMSG_ITEM_QUERY_SINGLE_RESPONSE";
    case 0x061: return "SMSG_CREATURE_QUERY_RESPONSE";
    case 0x07D: return "SMSG_GROUP_LIST";
    case 0x07E: return "SMSG_PARTY_MEMBER_STATS";
    case 0x08A: return "SMSG_GUILD_ROSTER";
    case 0x096: return "SMSG_MESSAGECHAT";
    case 0x0A9: return "SMSG_UPDATE_OBJECT";
    case 0x0AA: return "SMSG_DESTROY_OBJECT";
    case 0x0DD: return "SMSG_MONSTER_MOVE";
    case 0x0EE: return "MSG_MOVE_HEARTBEAT";
    case 0x131: return "SMSG_SPELL_START";
    case 0x132: return "SMSG_SPELL_GO";
    case 0x14A: return "SMSG_ATTACKERSTATEUPDATE";
    case 0x160: return "SMSG_LOOT_RESPONSE";
    case 0x1F6: return "SMSG_COMPRESSED_UPDATE_OBJECT";
    case 0x24E: return "SMSG_PERIODICAURALOG";
    case 0x250: return "SMSG_SPELLNONMELEEDAMAGELOG";
    case 0x25C: return "SMSG_AUCTION_LIST_RESULT";
    default: return nullptr;
    }
}

} // namespace packetstats
