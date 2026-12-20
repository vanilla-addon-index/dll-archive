// Site timer: asm thunks and shadow stack (see sitetimer.h).
#include "sitetimer.h"

#include <windows.h>
#include "../core/timing.h"
#include "../core/dptracy.h"
#include "callsite_core.h"

namespace {

struct Entry {
    uint32_t ret;  // the client's return address
    int32_t slot;
    int64_t t0;
};

uintptr_t g_target[sitetimer::SLOTS];
Entry g_stack[sitetimer::DEPTH];
volatile int g_depth;
volatile uint32_t g_tid;
volatile bool g_on;
sitetimer::DoneFn g_done;
// 1.2: cycle guard (sitetimer.h, setSite).
const uint8_t *g_code[sitetimer::SLOTS];
uintptr_t g_site[sitetimer::SLOTS];
uintptr_t g_client[sitetimer::SLOTS];
uintptr_t g_cut_from[sitetimer::SLOTS];
volatile uint32_t g_cuts;

// The slot's target is another DLL's redirect and the site now calls that
// redirect instead of our thunk: the DLL took the call back after we chained
// through it, and its "next" is our thunk. Call the client's function instead.
inline uint32_t cutCycle(uint32_t slot, uint32_t t) {
    const uint8_t *code = g_code[slot];
    if (!code || t == g_client[slot] || code[0] != 0xE8 || callsite::callTarget(code, g_site[slot]) != t) return t;
    g_cut_from[slot] = t;
    g_target[slot] = g_client[slot];
    g_cuts = g_cuts + 1;
    return (uint32_t)g_client[slot];
}

} // namespace

extern "C" {
void dp_st_exit();
extern const uint32_t dp_st_thunks[sitetimer::SLOTS];

// From the thunk: [ret_slot] is the return address the callee will use.
// Returns the address the thunk jumps to.
uint32_t __cdecl dp_st_enter(uint32_t slot, uint32_t *ret_slot) {
    uint32_t t = slot < (uint32_t)sitetimer::SLOTS ? cutCycle(slot, (uint32_t)g_target[slot]) : 0;
    if (!g_on || !t || g_depth >= sitetimer::DEPTH || timing::threadId() != g_tid) return t;
    Entry &e = g_stack[g_depth];
    e.ret = *ret_slot;
    e.slot = (int32_t)slot;
    e.t0 = timing::now();
    g_depth = g_depth + 1;
    *ret_slot = (uint32_t)(uintptr_t)&dp_st_exit;
    if (dptracy::on()) dptracy::zoneBegin((int)slot); // Tracy build with tracy=1 only
    return t;
}

// From the exit stub: the client's return address. Integer code only (the
// callee's x87 result, if any, is still in st0).
uint32_t __cdecl dp_st_leave() {
    const int64_t t1 = timing::now();
    if (dptracy::on()) dptracy::zoneEnd();
    int d = g_depth - 1;
    g_depth = d;
    const Entry &e = g_stack[d];
    if (g_done) g_done(e.slot, t1 - e.t0);
    return e.ret;
}
}

// Thunk N: push N; jmp common. common: save EAX/ECX/EDX, call enter(N, &ret),
// put the target where N was, restore, `ret` into the target (the stack is
// then exactly what the client's call left). Exit: the same around leave().
// Thunk g_k is slot g*8+k: the assembler computes the number. (0.9.16 pasted
// the digits, "1"##"0" = 10, so slots 8..39 pushed 10-17, 20-27, 30-37: their
// enter() read another slot's target or 0 and the call jumped to address 0.)
#define DP_ST_THUNK(g, k) "_dp_st_thunk" #g "_" #k ":\n push " #g "*8+" #k "\n jmp _dp_st_common\n"
#define DP_ST_THUNK8(g) DP_ST_THUNK(g, 0) DP_ST_THUNK(g, 1) DP_ST_THUNK(g, 2) DP_ST_THUNK(g, 3) \
    DP_ST_THUNK(g, 4) DP_ST_THUNK(g, 5) DP_ST_THUNK(g, 6) DP_ST_THUNK(g, 7)
#define DP_ST_PTR(g, k) " .long _dp_st_thunk" #g "_" #k "\n"
#define DP_ST_PTR8(g) DP_ST_PTR(g, 0) DP_ST_PTR(g, 1) DP_ST_PTR(g, 2) DP_ST_PTR(g, 3) \
    DP_ST_PTR(g, 4) DP_ST_PTR(g, 5) DP_ST_PTR(g, 6) DP_ST_PTR(g, 7)

