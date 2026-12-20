// nampower's pointer checks (1.2, setting np_ptrcheck), tested on the host by
// tests/test_ptrcheck.cpp. Used by perf_ptrcheck.cpp. Why and proofs: docs/nampower-ptrcheck.md.
//
// nampower 5 replaces Region:GetName (0x7A1390) and checks the frame object and its vtable
// with IsReadableMemory, a loop over VirtualQuery. VirtualQuery also returns the size of the
// region, and the kernel finds it by walking every page of it: 0.5 us for one page, 23 us
// in a 4 MB heap segment, 355 us in 64 MB.
//
// pageAnswer asks about the page alone (QueryWorkingSetEx, about 0.5 us whatever the
// region). Nothing is remembered: each answer is the page's state at that moment, as
// VirtualQuery's is. It only ever answers "this page is in memory with a readable
// protection"; any other page (not touched yet, paged out, guard, no access, reserved,
// freed, a bad address) is left to VirtualQuery.
#pragma once

#include <windows.h>
#include <psapi.h>
#include <stdint.h>
#include <string.h>

namespace ptrcheck {

typedef BOOL(WINAPI *QueryWsFn)(HANDLE, PVOID, DWORD);

// One nampower build whose code was read. Offsets from its load address.
struct Build {
    const char *name;
    uint32_t link_time, image_size; // PE header
    uint32_t preferred;             // image base the bytes below were read at
    uint32_t fn;                    // IsReadableMemory
    uint32_t ret;                   // the return address of its VirtualQuery call
    uint32_t iat;                   // the import slot of KERNEL32!VirtualQuery
    uint32_t iat_operand;           // where fn holds the slot's address
};

constexpr Build k_builds[] = {
    {"5.0.2", 0x6B1E095B, 0x80000, 0x10000000, 0xAFD0, 0xB00C, 0x46018, 25},
};

// IsReadableMemory, whole, at the preferred base: what the answer below relies on (it reads
// State, Protect, BaseAddress and RegionSize, nothing else, and asks again past the region).
constexpr uint8_t k_fn[127] = {
    0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x1C, 0x53, 0x56, 0x8B, 0x75, 0x08, 0x57, 0x85, 0xF6, 0x74, 0x66,
    0x8B, 0x7D, 0x0C, 0x85, 0xFF, 0x74, 0x5F, 0x8B, 0x1D, 0x18, 0x60, 0x04, 0x10, 0x0F, 0x1F, 0x00,
    0x6A, 0x1C, 0x8D, 0x45, 0xE4, 0xC7, 0x45, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x57, 0xC0, 0x50,
    0x56, 0x0F, 0x11, 0x45, 0xE4, 0x66, 0x0F, 0xD6, 0x45, 0xF4, 0xFF, 0xD3, 0x85, 0xC0, 0x74, 0x36,
    0x81, 0x7D, 0xF4, 0x00, 0x10, 0x00, 0x00, 0x75, 0x2D, 0xF7, 0x45, 0xF8, 0x01, 0x01, 0x00, 0x00,
    0x75, 0x24, 0x8B, 0x4D, 0xE4, 0x8B, 0x45, 0xF0, 0x03, 0xC8, 0x3B, 0xCE, 0x76, 0x18, 0x2B, 0xCE,
    0x8B, 0xC7, 0x3B, 0xCF, 0x0F, 0x46, 0xC1, 0x03, 0xF0, 0x2B, 0xF8, 0x75, 0xB3, 0x5F, 0x5E, 0xB0,
    0x01, 0x5B, 0x8B, 0xE5, 0x5D, 0xC3, 0x5F, 0x5E, 0x32, 0xC0, 0x5B, 0x8B, 0xE5, 0x5D, 0xC3,
};

inline const IMAGE_NT_HEADERS32 *ntHeaders(const uint8_t *base) {
    return (const IMAGE_NT_HEADERS32 *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
}

// The known build loaded at base, or null: another version, or other code at that place.
inline const Build *identify(const uint8_t *base) {
    const IMAGE_NT_HEADERS32 *nt = ntHeaders(base);
    for (const Build &b : k_builds) {
        if (nt->FileHeader.TimeDateStamp != b.link_time || nt->OptionalHeader.SizeOfImage != b.image_size) continue;
        uint8_t want[sizeof k_fn];
        memcpy(want, k_fn, sizeof want);
        uint32_t slot = (uint32_t)(uintptr_t)base + b.iat; // relocated when not at its preferred base
        memcpy(want + b.iat_operand, &slot, 4);
        if (memcmp(base + b.fn, want, sizeof want) == 0) return &b;
    }
    return nullptr;
}

// True when the page of addr is in memory and readable: *out is then filled as VirtualQuery
// would for that one page (a region of one page, so a range over two pages asks twice).
// False: no answer, ask VirtualQuery.
inline bool pageAnswer(QueryWsFn query, const void *addr, MEMORY_BASIC_INFORMATION *out) {
    PSAPI_WORKING_SET_EX_INFORMATION ws;
    ws.VirtualAddress = (PVOID)addr;
    ws.VirtualAttributes.Flags = 0;
    if (!query(GetCurrentProcess(), &ws, sizeof ws)) return false;
    const uint32_t flags = (uint32_t)ws.VirtualAttributes.Flags;
    if (!(flags & 1) || (flags & 0x80000000u)) return false; // Valid; Bad
    const DWORD protect = (flags >> 4) & 0x7FF;              // Win32Protection: PAGE_*
    const DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                           PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (!(protect & readable) || (protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
    void *page = (void *)((uintptr_t)addr & ~(uintptr_t)0xFFF);
    out->BaseAddress = page;
    out->AllocationBase = page;
    out->AllocationProtect = protect;
    out->RegionSize = 0x1000;
    out->State = MEM_COMMIT;
    out->Protect = protect;
    out->Type = 0; // not known from the page alone; IsReadableMemory does not read it
    return true;
}

} // namespace ptrcheck
