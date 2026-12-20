// The deferred item queue of OctoWoW's WoW.exe (the one of 18 Dec 2026), and the crash it has
// when the world is left with an entry still in it. docs/item-queue.md.
//
// That WoW.exe has a section of its own code at 0xD08000. A change of a visible item (the
// equipment others see) no longer rebuilds the player's look in the field's callback:
//
//   0xD08000 enqueue  called at 0x5E283D instead of 0x5DEE30 (the rebuild): keeps the player's
//                     GUID, the field and its 12 old dwords, 0x40 bytes an entry at 0xD09000,
//                     1024 at most (then it rebuilds at once, as before)
//   0xD08100 wrapper  called at 0x42101D instead of 0x4245B0, once per main loop turn: that
//                     function, then the flush
//   0xD08115 flush    each entry: the player's object by GUID (0x468460), and the rebuild when
//                     the item is still another one than the old one
//
// 0x468460 reads the object manager [0xB41414] without checking it. Leaving the world destroys
// the manager (0x467700) and leaves the queue as it is: an entry queued since the last flush is
// then looked up without a manager: ERROR #132 at 0x4648AC, reading 0x24 (19 Dec 2026).
//
// The guard: no flush without an object manager (the queue is emptied), and the queue emptied
// when a manager is destroyed, so that no entry of a world is applied in the next one.
//
// Pure logic on readers and writers given by the caller (tests/test_itemqueue.cpp).
#pragma once

#include <stdint.h>
#include <string.h>

#include "callsite_core.h"

