// The guard of OctoWoW's deferred item queue (itemqueue_core.h, docs/item-queue.md): no pass
// through the queue without an object manager, and no entry kept from one world to the next.
#include <windows.h>

#include "../core/core.h"
#include "itemqueue_core.h"
#include "modules.h"
#include "prologue_core.h"

namespace itemqueue {
namespace {

Stats g_stats;
unsigned g_logged;

uint32_t rd32(uintptr_t at) { return *(volatile uint32_t *)at; }
void wr32(uintptr_t at, uint32_t v) { *(volatile uint32_t *)at = v; }

// The client's flush saves neither esi nor edi: its wrapper has a pushad / popad around the
// call. The compiler has to know.
uintptr_t g_flush_orig = ADDR_FLUSH;
void clientFlush() {
    uintptr_t fn = g_flush_orig;
    __asm__ volatile("call *%0" : "+a"(fn) : : "ecx", "edx", "esi", "edi", "memory", "cc");
}

void __cdecl flushDetour() {
    const uint32_t n = guardFlush(rd32, wr32, clientFlush, g_stats);
    if (n && g_logged++ < 20)
        LOG("itemqueue: %u item change(s) left in the game's queue without a world: dropped (the game would have "
            "crashed here, ERROR #132 at 0x004648AC)",
            n);
}

typedef void(__cdecl *ManagerFreeFn)();
ManagerFreeFn o_manager_free;
void __cdecl managerFreeDetour() {
    o_manager_free();
    const uint32_t n = worldLeft(rd32, wr32, g_stats);
    if (n && g_logged++ < 20) LOG("itemqueue: world left or changed with %u item change(s) not applied yet: dropped", n);
}

bool mapped(uintptr_t at, size_t n) {
    const uint8_t *b = (const uint8_t *)GetModuleHandleA(nullptr);
    const uintptr_t size = *(const uint32_t *)(b + *(const uint32_t *)(b + 0x3C) + 0x50); // SizeOfImage
    return at >= (uintptr_t)b && at + n <= (uintptr_t)b + size;
}

} // namespace

bool install() {
    const char *what;
    switch (check(mapped, read_code, &what)) {
    case ABSENT: LOG("itemqueue: this WoW.exe has no deferred item queue: nothing to guard"); return false;
    case DIFFERENT:
        LOG("itemqueue: %s is not the expected one: the guard of the game's item queue stays inactive", what);
        return false;
    case PRESENT: break;
    }
    // The manager's end first: its hook can fail, the flush's call is then left alone too.
    if (prologue::checkClient(ADDR_MANAGER_FREE, k_manager_free, sizeof k_manager_free) == prologue::CHANGED) {
        LOG("itemqueue: 0x467700 has unexpected bytes: the guard of the game's item queue stays inactive");
        return false;
    }
    if (!hook(ADDR_MANAGER_FREE, &managerFreeDetour, &o_manager_free, "Object manager end (itemqueue)")) return false;
    const callsite::Result r = callsite::set((uint8_t *)SITE_FLUSH, SITE_FLUSH, true, ADDR_FLUSH,
                                             (uintptr_t)&flushDetour, &g_flush_orig, write_code);
    LOG("itemqueue: guard of the game's deferred item queue on (%s)", callsite::resultText(r));
    return r == callsite::OK || r == callsite::CHAINED;
}

void remove() {
    uintptr_t orig = g_flush_orig;
    callsite::set((uint8_t *)SITE_FLUSH, SITE_FLUSH, false, ADDR_FLUSH, (uintptr_t)&flushDetour, &orig, write_code);
}

} // namespace itemqueue
