// Particle vertex builder replacement (particlefill_core.h, docs/m2-draw.md): the client's
// 0x7B3A10 and its per-particle 0x7B2A50 ported to SSE2, same bytes out, as a
// shadow call target (docs/shadowcall.md):
//
//   shadow_particlefill=0  off (default): no hook, the client's code
//   shadow_particlefill=1  the port runs instead of the client's function
//   shadow_particlefill=2  check: the client's function runs; every Nth call
//                          (diffcheck_every) both run and the vertex buffer,
//                          the vertex context, the emitter's quad count and
//                          the heap count are compared byte for byte
//
// Live: /run DucielPerf_DiffCheck("particlefill", "on" | "check" | "off").
// Main thread only (the M2 draw pass), like the client's function.
#include <windows.h>

#include <stdio.h>
#include <string.h>

#include "../core/core.h"
#include "../core/shadowcall.h"
#include "particlefill.h"
#include "particlefill_core.h"

namespace particlefill {

namespace {

shadow::Target<pfill::FillFn> g_t;
bool g_installed;
pfill::Scratch g_scratch;
pfill::Stats g_stats;

void __fastcall replacement(uint8_t *e, uint32_t, pfill::VertCtx *ctx) {
    pfill::fill(e, ctx, g_t.orig, g_scratch, g_stats);
}

const shadow::Field k_ctx[] = {shadow::u32("ptr", 0, 4), shadow::i32("stride", 0x10, 4), shadow::u32("count", 0x20)};
const shadow::Field k_u32[] = {shadow::u32("v", 0)};

// What the call writes: the vertices it can write (the caller locked
// vpp * pops of them), the context, e+0x1C, the heap count. The normal pointer
// may be a dummy with stride 0 (0xCF5860): then a region of its own.
void declare(shadow::Regions &r, uint8_t *e, uint32_t, pfill::VertCtx *ctx) {
    static const uint32_t k_size[4] = {12, 12, 4, 8};
    const uint32_t verts = pfill::rd<uint32_t>(pfill::G_POPS) * pfill::eu(e, 0x9C);
    uintptr_t lo = ~(uintptr_t)0, hi = 0;
    for (int i = 0; i < 4; i++) {
        if (!ctx->stride[i] || ctx->stride[i] < 0) continue;
        const uintptr_t p = (uintptr_t)ctx->ptr[i];
        const uintptr_t end = p + (verts ? (verts - 1) * (uint32_t)ctx->stride[i] : 0) + k_size[i];
        if (p < lo) lo = p;
        if (end > hi) hi = end;
    }
    if (verts && hi > lo) r.add("vertices", (void *)lo, (uint32_t)(hi - lo));
    for (int i = 0; i < 4; i++)
        if (!ctx->stride[i]) r.add(i == 1 ? "normal (stride 0)" : "component (stride 0)", ctx->ptr[i], k_size[i]);
    r.add("ctx", ctx, sizeof *ctx, k_ctx);
    r.add("e+0x1C", e + 0x1C, 4, k_u32);
    r.add("heap count", (void *)pfill::G_HEAPCOUNT, 4, k_u32);
}

void __fastcall detour(uint8_t *e, uint32_t edx, pfill::VertCtx *ctx) {
    shadow::call<&declare>(g_t, e, edx, ctx);
}

// Which mirrored bytes differ in memory from WoW.exe on disk (who patched what).
void logDiffs() {
    char path[MAX_PATH];
    if (!GetModuleFileNameA(nullptr, path, sizeof path)) return;
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    const uint8_t *img = (const uint8_t *)GetModuleHandleA(nullptr);
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(img + ((const IMAGE_DOS_HEADER *)img)->e_lfanew);
    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    int logged = 0;
    pfill::Range all[sizeof pfill::k_ranges / sizeof pfill::k_ranges[0] + 2];
    int nall = 0;
    for (const pfill::Range &r : pfill::k_ranges) all[nall++] = r;
    all[nall++] = pfill::k_xform[0], all[nall++] = pfill::k_xform[1];
    for (int ri = 0; ri < nall; ri++) {
        const pfill::Range &r = all[ri];
        const uint32_t rva = r.addr - 0x400000;
        for (int s = 0; s < nt->FileHeader.NumberOfSections; s++) {
            if (rva < sec[s].VirtualAddress || rva + r.size > sec[s].VirtualAddress + sec[s].SizeOfRawData) continue;
            uint8_t buf[0x1000];
            DWORD got = 0;
            SetFilePointer(f, (LONG)(sec[s].PointerToRawData + rva - sec[s].VirtualAddress), nullptr, FILE_BEGIN);
            if (r.size > sizeof buf || !ReadFile(f, buf, r.size, &got, nullptr) || got != r.size) break;
            const uint8_t *mem = (const uint8_t *)(uintptr_t)r.addr;
            for (uint32_t i = 0; i < r.size && logged < 24; i++)
                if (mem[i] != buf[i]) {
                    uint32_t j = i;
                    while (j < r.size && j < i + 16 && mem[j] != buf[j]) j++;
                    char line[160];
                    int n = snprintf(line, sizeof line, "0x%06X (%u bytes):", r.addr + i, j - i);
                    for (uint32_t k = i; k < j && n < 150; k++) n += snprintf(line + n, sizeof line - n, " %02X>%02X", buf[k], mem[k]);
                    LOG("shadow: particlefill: file>memory at %s", line);
                    logged++;
                    i = j;
                }
            break;
        }
    }
    CloseHandle(f);
    if (!logged) LOG("shadow: particlefill: memory equals WoW.exe on disk (the file is another build)");
}

} // namespace

void install() {
    g_t.name = "particlefill";
    g_t.repl = &replacement;
    const uint32_t fp = pfill::fingerprint();
    if (fp != pfill::k_fingerprint) {
        LOG("shadow: particlefill: the client's particle code differs (fingerprint %08X, expected %08X: another "
            "DLL or another client build), not a target",
            fp, pfill::k_fingerprint);
        logDiffs();
        return;
    }
    switch (pfill::xformState()) {
    case pfill::XFORM_CLIENT: break;
    case pfill::XFORM_HOOKED:
        pfill::g_callXform = true;
        LOG("shadow: particlefill: 0x7BCA80 / 0x7BCB40 are replaced by another DLL (jmp at the entry): the port "
            "calls them as the client does");
        break;
    default:
        LOG("shadow: particlefill: 0x7BCA80 / 0x7BCB40 have unexpected bytes, not a target");
        logDiffs();
        return;
    }
    g_installed = shadow::add(g_t, "particlefill", pfill::ADDR_FILL, (void *)&detour, (void **)&g_t.orig);
}

int mode() { return g_installed ? g_t.mode : 0; }

bool setMode(int m) {
    if (!g_installed || m < 0 || m > 2) return false;
    return shadow::setMode(g_t, (shadow::Mode)m);
}

// For the logs: how often the port ran, fell back to the client, used the heap.
void logStats(const char *why) {
    if (!g_stats.calls) return;
    LOG("particlefill (%s): %u emitters, %u particles, %u client fallbacks, %u heap orders (equal depths / NaN)",
        why, g_stats.calls, g_stats.particles, g_stats.fallback, g_stats.heapRuns);
}

} // namespace particlefill
