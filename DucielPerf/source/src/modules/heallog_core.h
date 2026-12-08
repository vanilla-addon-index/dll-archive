// SMSG_SPELLHEALLOG body (heal log filter, perf_heallog.cpp). Pure, host-testable.
//
// Body read by the client's handler 0x5E89C0 (after the opcode):
//   packed guid target, packed guid caster, uint32 spell, uint32 amount, uint8 crit
// A packed guid is a mask byte followed by one byte per set bit.
#pragma once

#include <stdint.h>
#include <string.h>

namespace heallog {

struct Heal {
    uint64_t target, caster;
    uint32_t spell, amount;
    bool crit;
};

// Reads a packed guid at p[*i]; false when it runs past n.
inline bool readPackedGuid(const uint8_t *p, uint32_t n, uint32_t *i, uint64_t *out) {
    if (*i >= n) return false;
    const uint8_t mask = p[(*i)++];
    uint64_t g = 0;
    for (int b = 0; b < 8; b++) {
        if (!(mask & (1u << b))) continue;
        if (*i >= n) return false;
        g |= (uint64_t)p[(*i)++] << (8 * b);
    }
    *out = g;
    return true;
}

// The body of one heal log message; false when it is too short.
inline bool parse(const uint8_t *p, uint32_t n, Heal *h) {
    uint32_t i = 0;
    if (!readPackedGuid(p, n, &i, &h->target) || !readPackedGuid(p, n, &i, &h->caster)) return false;
    if (i + 9 > n) return false;
    memcpy(&h->spell, p + i, 4);
    memcpy(&h->amount, p + i + 4, 4);
    h->crit = p[i + 8] != 0;
    return true;
}

// Spell id -> hidden or not, filled on first sight (the name lookup is cheap but this
// runs for every heal message). Direct-mapped; a collision only costs a lookup again.
// One word per entry (id << 2 | state), so a reader never sees one spell's id with
// another's state.
struct SpellMemo {
    enum : uint8_t { UNKNOWN = 0, SHOW = 1, HIDE = 2 };
    static constexpr uint32_t SIZE = 512;
    volatile uint32_t slot[SIZE];
    void clear() {
        for (uint32_t i = 0; i < SIZE; i++) slot[i] = 0;
    }
    uint8_t get(uint32_t spell) const {
        const uint32_t v = slot[spell % SIZE];
        return (v >> 2) == (spell & 0x3FFFFFFF) ? (uint8_t)(v & 3) : (uint8_t)UNKNOWN;
    }
    void put(uint32_t spell, bool hide) { slot[spell % SIZE] = (spell << 2) | (hide ? HIDE : SHOW); }
};

// The body after the opcode of a message whose CDataStore read position is at the
// opcode (as NetClient::ProcessMessage receives it): its opcode, body and body size.
// CDataStore: buffer +4, the buffer's base offset +8, size +0x10, read position +0x14.
inline bool peek(const uint8_t *buf, uint32_t base, uint32_t size, uint32_t read, uint16_t *op,
                 const uint8_t **body, uint32_t *n) {
    if (!buf || read < base || read > size || size - read < 2) return false;
    const uint8_t *p = buf + (read - base);
    *op = (uint16_t)(p[0] | (p[1] << 8));
    *body = p + 2;
    *n = size - read - 2;
    return true;
}

// The spell names whose heal log lines are hidden (exact, case-sensitive: the client's
// own spell name). Vampirism is the item effect OctoWoW added to the combat log.
inline bool hiddenName(const char *name) { return name && strcmp(name, "Vampirism") == 0; }

} // namespace heallog
