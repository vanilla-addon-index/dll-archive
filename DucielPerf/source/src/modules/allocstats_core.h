// Memory allocation in freezes (allocstats, 1.0.1): logic shared by allocstats.cpp
// (in game) and tests/test_allocstats.cpp. No Windows calls, no allocation.
//
// One record per allocation made on the main thread through a watched path:
//   vcommit   NtAllocateVirtualMemory with MEM_COMMIT (VirtualAlloc, heap growth...)
//   vreserve  NtAllocateVirtualMemory, address space only (no MEM_COMMIT)
//   vfree     NtFreeVirtualMemory (decommit or release)
//   heap      RtlAllocateHeap / RtlReAllocateHeap (HeapAlloc, malloc, new...)
//   smem      the client's allocator: SMemAlloc 0x6462E0 / SMemReAlloc 0x646320
// keyed by (path, flags, site, via):
//   site  the first return address outside Windows and the C runtimes (the code that
//         asked: WoW.exe or a DLL), found by walking the frame-pointer chain
//   via   for a record made inside SMemAlloc: the caller of SMemAlloc (so a commit by
//         an allocator that replaced Storm's still names who asked for the memory)
//   flags under SMemAlloc / under the heap (a commit made to grow a heap...)
// The paths nest (smem > heap > vcommit): their times are inclusive, never add them.
#pragma once

#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