__asm__(".intel_syntax noprefix\n"
        ".text\n"
        ".p2align 4\n"
        "_dp_st_common:\n"
        " push eax\n"
        " push ecx\n"
        " push edx\n"            // [esp+12] = slot, [esp+16] = return address
        " lea eax, [esp+16]\n"
        " push eax\n"
        " push dword ptr [esp+16]\n"
        " call _dp_st_enter\n"
        " add esp, 8\n"
        " mov [esp+12], eax\n"
        " pop edx\n"
        " pop ecx\n"
        " pop eax\n"
        " ret\n"
        ".globl _dp_st_exit\n"
        ".p2align 4\n"
        "_dp_st_exit:\n"
        " push eax\n"            // room for the return address
        " push eax\n"
        " push ecx\n"
        " push edx\n"
        " call _dp_st_leave\n"
        " mov [esp+12], eax\n"
        " pop edx\n"
        " pop ecx\n"
        " pop eax\n"
        " ret\n"
        DP_ST_THUNK8(0) DP_ST_THUNK8(1) DP_ST_THUNK8(2) DP_ST_THUNK8(3) DP_ST_THUNK8(4) DP_ST_THUNK8(5) DP_ST_THUNK8(6) DP_ST_THUNK8(7) DP_ST_THUNK8(8) DP_ST_THUNK8(9) DP_ST_THUNK8(10) DP_ST_THUNK8(11) DP_ST_THUNK8(12) DP_ST_THUNK8(13) DP_ST_THUNK8(14) DP_ST_THUNK8(15) DP_ST_THUNK8(16) DP_ST_THUNK8(17) DP_ST_THUNK8(18) DP_ST_THUNK8(19) DP_ST_THUNK8(20) DP_ST_THUNK8(21) DP_ST_THUNK8(22) DP_ST_THUNK8(23) DP_ST_THUNK8(24) DP_ST_THUNK8(25) DP_ST_THUNK8(26) DP_ST_THUNK8(27)
        ".section .rdata,\"dr\"\n"
        ".globl _dp_st_thunks\n"
        ".p2align 2\n"
        "_dp_st_thunks:\n"
        DP_ST_PTR8(0) DP_ST_PTR8(1) DP_ST_PTR8(2) DP_ST_PTR8(3) DP_ST_PTR8(4) DP_ST_PTR8(5) DP_ST_PTR8(6) DP_ST_PTR8(7) DP_ST_PTR8(8) DP_ST_PTR8(9) DP_ST_PTR8(10) DP_ST_PTR8(11) DP_ST_PTR8(12) DP_ST_PTR8(13) DP_ST_PTR8(14) DP_ST_PTR8(15) DP_ST_PTR8(16) DP_ST_PTR8(17) DP_ST_PTR8(18) DP_ST_PTR8(19) DP_ST_PTR8(20) DP_ST_PTR8(21) DP_ST_PTR8(22) DP_ST_PTR8(23) DP_ST_PTR8(24) DP_ST_PTR8(25) DP_ST_PTR8(26) DP_ST_PTR8(27)
        ".text\n"
        ".att_syntax prefix\n");

static_assert(sitetimer::SLOTS == 224, "the asm above defines 224 thunks (0.9.66; 160 in 0.9.66, 96 in 0.9.65, 80 in 0.9.19, 64 in 0.9.18, 40 before)");

namespace sitetimer {

uintptr_t thunk(int slot) { return slot >= 0 && slot < SLOTS ? (uintptr_t)dp_st_thunks[slot] : 0; }
void setTarget(int slot, uintptr_t t) {
    if (slot >= 0 && slot < SLOTS) g_target[slot] = t;
    dptracy::siteTarget(slot, t);
}
void setName(int slot, const char *name) { dptracy::siteName(slot, name); }
uintptr_t target(int slot) { return slot >= 0 && slot < SLOTS ? g_target[slot] : 0; }
void setThread(uint32_t tid) { g_tid = tid; }
void setTiming(bool on) { g_on = on; }
void setDone(DoneFn f) { g_done = f; }
int depth() { return g_depth; }
void setSite(int slot, const uint8_t *code, uintptr_t site, uintptr_t client) {
    if (slot < 0 || slot >= SLOTS) return;
    g_site[slot] = site;
    g_client[slot] = client;
    g_code[slot] = code; // last: the thunk reads it first
}
bool cut(int slot) { return slot >= 0 && slot < SLOTS && g_cut_from[slot]; }
uintptr_t cutFrom(int slot) { return slot >= 0 && slot < SLOTS ? g_cut_from[slot] : 0; }
uint32_t cuts() { return g_cuts; }

} // namespace sitetimer
