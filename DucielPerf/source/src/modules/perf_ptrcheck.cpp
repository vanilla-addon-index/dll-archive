// Cheaper pointer checks in nampower.dll (1.2, setting np_ptrcheck).
// What they are and how they are answered: ptrcheck_core.h, docs/nampower-ptrcheck.md.
//
// nampower's import slot of VirtualQuery points here; only the call made by its
// IsReadableMemory is answered (by its return address), every other one goes to Windows.
// Only a known build of nampower (link time, image size, the function's bytes) is touched,
// and no other DLL's imports. np_ptrcheck=-1 in ducielperf.cfg leaves nampower alone.
//
// Frame counters (freeze reports, DucielPerf_GetFrameStats):
//   npPtrCheck  nampower's checks and their time, setting on or off (one per page checked)
//   npPtrFast   calls = those answered without VirtualQuery; no time
#include <windows.h>

#include "../core/core.h"
#include "../core/infolog.h"
#include "framestats.h"
#include "perf.h"
#include "ptrcheck_core.h"

namespace perf {

Switch g_sw_ptrcheck;

namespace {

typedef SIZE_T(WINAPI *VirtualQueryFn)(LPCVOID, PMEMORY_BASIC_INFORMATION, SIZE_T);
VirtualQueryFn o_virtualQuery;
ptrcheck::QueryWsFn g_query_ws;
uintptr_t g_ret;   // the return address of IsReadableMemory's call
uintptr_t *g_slot; // nampower's import slot
HMODULE g_module;
bool g_pending; // nampower not loaded yet at start-up: looked for again at the first frame
volatile LONG g_calls, g_fast;

SIZE_T WINAPI virtualQueryDetour(LPCVOID addr, PMEMORY_BASIC_INFORMATION out, SIZE_T len) {
    if ((uintptr_t)__builtin_return_address(0) != g_ret || len != sizeof *out) return o_virtualQuery(addr, out, len);
    const int64_t t = fstats::begin(fstats::NP_PTR_CHECK);
    const bool fast = g_sw_ptrcheck.on && ptrcheck::pageAnswer(g_query_ws, addr, out);
    const SIZE_T r = fast ? sizeof *out : o_virtualQuery(addr, out, len);
    fstats::end(fstats::NP_PTR_CHECK, t);
    InterlockedIncrement(&g_calls);
    if (fast) {
        InterlockedIncrement(&g_fast);
        fstats::add(fstats::NP_PTR_FAST, 1);
    }
    return r;
}

void redirect(HMODULE nampower) {
    const uint8_t *base = (const uint8_t *)nampower;
    const ptrcheck::Build *b = ptrcheck::identify(base);
    if (!b) {
        const IMAGE_NT_HEADERS32 *nt = ptrcheck::ntHeaders(base);
        LOG("perf: nampower pointer checks unchanged: nampower.dll is not a known build (link time 0x%08lX, image 0x%lX)",
            nt->FileHeader.TimeDateStamp, nt->OptionalHeader.SizeOfImage);
        return;
    }
    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    g_query_ws = (ptrcheck::QueryWsFn)(void *)GetProcAddress(k32, "K32QueryWorkingSetEx");
    const uintptr_t real = (uintptr_t)GetProcAddress(k32, "VirtualQuery");
    g_slot = (uintptr_t *)(base + b->iat);
    if (!g_query_ws || !real || *g_slot != real) {
        LOG("perf: nampower pointer checks unchanged: %s",
            g_query_ws ? "its VirtualQuery import is already redirected by another DLL" : "no QueryWorkingSetEx");
        return;
    }
    o_virtualQuery = (VirtualQueryFn)real;
    g_ret = (uintptr_t)base + b->ret;
    g_module = nampower;
    const uintptr_t ours = (uintptr_t)&virtualQueryDetour;
    patch_bytes((uintptr_t)g_slot, &ours, sizeof ours);
    g_sw_ptrcheck.installed = *g_slot == ours;
    LOG("perf: nampower %s pointer checks: %s", b->name,
        !g_sw_ptrcheck.installed ? "import not writable, unchanged" : g_sw_ptrcheck.on ? "on" : "counted, off (np_ptrcheck=0)");
}

} // namespace

bool installPtrCheck() {
    const int v = config_int("np_ptrcheck", 1);
    if (v < 0) {
        LOG("perf: nampower pointer checks left alone (np_ptrcheck=-1 in ducielperf.cfg)");
        return false;
    }
    g_sw_ptrcheck.on = v != 0;
    HMODULE m = GetModuleHandleA("nampower.dll");
    g_pending = !m; // listed after ducielperf.dll in dlls.txt, or not used
    if (m) redirect(m);
    return g_sw_ptrcheck.installed;
}

void ptrCheckOnSceneEnd() {
    if (!g_pending) return;
    g_pending = false;
    if (HMODULE m = GetModuleHandleA("nampower.dll")) redirect(m);
}

void ptrCheckRemove() {
    if (!g_sw_ptrcheck.installed || GetModuleHandleA("nampower.dll") != g_module) return;
    if (*g_slot != (uintptr_t)&virtualQueryDetour) return; // redirected again since: leave theirs
    patch_bytes((uintptr_t)g_slot, &o_virtualQuery, sizeof o_virtualQuery);
    g_sw_ptrcheck.installed = false;
}

void ptrCheckLog(const char *when) {
    const LONG calls = InterlockedExchange(&g_calls, 0), fast = InterlockedExchange(&g_fast, 0);
    if (!calls) return;
    LOG("perf: nampower pointer checks before %s: %ld, %ld without VirtualQuery (np_ptrcheck %s)", when, calls, fast,
        g_sw_ptrcheck.on ? "on" : "off");
    infolog::event("nampower pointer checks before %s: %ld, %ld without VirtualQuery (np_ptrcheck %s)", when, calls,
                   fast, g_sw_ptrcheck.on ? "on" : "off");
}

} // namespace perf