namespace allocstats {

enum Path : uint8_t { P_VCOMMIT, P_VRESERVE, P_VFREE, P_HEAP, P_SMEM, P_COUNT };
const char *const k_path_names[P_COUNT] = {"vcommit", "vreserve", "vfree", "heap", "smem"};
enum : uint8_t { F_UNDER_SMEM = 1, F_UNDER_HEAP = 2 };

struct Entry {
    uint32_t site, via;
    uint8_t path, flags, used, pad;
    uint32_t calls;
    uint64_t bytes;
    int64_t ticks;
};

struct Totals {
    uint64_t calls, bytes;
    int64_t ticks;
};

// Open addressing, linear probing. Records that find no slot still count in the totals
// (and in `dropped`). clear() touches only the used slots.
template <int CAP> struct Table {
    static_assert((CAP & (CAP - 1)) == 0, "power of two");
    Entry e[CAP];
    uint16_t used_idx[CAP];
    uint32_t nused;
    uint32_t dropped;
    Totals tot[P_COUNT];

    static uint32_t hash(uint8_t path, uint8_t flags, uint32_t site, uint32_t via) {
        uint32_t h = site * 0x9E3779B1u ^ via * 0x85EBCA77u ^ ((uint32_t)path << 3 | flags) * 0xC2B2AE3Du;
        return h ^ (h >> 15);
    }
    void add(uint8_t path, uint8_t flags, uint32_t site, uint32_t via, uint64_t calls, uint64_t bytes,
             int64_t ticks) {
        if (path >= P_COUNT) return;
        Totals &t = tot[path];
        t.calls += calls;
        t.bytes += bytes;
        t.ticks += ticks;
        uint32_t i = hash(path, flags, site, via) & (CAP - 1);
        for (int probe = 0; probe < 32; probe++, i = (i + 1) & (CAP - 1)) {
            Entry &x = e[i];
            if (!x.used) {
                x.used = 1;
                x.site = site;
                x.via = via;
                x.path = path;
                x.flags = flags;
                x.calls = (uint32_t)calls;
                x.bytes = bytes;
                x.ticks = ticks;
                used_idx[nused++] = (uint16_t)i;
                return;
            }
            if (x.site == site && x.via == via && x.path == path && x.flags == flags) {
                x.calls += (uint32_t)calls;
                x.bytes += bytes;
                x.ticks += ticks;
                return;
            }
        }
        dropped++;
    }
    void clear() {
        for (uint32_t k = 0; k < nused; k++) e[used_idx[k]].used = 0;
        nused = 0;
        dropped = 0;
        memset(tot, 0, sizeof tot);
    }
    bool empty() const {
        for (int p = 0; p < P_COUNT; p++)
            if (tot[p].calls) return false;
        return true;
    }
    // Adds every record of `o` (merging a freeze into the session).
    template <int C2> void merge(const Table<C2> &o) {
        for (uint32_t k = 0; k < o.nused; k++) {
            const Entry &x = o.e[o.used_idx[k]];
            add(x.path, x.flags, x.site, x.via, x.calls, x.bytes, x.ticks);
        }
        // the totals of `o` were already added record by record; its dropped records were not
        for (int p = 0; p < P_COUNT; p++) {
            Totals in_entries = {0, 0, 0};
            for (uint32_t k = 0; k < o.nused; k++) {
                const Entry &x = o.e[o.used_idx[k]];
                if (x.path != p) continue;
                in_entries.calls += x.calls;
                in_entries.bytes += x.bytes;
                in_entries.ticks += x.ticks;
            }
            tot[p].calls += o.tot[p].calls - in_entries.calls;
            tot[p].bytes += o.tot[p].bytes - in_entries.bytes;
            tot[p].ticks += o.tot[p].ticks - in_entries.ticks;
        }
        dropped += o.dropped;
    }
};

// --- Caller of an allocation ---------------------------------------------------------------
// From a detour placed on the allocation function's entry: `ret` is the detour's return
// address, `fp` the caller's frame pointer (the EBP value the detour saved). Windows' own
// x86 DLLs keep frame pointers, so walking the EBP chain through them is reliable; the
// first return address outside them is the code that asked (whatever its own frames look
// like, its return address is the one saved by the last system frame). `lo`/`hi`: the
// thread's stack bounds. `rd(addr)` reads a stack word, `isSys(a)` tells whether `a` is in
// a Windows or C runtime module. Returns 0 when the chain breaks before that.
template <class Rd, class IsSys>
uint32_t callerOf(uint32_t ret, uint32_t fp, uint32_t lo, uint32_t hi, Rd rd, IsSys isSys, int max_frames = 24) {
    for (int i = 0; i < max_frames; i++) {
        if (!ret) return 0;
        if (!isSys(ret)) return ret;
        if (fp < lo || fp > hi - 8 || (fp & 3)) return 0;
        uint32_t next = rd(fp), r = rd(fp + 4);
        if (next <= fp) return 0; // the chain only goes up the stack
        ret = r;
        fp = next;
    }
    return 0;
}

// --- Report ---------------------------------------------------------------------------------
// Callbacks of the report: the module name of an address ("WoW.exe", "WoW.exe (Lua)",
// "nampower.dll"; "?" when in no module) and an address as text (module+offset).
typedef void (*ModuleNameFn)(char *out, size_t n, uint32_t a);
typedef void (*FormatAddrFn)(char *out, size_t n, uint32_t a);

struct Text {
    char *buf;
    size_t len, cap;
};
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
inline void put(Text &t, const char *fmt, ...) {
    if (t.len + 1 >= t.cap) return;
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(t.buf + t.len, t.cap - t.len, fmt, ap);
    va_end(ap);
    if (w > 0) t.len += (size_t)w < t.cap - t.len ? (size_t)w : t.cap - t.len - 1;
}

constexpr int MAX_MODS = 48;
struct ModRow {
    char name[48];
    Totals t[P_COUNT];
    int64_t key_ticks; // sort key: its largest time in one path (the paths nest)
};

// Per-module rows (WoW.exe split into its Lua part and the rest). Sorted by time.
template <int CAP> int byModule(const Table<CAP> &tb, ModuleNameFn name, ModRow *rows, int max) {
    int n = 0;
    for (uint32_t k = 0; k < tb.nused; k++) {
        const Entry &x = tb.e[tb.used_idx[k]];
        char nm[48];
        if (x.site) name(nm, sizeof nm, x.site);
        else strcpy(nm, "(caller not found)");
        int r = 0;
        for (; r < n; r++)
            if (strcmp(rows[r].name, nm) == 0) break;
        if (r == n) {
            if (n == max) r = max - 1; // the last row collects the rest
            else {
                memset(&rows[n], 0, sizeof rows[n]);
                strcpy(rows[n].name, nm);
                n++;
            }
        }
        Totals &t = rows[r].t[x.path];
        t.calls += x.calls;
        t.bytes += x.bytes;
        t.ticks += x.ticks;
    }
    for (int r = 0; r < n; r++)
        for (int p = 0; p < P_COUNT; p++)
            if (rows[r].t[p].ticks > rows[r].key_ticks) rows[r].key_ticks = rows[r].t[p].ticks;
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && rows[j].key_ticks > rows[j - 1].key_ticks; j--) {
            ModRow t = rows[j];
            rows[j] = rows[j - 1];
            rows[j - 1] = t;
        }
    return n;
}