namespace itemqueue {

constexpr uintptr_t ADDR_ENQUEUE = 0xD08000, ADDR_WRAPPER = 0xD08100, ADDR_FLUSH = 0xD08115;
constexpr uintptr_t SITE_POLL = 0x42101D;        // the main loop's call: 0x4245B0, or the wrapper
constexpr uintptr_t ADDR_POLL = 0x4245B0;
constexpr uintptr_t SITE_FLUSH = 0xD0810C;       // the wrapper's call of the flush (pushad/popad around it)
constexpr uintptr_t ADDR_COUNT = 0xD08800;       // entries in the queue
constexpr uintptr_t ADDR_FLUSHING = 0xD08804;    // 1 during a flush: the changes it makes are not queued
constexpr uintptr_t ADDR_MANAGER = 0xB41414;     // the object manager, 0 outside the world
constexpr uintptr_t ADDR_MANAGER_FREE = 0x467700; // destroys it: the world is left or changed
constexpr uintptr_t ADDR_END = 0xD19000;         // end of the entries

constexpr uint8_t k_enqueue[141] = {
    0x83, 0x3D, 0x04, 0x88, 0xD0, 0x00, 0x00, 0x75, 0x7D, 0x8B, 0x44, 0x24, 0x08, 0x85, 0xC0, 0x74,
    0x75, 0x8B, 0x41, 0x08, 0x85, 0xC0, 0x74, 0x6E, 0x53, 0x56, 0x57, 0x8B, 0x18, 0x8B, 0x50, 0x04,
    0x8B, 0x44, 0x24, 0x10, 0xBE, 0x00, 0x90, 0xD0, 0x00, 0x8B, 0x3D, 0x00, 0x88, 0xD0, 0x00, 0x85,
    0xFF, 0x74, 0x14, 0x39, 0x1E, 0x75, 0x0A, 0x39, 0x56, 0x04, 0x75, 0x05, 0x39, 0x46, 0x08, 0x74,
    0x30, 0x83, 0xC6, 0x40, 0x4F, 0xEB, 0xE8, 0x81, 0x3D, 0x00, 0x88, 0xD0, 0x00, 0x00, 0x04, 0x00,
    0x00, 0x73, 0x2A, 0xFF, 0x05, 0x00, 0x88, 0xD0, 0x00, 0x89, 0x1E, 0x89, 0x56, 0x04, 0x89, 0x46,
    0x08, 0x51, 0x8D, 0x7E, 0x10, 0x8B, 0x74, 0x24, 0x18, 0xB9, 0x0C, 0x00, 0x00, 0x00, 0xF3, 0xA5,
    0x59, 0xFF, 0x05, 0x08, 0x88, 0xD0, 0x00, 0x5F, 0x5E, 0x5B, 0xC2, 0x08, 0x00, 0xFF, 0x05, 0x14,
    0x88, 0xD0, 0x00, 0x5F, 0x5E, 0x5B, 0xB8, 0x30, 0xEE, 0x5D, 0x00, 0xFF, 0xE0,
};
constexpr uint8_t k_wrapper[21] = {
    0xFF, 0x74, 0x24, 0x04, 0xB8, 0xB0, 0x45, 0x42, 0x00, 0xFF, 0xD0, 0x60, 0xE8, 0x04, 0x00, 0x00,
    0x00, 0x61, 0xC2, 0x04, 0x00,
};
constexpr uint8_t k_flush[146] = {
    0x8B, 0x0D, 0x00, 0x88, 0xD0, 0x00, 0x85, 0xC9, 0x0F, 0x84, 0x83, 0x00, 0x00, 0x00, 0xC7, 0x05,
    0x04, 0x88, 0xD0, 0x00, 0x01, 0x00, 0x00, 0x00, 0xBE, 0x00, 0x90, 0xD0, 0x00, 0x51, 0x68, 0x42,
    0x0D, 0x00, 0x00, 0xFF, 0x76, 0x04, 0xFF, 0x36, 0xBA, 0x8C, 0x01, 0x86, 0x00, 0xB9, 0x10, 0x00,
    0x00, 0x00, 0xB8, 0x60, 0x84, 0x46, 0x00, 0xFF, 0xD0, 0x85, 0xC0, 0x74, 0x39, 0x8B, 0xB8, 0x68,
    0x0E, 0x00, 0x00, 0x85, 0xFF, 0x74, 0x2F, 0x03, 0x7E, 0x08, 0x56, 0x8D, 0x76, 0x10, 0xB9, 0x0C,
    0x00, 0x00, 0x00, 0xF3, 0xA7, 0x5E, 0x74, 0x18, 0x8D, 0x56, 0x10, 0x52, 0xFF, 0x76, 0x08, 0x89,
    0xC1, 0xB8, 0x30, 0xEE, 0x5D, 0x00, 0xFF, 0xD0, 0xFF, 0x05, 0x10, 0x88, 0xD0, 0x00, 0xEB, 0x06,
    0xFF, 0x05, 0x0C, 0x88, 0xD0, 0x00, 0x59, 0x83, 0xC6, 0x40, 0x49, 0x75, 0xA0, 0xC7, 0x05, 0x00,
    0x88, 0xD0, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC7, 0x05, 0x04, 0x88, 0xD0, 0x00, 0x00, 0x00, 0x00,
    0x00, 0xC3,
};
// 0x467700's start: mov eax,[manager]; push esi; push edi; xor edi,edi; cmp eax,edi; jz; call.
constexpr uint8_t k_manager_free[17] = {0xA1, 0x14, 0x14, 0xB4, 0x00, 0x56, 0x57, 0x33, 0xFF,
                                        0x3B, 0xC7, 0x0F, 0x84, 0xDF, 0x00, 0x00, 0x00};

enum State {
    PRESENT,   // the code above, byte for byte: the guard can be installed
    ABSENT,    // the client's own call of 0x4245B0: no queue in this WoW.exe, nothing to guard
    DIFFERENT, // a wrapper or a queue that is not the one above: left alone
};

// mapped(at, n): the range can be read; read(at, buf, n). *what: the part that differs.
template <typename Mapped, typename Read> State check(Mapped mapped, Read read, const char **what) {
    *what = "";
    uint8_t site[5];
    read(SITE_POLL, site, sizeof site);
    const callsite::State s = callsite::check(site, SITE_POLL, ADDR_POLL, ADDR_WRAPPER);
    if (s == callsite::ORIGINAL) return ABSENT;
    if (s != callsite::OURS) return *what = "the main loop's call at 0x42101D", DIFFERENT;
    if (!mapped(ADDR_ENQUEUE, ADDR_END - ADDR_ENQUEUE)) return *what = "the size of its section", DIFFERENT;
    const struct {
        uintptr_t at;
        const uint8_t *bytes;
        size_t n;
        const char *name;
    } parts[] = {
        {ADDR_ENQUEUE, k_enqueue, sizeof k_enqueue, "the code at 0xD08000"},
        {ADDR_WRAPPER, k_wrapper, sizeof k_wrapper, "the code at 0xD08100"},
        {ADDR_FLUSH, k_flush, sizeof k_flush, "the code at 0xD08115"},
    };
    uint8_t buf[sizeof k_flush];
    for (const auto &p : parts) {
        read(p.at, buf, p.n);
        if (memcmp(buf, p.bytes, p.n) != 0) return *what = p.name, DIFFERENT;
    }
    return PRESENT;
}

struct Stats {
    uint32_t flush_dropped;  // entries dropped by a flush without an object manager (the crash)
    uint32_t leave_dropped;  // entries dropped with the world they came from
};

// Instead of the flush: rd(at) / wr(at, v) on the client's dwords, flush() = the client's.
// Returns the number of entries dropped.
template <typename Rd, typename Wr, typename Flush> uint32_t guardFlush(Rd rd, Wr wr, Flush flush, Stats &st) {
    if (rd(ADDR_MANAGER) != 0) {
        flush();
        return 0;
    }
    const uint32_t n = rd(ADDR_COUNT);
    if (n == 0) return 0;
    wr(ADDR_COUNT, 0);
    wr(ADDR_FLUSHING, 0);
    st.flush_dropped += n;
    return n;
}

// After the object manager was destroyed. A flush that is running (a rebuild never leaves the
// world, but nothing here relies on it) keeps its own count and clears both when it ends.
template <typename Rd, typename Wr> uint32_t worldLeft(Rd rd, Wr wr, Stats &st) {
    const uint32_t n = rd(ADDR_COUNT);
    if (n == 0 || rd(ADDR_FLUSHING) != 0) return 0;
    wr(ADDR_COUNT, 0);
    st.leave_dropped += n;
    return n;
}

} // namespace itemqueue