inline double toMs(int64_t ticks, int64_t freq) { return freq > 0 ? (double)ticks * 1000.0 / (double)freq : 0; }

inline void putTotals(Text &o, const Totals *t, int64_t freq) {
    bool first = true;
    for (int p = 0; p < P_COUNT; p++) {
        if (!t[p].calls) continue;
        put(o, "%s%s %llu/%.0f KB/%.1f ms", first ? "" : ", ", k_path_names[p], (unsigned long long)t[p].calls,
            (double)t[p].bytes / 1024.0, toMs(t[p].ticks, freq));
        first = false;
    }
    if (first) put(o, "none");
}

// The report section. Every line starts with "alloc" so tools/allocstats.py finds them:
//   alloc total: <path> <calls>/<KB> KB/<ms> ms, ...
//   alloc module <name>: <path> <calls>/<KB> KB/<ms> ms, ...
//   alloc site <path>[+flags] <site>[ via <via>]: <calls>/<KB> KB/<ms> ms
template <int CAP>
void formatSection(Text &o, const char *title, const Table<CAP> &tb, int64_t freq, ModuleNameFn name,
                   FormatAddrFn fmt, int max_mods, int max_sites) {
    put(o, "%s\n", title);
    put(o, "alloc total: ");
    putTotals(o, tb.tot, freq);
    if (tb.dropped) put(o, " (%u records without a slot: in the totals only)", tb.dropped);
    put(o, "\n");
    if (tb.empty()) return;
    static ModRow rows[MAX_MODS];
    int n = byModule(tb, name, rows, MAX_MODS);
    for (int i = 0; i < n && i < max_mods; i++) {
        put(o, "alloc module %s: ", rows[i].name);
        putTotals(o, rows[i].t, freq);
        put(o, "\n");
    }
    // Top sites by time.
    static uint16_t order[CAP];
    uint32_t m = 0;
    for (uint32_t k = 0; k < tb.nused; k++) order[m++] = tb.used_idx[k];
    for (uint32_t i = 1; i < m; i++)
        for (uint32_t j = i; j > 0 && tb.e[order[j]].ticks > tb.e[order[j - 1]].ticks; j--) {
            uint16_t t = order[j];
            order[j] = order[j - 1];
            order[j - 1] = t;
        }
    char a[160], v[160];
    for (uint32_t i = 0; i < m && (int)i < max_sites; i++) {
        const Entry &x = tb.e[order[i]];
        if (x.site) fmt(a, sizeof a, x.site);
        else strcpy(a, "(caller not found)");
        put(o, "alloc site %s%s%s %s", k_path_names[x.path], x.flags & F_UNDER_SMEM ? "+smem" : "",
            x.flags & F_UNDER_HEAP ? "+heap" : "", a);
        if (x.via) {
            fmt(v, sizeof v, x.via);
            put(o, " via %s", v);
        }
        put(o, ": %u/%.0f KB/%.1f ms\n", x.calls, (double)x.bytes / 1024.0, toMs(x.ticks, freq));
    }
}

} // namespace allocstats
