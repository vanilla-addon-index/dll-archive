// Hook map (0.9.67, docs/hook-map.md): who patches what, and main-thread time by module.
// Read-only diagnostics, nothing is patched. Pure parts in hookmap_core.h.
//
// /dperf hooks (DucielPerf_HookMap): on a background thread, for every module
// of the process (WoW.exe, the DLLs of dlls.txt, Windows, drivers):
//   - code: the module's executable sections in memory against its file on
//     disk (with the file's relocations applied for the load address). Each
//     differing run is a patch; the jump or call written there is followed to
//     the module it lands in (through stubs in unnamed memory, up to 4 hops).
//   - trampolines: every executable byte range outside the patched module is
//     searched for a jmp back to a patch + 5..16 (the end of a hook's copy of
//     the overwritten prologue). Their count is how many hooks the function
//     has; a copy that starts with a jump into a DLL names an earlier hook.
//   - pointers: non-executable sections, dwords that pointed into the
//     module's own code in the file and now point into another module
//     (vtables, function tables).
//   - imports: every import address table entry that is not what
//     GetProcAddress gives for that name.
// Written to Logs\ducielperf_reports.log; DucielPerf_GetHookMap() returns nil
// while running, then a one-line summary.
//
// /dperf modsample [s] [label] (DucielPerf_ModuleSample): samples the main
// thread every ~1 ms for s seconds (suspend, read EIP and the top 4 KB of the
// stack, resume; nothing else while it is suspended) and counts by module:
// self time (where EIP is), and the innermost DLL found on the stack
// (heuristic: a stack scan, not an unwind). Survives a /reload (the report is
// written by the sampling thread). DucielPerf_GetModuleSample() as above.
// Diag builds only (./build.sh diag, DP_DIAG).
#include <windows.h>
// windows.h first
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <tlhelp32.h>

#include "../core/core.h"
#include "../core/lua.h"
#include "../core/timing.h"
#include "framestats.h"
#include "hookmap_core.h"
#include "perf.h"

namespace perf {
namespace {

using namespace hookmap;

constexpr uint32_t MAX_MODS = 256;
constexpr uint32_t MAX_FILE = 96u << 20; // larger module files are skipped
constexpr uint32_t MAX_RANGES = 4096;    // per section
constexpr uint32_t MAX_PATCHES = 16384;       // whole process
constexpr uint32_t MAX_MODULE_PATCHES = 2048; // per module: a driver rewriting its own code must not crowd out the rest
// Report lines per module: every patch of WoW.exe, the first 60 elsewhere.
inline uint32_t lineCap(uint32_t base) { return base == 0x400000 ? 8192 : 60; }

// --- Text output ---------------------------------------------------------------------------

struct Out {
    char *buf;
    size_t len, cap;
    void printf(const char *fmt, ...) {
        if (!buf || len + 1 >= cap) return;
        va_list ap;
        va_start(ap, fmt);
        int n = vsnprintf(buf + len, cap - len, fmt, ap);
        va_end(ap);
        if (n > 0) len = len + (size_t)n < cap ? len + (size_t)n : cap - 1;
    }
};

bool reportsPath(char *out, size_t cap, const char *name) {
    DWORD n = GetModuleFileNameA(nullptr, out, (DWORD)cap);
    char *slash = n && n < cap ? strrchr(out, '\\') : nullptr;
    if (!slash || (size_t)(slash - out) + 6 + strlen(name) + 1 >= cap) return false;
    strcpy(slash + 1, "Logs\\");
    strcat(slash + 1, name);
    return true;
}

bool writeReport(const Out &o) {
    char path[MAX_PATH], old[MAX_PATH];
    return reportsPath(path, sizeof path, "ducielperf_reports.log") &&
           reportsPath(old, sizeof old, "ducielperf_reports.old.log") &&
           fstats::appendReport(path, old, o.buf, o.len, 5u << 20);
}

void stamp(char *out, size_t cap) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    snprintf(out, cap, "%04u-%02u-%02u %02u:%02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
}

// --- Modules ---------------------------------------------------------------------------------

struct ModInfo {
    Mod m;
    char path[MAX_PATH];
};
ModInfo g_mods[MAX_MODS];
Mod g_modv[MAX_MODS]; // the Mod parts, for modIndex()
uint32_t g_nmods;

void snapshotModules() {
    g_nmods = 0;
    char windir[MAX_PATH];
    UINT wn = GetWindowsDirectoryA(windir, sizeof windir);
    if (!wn || wn >= sizeof windir) windir[0] = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) return;
    MODULEENTRY32 me;
    me.dwSize = sizeof me;
    for (BOOL ok = Module32First(snap, &me); ok && g_nmods < MAX_MODS; ok = Module32Next(snap, &me)) {
        ModInfo &mi = g_mods[g_nmods];
        mi.m.base = (uint32_t)(uintptr_t)me.modBaseAddr;
        mi.m.end = mi.m.base + me.modBaseSize;
        snprintf(mi.m.name, sizeof mi.m.name, "%s", me.szModule);
        snprintf(mi.path, sizeof mi.path, "%s", me.szExePath);
        mi.m.windows = windir[0] ? isWindowsPath(mi.path, windir) : isSystemModule(mi.m.name);
        g_modv[g_nmods] = mi.m;
        g_nmods++;
    }
    CloseHandle(snap);
}

const Mod *modOf(uint32_t a) {
    int i = modIndex(g_modv, g_nmods, a);
    return i < 0 ? nullptr : &g_modv[i];
}

uint32_t stubTarget(uint32_t stub);

// "WoW.exe 0x76B2C0" for WoW.exe (its addresses are the ones in the docs),
// "name+0x1234" for other modules, "0x12345678 (unnamed memory)" otherwise,
// with "[stub -> name+0x1234]" when the code there leads into a game DLL.
void addrName(uint32_t a, char *out, size_t cap) {
    const Mod *m = modOf(a);
    if (!m) {
        uint32_t t = stubTarget(a);
        const Mod *tm = t ? modOf(t) : nullptr;
        if (tm) snprintf(out, cap, "0x%08X (unnamed memory) [stub -> %s+0x%X]", a, tm->name, t - tm->base);
        else snprintf(out, cap, "0x%08X (unnamed memory)", a);
    } else if (m->base == 0x400000) {
        snprintf(out, cap, "WoW.exe 0x%06X", a);
    } else {
        snprintf(out, cap, "%s+0x%X", m->name, a - m->base);
    }
}

// --- Memory ----------------------------------------------------------------------------------

// Reads [va, va + n) of this process; unreadable pages read as zero. Returns
// false if nothing was readable.
bool readMem(uint32_t va, uint8_t *out, uint32_t n) {
    SIZE_T got = 0;
    if (ReadProcessMemory(GetCurrentProcess(), (const void *)(uintptr_t)va, out, n, &got) && got == n) return true;
    bool any = false;
    for (uint32_t off = 0; off < n;) {
        uint32_t page_end = ((va + off) & ~0xFFFu) + 0x1000;
        uint32_t chunk = page_end - (va + off);
        if (chunk > n - off) chunk = n - off;
        if (ReadProcessMemory(GetCurrentProcess(), (const void *)(uintptr_t)(va + off), out + off, chunk, &got) &&
            got == chunk)
            any = true;
        else
            memset(out + off, 0, chunk);
        off += chunk;
    }
    return any;
}

bool rd32(uint32_t va, uint32_t *v) { return readMem(va, (uint8_t *)v, 4); }

bool isExecutable(DWORD protect) {
    return (protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
}

uint8_t *bigAlloc(size_t n) {
    return (uint8_t *)VirtualAlloc(nullptr, n ? n : 1, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
}
void bigFree(void *p) {
    if (p) VirtualFree(p, 0, MEM_RELEASE);
}

// --- PE file -----------------------------------------------------------------------------------

struct Section {
    char name[9];
    uint32_t rva, vsize, raw, rawsize, ch;
};

struct PeFile {
    uint8_t *data = nullptr;
    uint32_t size = 0;
    uint32_t image_base = 0;
    uint32_t nsec = 0;
    Section sec[96];
    uint32_t reloc_rva = 0, reloc_size = 0;
    uint32_t iat_rva = 0, iat_size = 0;

    ~PeFile() { bigFree(data); }

    bool load(const char *path) {
        HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return false;
        DWORD hi = 0, lo = GetFileSize(f, &hi);
        bool ok = !hi && lo >= 0x400 && lo <= MAX_FILE && (data = bigAlloc(lo)) != nullptr;
        DWORD got = 0;
        if (ok) ok = ReadFile(f, data, lo, &got, nullptr) && got == lo;
        CloseHandle(f);
        if (!ok) return false;
        size = lo;
        return parse();
    }

    uint32_t u32(uint32_t off) const {
        uint32_t v = 0;
        if (off + 4 <= size) memcpy(&v, data + off, 4);
        return v;
    }
    uint16_t u16(uint32_t off) const {
        uint16_t v = 0;
        if (off + 2 <= size) memcpy(&v, data + off, 2);
        return v;
    }

    bool parse() {
        uint32_t pe = u32(0x3C);
        if (pe + 0xF8 > size || u32(pe) != 0x4550 || u16(pe + 24) != 0x10B) return false; // PE32 only
        uint32_t nsections = u16(pe + 6), optsz = u16(pe + 20);
        image_base = u32(pe + 24 + 28);
        uint32_t ndirs = u32(pe + 24 + 92);
        if (ndirs > 5) {
            reloc_rva = u32(pe + 24 + 96 + 5 * 8);
            reloc_size = u32(pe + 24 + 96 + 5 * 8 + 4);
        }
        if (ndirs > 12) {
            iat_rva = u32(pe + 24 + 96 + 12 * 8);
            iat_size = u32(pe + 24 + 96 + 12 * 8 + 4);
        }
        uint32_t st = pe + 24 + optsz;
        for (uint32_t i = 0; i < nsections && nsec < 96; i++) {
            uint32_t o = st + 40 * i;
            if (o + 40 > size) break;
            Section &s = sec[nsec++];
            memcpy(s.name, data + o, 8);
            s.name[8] = 0;
            s.vsize = u32(o + 8);
            s.rva = u32(o + 12);
            s.rawsize = u32(o + 16);
            s.raw = u32(o + 20);
            s.ch = u32(o + 36);
            if (!s.vsize) s.vsize = s.rawsize;
        }
        return nsec > 0;
    }

    // File offset of an RVA, or ~0u when it has no file bytes.
    uint32_t fileOff(uint32_t rva) const {
        for (uint32_t i = 0; i < nsec; i++) {
            const Section &s = sec[i];
            if (rva >= s.rva && rva < s.rva + s.rawsize && rva < s.rva + s.vsize) return s.raw + (rva - s.rva);
        }
        return ~0u;
    }

    // Applies base relocations for a load at `base` (HIGHLOW only, the only kind in PE32).
    void relocate(uint32_t base) {
        uint32_t delta = base - image_base;
        if (!delta || !reloc_rva) return;
        uint32_t o = fileOff(reloc_rva), end = o + reloc_size;
        if (o == ~0u || end > size) return;
        while (o + 8 <= end) {
            uint32_t page = u32(o), bsize = u32(o + 4);
            if (bsize < 8 || o + bsize > end) break;
            for (uint32_t e = o + 8; e + 2 <= o + bsize; e += 2) {
                uint16_t ent = u16(e);
                if ((ent >> 12) != 3) continue;
                uint32_t fo = fileOff(page + (ent & 0xFFF));
                if (fo != ~0u && fo + 4 <= size) {
                    uint32_t v;
                    memcpy(&v, data + fo, 4);
                    v += delta;
                    memcpy(data + fo, &v, 4);
                }
            }
            o += bsize;
        }
    }
};

// --- /dperf hooks --------------------------------------------------------------------------------

struct Patch {
    uint32_t va;     // instruction address
    uint32_t bytes;  // differing bytes in the run
    int kind;
    uint32_t dest;   // first destination (after K_JMPIND's pointer)
    uint32_t final_; // after following stubs in unnamed memory
    int mod;         // module index of the patched code
    uint32_t ntramp; // trampolines found returning to it
    uint32_t prev[4]; // destinations of the trampolines' first jumps (earlier hooks), 0 = none
    uint32_t nprev;
};

Patch *g_patches;
uint32_t g_npatches;
Range *g_ranges;
volatile LONG g_hooks_running;
char g_hooks_summary[256];

// Follows a jump destination through stubs in unnamed memory (MinHook relays,
// hadesmem stubs) to a named module, up to 4 hops.
uint32_t follow(uint32_t dest) {
    for (int hop = 0; hop < 4 && dest && !modOf(dest); hop++) {
        uint8_t code[16];
        if (!readMem(dest, code, sizeof code)) break;
        Insn in = decodeAt(code, sizeof code, dest);
        if (in.kind == K_NONE || in.kind == K_CALL) break;
        uint32_t next = in.target;
        if (in.kind == K_JMPIND && !rd32(in.target, &next)) break;
        dest = next;
    }
    return dest;
}

// A stub in unnamed memory that follow() cannot decode (a detour library's
// context-saving thunk: pushad, push, call...): the first address in its
// first 64 bytes, read as call/jmp/push/mov operands, that lies in a game
// DLL (not WoW.exe, not Windows). 0 if none. A heuristic, for naming only.
uint32_t stubTarget(uint32_t stub) {
    if (!stub || modOf(stub)) return 0;
    uint8_t b[64 + 8];
    if (!readMem(stub, b, sizeof b)) return 0;
    for (uint32_t i = 0; i < 64; i++) {
        uint32_t v = 0;
        if (b[i] == 0xE8 || b[i] == 0xE9) {
            int32_t rel;
            memcpy(&rel, b + i + 1, 4);
            v = stub + i + 5 + (uint32_t)rel;
        } else if (b[i] == 0xFF && (b[i + 1] == 0x15 || b[i + 1] == 0x25)) {
            uint32_t p;
            memcpy(&p, b + i + 2, 4);
            if (!rd32(p, &v)) v = 0;
        } else if (b[i] == 0x68 || (b[i] >= 0xB8 && b[i] <= 0xBF)) {
            memcpy(&v, b + i + 1, 4);
        } else {
            continue;
        }
        const Mod *m = modOf(v);
        if (m && !m->windows && m->base != 0x400000) return v;
    }
    return 0;
}

// Executable sections of one module against its file: patches into g_patches.
void scanModuleCode(int mi, PeFile &pe, Out &o, uint32_t *nruns_out) {
    const ModInfo &m = g_mods[mi];
    *nruns_out = 0;
    const uint32_t first = g_npatches;
    for (uint32_t s = 0; s < pe.nsec; s++) {
        const Section &sec = pe.sec[s];
        if (!(sec.ch & 0x20000000) || !sec.rawsize) continue; // IMAGE_SCN_MEM_EXECUTE
        uint32_t n = sec.rawsize < sec.vsize ? sec.rawsize : sec.vsize;
        if (sec.raw + n > pe.size) continue;
        uint32_t va = m.m.base + sec.rva;
        uint8_t *mem = bigAlloc(n);
        if (!mem) continue;
        readMem(va, mem, n);
        uint32_t total = 0;
        uint32_t nr = diffRanges(pe.data + sec.raw, mem, n, va, 3, g_ranges, MAX_RANGES, &total);
        uint64_t diff_bytes = 0;
        for (uint32_t i = 0; i < nr; i++) diff_bytes += g_ranges[i].len;
        if (total > MAX_RANGES || diff_bytes * 8 > n) {
            // Packed or rewritten at load (a protector unpacking itself): not comparable.
            o.printf("  %s %s: %u runs / %llu bytes differ from the file: not compared (packed or rewritten at "
                     "load)\r\n",
                     m.m.name, sec.name, total, (unsigned long long)diff_bytes);
            bigFree(mem);
            continue;
        }
        *nruns_out += nr;
        for (uint32_t i = 0; i < nr && g_npatches < MAX_PATCHES && g_npatches - first < MAX_MODULE_PATCHES; i++) {
            uint32_t at = 0;
            Insn in = patchInsn(mem, n, va, g_ranges[i].start, g_ranges[i].len, &at);
            Patch &p = g_patches[g_npatches++];
            memset(&p, 0, sizeof p);
            p.va = at;
            p.bytes = g_ranges[i].len;
            p.kind = in.kind;
            p.mod = mi;
            uint32_t dest = in.target;
            if (in.kind == K_JMPIND && !rd32(in.target, &dest)) dest = 0;
            p.dest = dest;
            p.final_ = in.kind != K_NONE ? follow(dest) : 0;
        }
        bigFree(mem);
    }
}

// Sorted patch addresses, for the trampoline search.
uint32_t *g_sites;
uint32_t g_nsites;

int siteFor(uint32_t target) {
    // The largest site < target with target <= site + 16.
    uint32_t lo = 0, hi = g_nsites;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (g_sites[mid] < target) lo = mid + 1;
        else hi = mid;
    }
    if (lo == 0) return -1;
    uint32_t s = g_sites[lo - 1];
    return target <= s + 16 ? (int)(lo - 1) : -1;
}

Patch *patchAt(uint32_t va) {
    for (uint32_t i = 0; i < g_npatches; i++)
        if (g_patches[i].va == va) return &g_patches[i];
    return nullptr;
}

// Searches every executable range of the process (except system modules) for
// trampolines: E9 back to a patch site + 1..16, outside the patched module.
void findTrampolines(uint32_t *nfound) {
    *nfound = 0;
    uint8_t *buf = bigAlloc(1u << 20);
    if (!buf) return;
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    uint32_t a = (uint32_t)(uintptr_t)si.lpMinimumApplicationAddress;
    uint32_t top = (uint32_t)(uintptr_t)si.lpMaximumApplicationAddress;
    MEMORY_BASIC_INFORMATION mbi;
    while (a < top && VirtualQuery((void *)(uintptr_t)a, &mbi, sizeof mbi)) {
        uint32_t rb = (uint32_t)(uintptr_t)mbi.BaseAddress, rs = (uint32_t)mbi.RegionSize;
        uint32_t next = rb + rs;
        if (next <= a) break;
        const Mod *m = modOf(rb);
        bool skip = m && m->windows;
        if (!skip && mbi.State == MEM_COMMIT && isExecutable(mbi.Protect) && !(mbi.Protect & PAGE_GUARD)) {
            for (uint32_t off = 0; off < rs; off += (1u << 20) - 8) {
                uint32_t chunk = rs - off < (1u << 20) ? rs - off : (1u << 20);
                uint32_t va = rb + off;
                readMem(va, buf, chunk);
                for (uint32_t i = 0; i + 5 <= chunk; i++) {
                    if (buf[i] != 0xE9) continue;
                    Insn j = decodeAt(buf + i, chunk - i, va + i);
                    int si_ = siteFor(j.target);
                    if (si_ < 0) continue;
                    uint32_t site = g_sites[si_];
                    if (!isReturnJump(j, site)) continue;
                    Patch *p = patchAt(site);
                    if (!p || (m && modIndex(g_modv, g_nmods, va + i) == p->mod)) continue; // the module's own code
                    p->ntramp++;
                    (*nfound)++;
                    // The copied prologue: (j.target - site) bytes before the return jump.
                    uint32_t copied = j.target - site;
                    if (i >= copied) {
                        Insn first = decodeAt(buf + i - copied, copied + 5, va + i - copied);
                        if (first.kind == K_JMP || first.kind == K_JMPIND || first.kind == K_PUSHRET) {
                            uint32_t d = first.target;
                            if (first.kind == K_JMPIND && !rd32(first.target, &d)) d = 0;
                            d = follow(d);
                            if (d && p->nprev < 4) p->prev[p->nprev++] = d;
                        }
                    }
                }
                if (chunk < (1u << 20)) break;
            }
        }
        a = next;
    }
    bigFree(buf);
}

// A redirected pointer or import is reported when it leads (through stubs)
// out of Windows: into a DLL that is not a Windows module, or into unnamed
// memory from a module that is not one either. Windows forwards its own API
// sets between its modules (kernel32 -> kernelbase), and CFG / loader stubs
// live in unnamed memory: neither is a hook.
bool worthReporting(const Mod &from, uint32_t dest) {
    const Mod *d = modOf(follow(dest));
    if (d) return !d->windows;
    return !from.windows;
}

// Non-executable sections: dwords that pointed into the module's own code
// (file, relocated) and now point into another module.
uint32_t scanPointers(int mi, PeFile &pe, Out &o, uint32_t *lines) {
    const ModInfo &m = g_mods[mi];
    uint32_t found = 0;
    uint32_t code_lo = ~0u, code_hi = 0;
    for (uint32_t s = 0; s < pe.nsec; s++)
        if (pe.sec[s].ch & 0x20000000) {
            if (m.m.base + pe.sec[s].rva < code_lo) code_lo = m.m.base + pe.sec[s].rva;
            if (m.m.base + pe.sec[s].rva + pe.sec[s].vsize > code_hi) code_hi = m.m.base + pe.sec[s].rva + pe.sec[s].vsize;
        }
    for (uint32_t s = 0; s < pe.nsec; s++) {
        const Section &sec = pe.sec[s];
        if ((sec.ch & 0x20000000) || !sec.rawsize) continue;
        uint32_t n = (sec.rawsize < sec.vsize ? sec.rawsize : sec.vsize) & ~3u;
        if (sec.raw + n > pe.size) continue;
        uint32_t va = m.m.base + sec.rva;
        uint8_t *mem = bigAlloc(n);
        if (!mem) continue;
        readMem(va, mem, n);
        for (uint32_t i = 0; i + 4 <= n; i += 4) {
            // The import address table: scanImports() reads it by name.
            if (sec.rva + i >= pe.iat_rva && sec.rva + i < pe.iat_rva + pe.iat_size) continue;
            uint32_t fv, mv;
            memcpy(&fv, pe.data + sec.raw + i, 4);
            memcpy(&mv, mem + i, 4);
            if (fv == mv || fv < code_lo || fv >= code_hi) continue;
            const Mod *to = modOf(mv);
            if (to && to->base == m.m.base) continue; // still inside the module
            if (!to) {
                MEMORY_BASIC_INFORMATION mbi;
                if (!VirtualQuery((void *)(uintptr_t)mv, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT ||
                    !isExecutable(mbi.Protect))
                    continue; // data, not a redirected code pointer
            }
            if (!worthReporting(m.m, mv)) continue;
            found++;
            if (*lines < lineCap(m.m.base)) {
                char a[160], from[160], dest[160];
                addrName(va + i, a, sizeof a);
                addrName(fv, from, sizeof from);
                addrName(follow(mv), dest, sizeof dest);
                o.printf("    pointer %s (%s): %s -> %s\r\n", a, sec.name, from, dest);
                (*lines)++;
            }
        }
        bigFree(mem);
    }
    return found;
}

// Import address table of one module (in memory) against GetProcAddress.
uint32_t scanImports(int mi, Out &o, uint32_t *lines) {
    const ModInfo &m = g_mods[mi];
    uint32_t base = m.m.base, pe = 0, dir = 0, found = 0;
    if (!rd32(base + 0x3C, &pe) || !rd32(base + pe + 24 + 96 + 8, &dir) || !dir) return 0;
    for (uint32_t d = base + dir;; d += 20) {
        uint32_t desc[5];
        if (!readMem(d, (uint8_t *)desc, sizeof desc) || !desc[3]) break;
        char dll[64] = {0};
        readMem(base + desc[3], (uint8_t *)dll, sizeof dll - 1);
        // Where the name says the function is (0 for API-set names, which Windows
        // forwards to its own modules: worthReporting() drops those).
        uint32_t home = (uint32_t)(uintptr_t)GetModuleHandleA(dll);
        uint32_t names = desc[0] ? desc[0] : desc[4];
        for (uint32_t k = 0;; k++) {
            uint32_t nt = 0, cur = 0;
            if (!rd32(base + names + 4 * k, &nt) || !nt || !rd32(base + desc[4] + 4 * k, &cur)) break;
            // Not compared with GetProcAddress: a compatibility shim redirects that too.
            const Mod *to = modOf(follow(cur));
            if (to && to->base == home) continue;
            if (!worthReporting(m.m, cur)) continue;
            char fname[96] = {0};
            if (nt & 0x80000000) snprintf(fname, sizeof fname, "#%u", nt & 0xFFFF);
            else readMem(base + nt + 2, (uint8_t *)fname, sizeof fname - 1);
            found++;
            if (*lines < lineCap(m.m.base)) {
                char dest[160];
                addrName(follow(cur), dest, sizeof dest);
                o.printf("    import %s!%s -> %s\r\n", dll, fname, dest);
                (*lines)++;
            }
        }
    }
    return found;
}

DWORD WINAPI hooksThread(void *) {
    int64_t t0 = timing::now();
    Out o = {(char *)bigAlloc(4u << 20), 0, 4u << 20};
    g_patches = (Patch *)bigAlloc(sizeof(Patch) * MAX_PATCHES);
    g_ranges = (Range *)bigAlloc(sizeof(Range) * MAX_RANGES);
    g_sites = (uint32_t *)bigAlloc(sizeof(uint32_t) * MAX_PATCHES);
    g_npatches = 0;
    if (!o.buf || !g_patches || !g_ranges || !g_sites) {
        snprintf(g_hooks_summary, sizeof g_hooks_summary, "hooks: out of memory");
        InterlockedExchange(&g_hooks_running, 0);
        return 0;
    }
    snapshotModules();
    char when[32];
    stamp(when, sizeof when);
    o.printf("\r\n=== hooks %s  (/dperf hooks: code compared with the files on disk, %u modules)\r\n", when,
             g_nmods);

    // 1. Code patches, module by module (WoW.exe first: Toolhelp lists the exe first).
    uint32_t first_patch[MAX_MODS + 1];
    uint32_t skipped = 0;
    for (uint32_t i = 0; i < g_nmods; i++) {
        first_patch[i] = g_npatches;
        PeFile pe;
        if (!pe.load(g_mods[i].path)) {
            skipped++;
            continue;
        }
        pe.relocate(g_mods[i].m.base);
        uint32_t nruns = 0;
        scanModuleCode((int)i, pe, o, &nruns);
    }
    first_patch[g_nmods] = g_npatches;

    // 2. Trampolines.
    g_nsites = 0;
    for (uint32_t i = 0; i < g_npatches; i++) g_sites[g_nsites++] = g_patches[i].va;
    for (uint32_t i = 1; i < g_nsites; i++) // insertion sort: a few hundred sites
        for (uint32_t j = i; j > 0 && g_sites[j - 1] > g_sites[j]; j--) {
            uint32_t t = g_sites[j];
            g_sites[j] = g_sites[j - 1];
            g_sites[j - 1] = t;
        }
    uint32_t ntramp = 0;
    findTrampolines(&ntramp);

    // 3. Report: per module, its patches, redirected pointers and imports.
    uint32_t overlaps = 0, total_ptr = 0, total_imp = 0;
    for (uint32_t i = 0; i < g_nmods; i++) {
        uint32_t lines = 0;
        uint32_t np = first_patch[i + 1] - first_patch[i];
        // Pointers and imports go into a side buffer so the module header comes first.
        Out side = {(char *)bigAlloc(1u << 20), 0, 1u << 20};
        uint32_t nptr = 0, nimp = 0;
        PeFile pe;
        if (side.buf && pe.load(g_mods[i].path)) {
            pe.relocate(g_mods[i].m.base);
            nptr = scanPointers((int)i, pe, side, &lines);
        }
        if (side.buf) nimp = scanImports((int)i, side, &lines);
        total_ptr += nptr;
        total_imp += nimp;
        if (np || nptr || nimp) {
            o.printf("\r\n%s (0x%08X): %u code patches, %u redirected pointers, %u redirected imports\r\n",
                     g_mods[i].m.name, g_mods[i].m.base, np, nptr, nimp);
            for (uint32_t k = first_patch[i]; k < first_patch[i + 1] && k - first_patch[i] < lineCap(g_mods[i].m.base);
                 k++) {
                const Patch &p = g_patches[k];
                char at[160], dest[160];
                addrName(p.va, at, sizeof at);
                if (p.kind == K_NONE) {
                    uint8_t b[8] = {0};
                    readMem(p.va, b, p.bytes < 8 ? p.bytes : 8);
                    o.printf("    %-28s %3u bytes  data: %02X %02X %02X %02X %02X %02X %02X %02X\r\n", at, p.bytes, b[0],
                             b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
                    continue;
                }
                addrName(p.final_, dest, sizeof dest);
                o.printf("    %-28s %3u bytes  %-9s -> %s", at, p.bytes, kindName(p.kind), dest);
                if (p.ntramp) o.printf("   [%u trampoline%s]", p.ntramp, p.ntramp > 1 ? "s" : "");
                // Other modules on the same function: earlier hooks named by the trampolines.
                const Mod *owner = modOf(p.final_);
                bool overlap = false;
                for (uint32_t q = 0; q < p.nprev; q++) {
                    const Mod *pm = modOf(p.prev[q]);
                    char pn[160];
                    addrName(p.prev[q], pn, sizeof pn);
                    o.printf("  then %s", pn);
                    if (pm && (!owner || pm->base != owner->base)) overlap = true;
                }
                if (overlap || p.ntramp > 1) {
                    o.printf("   OVERLAP");
                    overlaps++;
                }
                o.printf("\r\n");
            }
            if (np > lineCap(g_mods[i].m.base)) o.printf("    ... %u more patches\r\n", np - lineCap(g_mods[i].m.base));
            if (side.buf) o.printf("%.*s", (int)side.len, side.buf);
        }
        bigFree(side.buf);
    }

    // 4. Summary: per destination module, how many patches land in it.
    o.printf("\r\npatches by destination module:\r\n");
    for (uint32_t d = 0; d < g_nmods; d++) {
        uint32_t c = 0, in_wow = 0;
        for (uint32_t k = 0; k < g_npatches; k++) {
            const Mod *m = modOf(g_patches[k].final_);
            if (m && m->base == g_mods[d].m.base) {
                c++;
                if (g_mods[g_patches[k].mod].m.base == 0x400000) in_wow++;
            }
        }
        if (c) o.printf("  %-28s %4u (%u in WoW.exe)\r\n", g_mods[d].m.name, c, in_wow);
    }
    uint32_t unnamed = 0;
    for (uint32_t k = 0; k < g_npatches; k++)
        if (g_patches[k].kind != K_NONE && !modOf(g_patches[k].final_)) unnamed++;
    if (unnamed) o.printf("  %-28s %4u\r\n", "(unnamed memory)", unnamed);
    double secs = (timing::msSince(t0) / 1000.0);
    uint32_t with_tramp = 0;
    for (uint32_t k = 0; k < g_npatches; k++) with_tramp += g_patches[k].ntramp ? 1 : 0;
    o.printf("%u code patches (%u with a trampoline found, %u trampolines), %u overlaps, %u redirected pointers, "
             "%u redirected imports; %u module files not read; %.2f s\r\n",
             g_npatches, with_tramp, ntramp, overlaps, total_ptr, total_imp, skipped, secs);

    bool ok = writeReport(o);
    snprintf(g_hooks_summary, sizeof g_hooks_summary,
             "hooks: %u code patches, %u overlaps, %u redirected pointers, %u redirected imports (%.1f s). %s",
             g_npatches, overlaps, total_ptr, total_imp, secs,
             ok ? "Report in Logs\\ducielperf_reports.log" : "could not write Logs\\ducielperf_reports.log");
    LOG("%s", g_hooks_summary);
    bigFree(o.buf);
    bigFree(g_patches);
    bigFree(g_ranges);
    bigFree(g_sites);
    g_patches = nullptr;
    g_ranges = nullptr;
    g_sites = nullptr;
    InterlockedExchange(&g_hooks_running, 0);
    return 0;
}

#ifdef DP_DIAG // /dperf modsample: investigation tool, diag builds only
// --- /dperf modsample ------------------------------------------------------------------------------

constexpr uint32_t STACK_BYTES = 16384; // like the watchdog: deep Lua and render stacks
constexpr uint32_t MAX_SECONDS = 600;

struct SampleState {
    uint32_t self[MAX_MODS + 1];  // [MAX_MODS] = unnamed memory
    uint32_t inner[MAX_MODS + 1]; // innermost non-system, non-WoW module on the stack; [MAX_MODS] = none
    Hist<1u << 16> addr;          // EIP outside system modules, by 16-byte line
    uint32_t samples, failed;
    uint32_t nostack;  // samples whose stack could not be read
    uint32_t stacked;  // samples where a game DLL was found on the stack below EIP's module
    uint32_t last_esp;
    double seconds;
};

SampleState *g_ss;
volatile LONG g_sample_running;
volatile LONG g_sample_stop;
DWORD g_sample_tid;
uint32_t g_sample_secs;
char g_sample_label[96];
char g_sample_summary[384];
uint32_t g_stackbuf[STACK_BYTES / 4];

// Waits about 1 ms.
void pace(HANDLE timer) {
    if (timer) {
        LARGE_INTEGER due;
        due.QuadPart = -10000; // 1 ms, relative
        if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) &&
            WaitForSingleObject(timer, 50) == WAIT_OBJECT_0)
            return;
    }
    Sleep(1);
}

DWORD WINAPI sampleThread(void *) {
    SampleState &s = *g_ss;
    memset(s.self, 0, sizeof s.self);
    memset(s.inner, 0, sizeof s.inner);
    s.addr.clear();
    s.samples = s.failed = s.nostack = s.stacked = s.last_esp = 0;
    snapshotModules();
    int wow = -1;
    bool sys[MAX_MODS] = {};
    for (uint32_t i = 0; i < g_nmods; i++) {
        sys[i] = g_modv[i].windows;
        if (g_modv[i].base == 0x400000) wow = (int)i;
    }
    HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, g_sample_tid);
    char when[32];
    stamp(when, sizeof when);
    // 1 ms waits: Sleep(1) lasts a whole timer tick (15.6 ms) unless something raised the
    // timer resolution; a high-resolution waitable timer (Windows 10 1803+) does not.
    HANDLE tm = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */,
                                       TIMER_ALL_ACCESS);
    int64_t t0 = timing::now(), end = t0 + (int64_t)g_sample_secs * timing::freq();
    while (th && !g_sample_stop && timing::now() < end) {
        CONTEXT c;
        c.ContextFlags = CONTEXT_CONTROL;
        uint32_t eip = 0, nstack = 0;
        if (SuspendThread(th) == (DWORD)-1) {
            s.failed++;
            pace(tm);
            continue;
        }
        if (GetThreadContext(th, &c)) {
            eip = c.Eip;
            uint32_t esp = c.Esp & ~3u;
            s.last_esp = esp;
            // Up to STACK_BYTES from ESP, page by page until a page cannot be read (the
            // top of the stack). ReadProcessMemory takes no user-mode lock, so it is safe
            // while the thread is stopped; the 0.9.67 first version trusted the TEB's
            // stack base instead and read nothing in the game.
            uint32_t n = 0;
            while (n < STACK_BYTES) {
                uint32_t chunk = (((esp + n) & ~0xFFFu) + 0x1000) - (esp + n);
                if (chunk > STACK_BYTES - n) chunk = STACK_BYTES - n;
                SIZE_T got = 0;
                if (!ReadProcessMemory(GetCurrentProcess(), (const void *)(uintptr_t)(esp + n), (uint8_t *)g_stackbuf + n,
                                       chunk, &got) ||
                    got != chunk)
                    break;
                n += chunk;
            }
            nstack = n / 4;
        }
        ResumeThread(th);
        if (eip && !nstack) s.nostack++;
        if (!eip) {
            s.failed++;
            pace(tm);
            continue;
        }
        s.samples++;
        int mi = modIndex(g_modv, g_nmods, eip);
        s.self[mi < 0 ? MAX_MODS : mi]++;
        if (mi < 0 || !sys[mi]) s.addr.add(eip & ~0xFu);
        // Innermost DLL on the stack (EIP's module counts when it is one).
        int inner = (mi >= 0 && mi != wow && !sys[mi]) ? mi : -1;
        for (uint32_t k = 0; inner < 0 && k < nstack; k++) {
            int x = modIndex(g_modv, g_nmods, g_stackbuf[k]);
            if (x >= 0 && x != wow && !sys[x]) {
                inner = x;
                s.stacked++;
            }
        }
        s.inner[inner < 0 ? MAX_MODS : inner]++;
        pace(tm);
    }
    if (th) CloseHandle(th);
    if (tm) CloseHandle(tm);
    s.seconds = (timing::msSince(t0) / 1000.0);

    // Report.
    Out o = {(char *)bigAlloc(1u << 20), 0, 1u << 20};
    double per = s.samples ? s.seconds * 1000.0 / s.samples : 0; // ms per sample
    o.printf("\r\n=== modsample %s  \"%s\"  %.1f s, %u samples (%.0f/s, %.2f ms each), %u failed\r\n", when,
             g_sample_label, s.seconds, s.samples, s.seconds > 0 ? s.samples / s.seconds : 0, per, s.failed);
    o.printf("stack: not readable in %u samples; a game DLL found below EIP's module in %u (last ESP 0x%08X)\r\n",
             s.nostack, s.stacked, s.last_esp);
    o.printf("main thread by module (where it is: self time):\r\n");
    uint32_t order[MAX_MODS + 1];
    uint32_t n = 0;
    for (uint32_t i = 0; i <= MAX_MODS; i++)
        if (s.self[i]) order[n++] = i;
    for (uint32_t i = 1; i < n; i++)
        for (uint32_t j = i; j > 0 && s.self[order[j - 1]] < s.self[order[j]]; j--) {
            uint32_t t = order[j];
            order[j] = order[j - 1];
            order[j - 1] = t;
        }
    char sum[256];
    size_t sl = 0;
    sum[0] = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t k = order[i];
        const char *name = k == MAX_MODS ? "(unnamed memory)" : g_modv[k].name;
        double pct = 100.0 * s.self[k] / (s.samples ? s.samples : 1);
        o.printf("  %-28s %6.1f%%  %8.1f ms  (%.2f ms per second)\r\n", name, pct, s.self[k] * per,
                 s.seconds > 0 ? s.self[k] * per / s.seconds : 0);
        if (i < 6 && sl < sizeof sum - 48)
            sl += (size_t)snprintf(sum + sl, sizeof sum - sl, "%s%s %.1f%%", i ? ", " : "", name, pct);
    }
    o.printf("innermost DLL on the stack (heuristic stack scan: time spent in or under each DLL):\r\n");
    n = 0;
    for (uint32_t i = 0; i <= MAX_MODS; i++)
        if (s.inner[i]) order[n++] = i;
    for (uint32_t i = 1; i < n; i++)
        for (uint32_t j = i; j > 0 && s.inner[order[j - 1]] < s.inner[order[j]]; j--) {
            uint32_t t = order[j];
            order[j] = order[j - 1];
            order[j - 1] = t;
        }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t k = order[i];
        o.printf("  %-28s %6.1f%%  %8.1f ms\r\n", k == MAX_MODS ? "(none: WoW.exe / Windows only)" : g_modv[k].name,
                 100.0 * s.inner[k] / (s.samples ? s.samples : 1), s.inner[k] * per);
    }
    uint32_t top[40];
    uint32_t nt = s.addr.top(top, 40);
    o.printf("most sampled code outside Windows (16-byte lines)%s:\r\n",
             s.addr.dropped ? " (table full: some samples not counted)" : "");
    for (uint32_t i = 0; i < nt; i++) {
        char a[160];
        addrName(s.addr.key[top[i]], a, sizeof a);
        o.printf("  %-34s %6.1f%%  %8.1f ms\r\n", a, 100.0 * s.addr.count[top[i]] / (s.samples ? s.samples : 1),
                 s.addr.count[top[i]] * per);
    }
    // The hot lines of ClassicAPI and UnitXP_SP3 further down the list (their own functions).
    static uint32_t many[3000];
    uint32_t nm = s.addr.top(many, 3000);
    static const char *const k_focus[] = {"ClassicAPI.dll", "UnitXP_SP3.dll"};
    for (const char *mod : k_focus) {
        uint32_t shown = 0, rest = 0;
        o.printf("most sampled lines in %s:\r\n", mod);
        for (uint32_t i = 0; i < nm; i++) {
            const Mod *md = modOf(s.addr.key[many[i]]);
            if (!md || _stricmp(md->name, mod) != 0) continue;
            if (shown < 60) {
                char a[160];
                addrName(s.addr.key[many[i]], a, sizeof a);
                o.printf("  %-34s %6.2f%%  %8.1f ms\r\n", a,
                         100.0 * s.addr.count[many[i]] / (s.samples ? s.samples : 1), s.addr.count[many[i]] * per);
                shown++;
            } else {
                rest += s.addr.count[many[i]];
            }
        }
        if (rest)
            o.printf("  (other lines)                      %6.2f%%  %8.1f ms\r\n",
                     100.0 * rest / (s.samples ? s.samples : 1), rest * per);
    }
    bool ok = o.buf && writeReport(o);
    snprintf(g_sample_summary, sizeof g_sample_summary, "modsample (%.0f s, %u samples): %s. %s", s.seconds, s.samples,
             sum, ok ? "Report in Logs\\ducielperf_reports.log" : "could not write Logs\\ducielperf_reports.log");
    LOG("%s", g_sample_summary);
    bigFree(o.buf);
    InterlockedExchange(&g_sample_running, 0);
    return 0;
}
#endif // DP_DIAG

// --- Starting and polling (Lua functions below; the test calls these) ------------------------------

// Starts the hooks scan on a background thread; nullptr, or why not.
const char *startHooks() {
    if (InterlockedCompareExchange(&g_hooks_running, 1, 0) != 0) return "already running";
    g_hooks_summary[0] = 0;
    HANDLE t = CreateThread(nullptr, 0, &hooksThread, nullptr, 0, nullptr);
    if (!t) {
        InterlockedExchange(&g_hooks_running, 0);
        return "cannot start a thread";
    }
    SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL);
    CloseHandle(t);
    return nullptr;
}

// nullptr while running (or never run), else the summary line.
const char *hooksResult() { return g_hooks_running || !g_hooks_summary[0] ? nullptr : g_hooks_summary; }

#ifdef DP_DIAG
// Starts sampling the calling thread for secs seconds (0: stops a running
// one early); nullptr, or why not.
const char *startSample(double secs, const char *label) {
    if (secs <= 0) {
        if (g_sample_running) InterlockedExchange(&g_sample_stop, 1);
        return nullptr;
    }
    if (InterlockedCompareExchange(&g_sample_running, 1, 0) != 0) return "already running";
    if (!g_ss) g_ss = (SampleState *)bigAlloc(sizeof(SampleState));
    if (!g_ss) {
        InterlockedExchange(&g_sample_running, 0);
        return "out of memory";
    }
    g_sample_secs = secs > MAX_SECONDS ? MAX_SECONDS : secs < 1 ? 1 : (uint32_t)secs;
    snprintf(g_sample_label, sizeof g_sample_label, "%s", label ? label : "");
    g_sample_tid = GetCurrentThreadId();
    g_sample_summary[0] = 0;
    InterlockedExchange(&g_sample_stop, 0);
    HANDLE t = CreateThread(nullptr, 0, &sampleThread, nullptr, 0, nullptr);
    if (!t) {
        InterlockedExchange(&g_sample_running, 0);
        return "cannot start a thread";
    }
    SetThreadPriority(t, THREAD_PRIORITY_HIGHEST); // keep the 1 ms pace while the game runs
    CloseHandle(t);
    return nullptr;
}

const char *sampleResult() { return g_sample_running || !g_sample_summary[0] ? nullptr : g_sample_summary; }
#endif // DP_DIAG

// --- Lua -----------------------------------------------------------------------------------------------

int pushStarted(lua_State L, const char *why) {
    if (!why) {
        lua::pushnumber(L, 1);
        return 1;
    }
    lua::pushnil(L);
    lua::pushstring(L, why);
    return 2;
}

int pushResult(lua_State L, const char *r) {
    if (r) lua::pushstring(L, r);
    else lua::pushnil(L);
    return 1;
}

// DucielPerf_HookMap(): starts the scan; true, or nil and a reason.
int __fastcall luaHookMap(lua_State L) { return pushStarted(L, startHooks()); }

// DucielPerf_GetHookMap(): nil while running (or never run), else the summary line.
int __fastcall luaGetHookMap(lua_State L) { return pushResult(L, hooksResult()); }

#ifdef DP_DIAG
// DucielPerf_ModuleSample(seconds [, label]): starts sampling the calling
// (main) thread; 0 stops a running one early. true, or nil and a reason.
int __fastcall luaModuleSample(lua_State L) {
    const char *label = lua::isstring(L, 2) ? lua::tostring(L, 2) : "";
    return pushStarted(L, startSample(lua::tonumber(L, 1), label));
}

// DucielPerf_GetModuleSample(): as DucielPerf_GetHookMap.
int __fastcall luaGetModuleSample(lua_State L) { return pushResult(L, sampleResult()); }
#endif // DP_DIAG

} // namespace

#ifdef DP_TEST
const char *hookMapTestStartHooks() { return startHooks(); }
const char *hookMapTestHooksResult() { return hooksResult(); }
#ifdef DP_DIAG
const char *hookMapTestStartSample(double secs, const char *label) { return startSample(secs, label); }
const char *hookMapTestSampleResult() { return sampleResult(); }
#endif
#else
#ifdef DP_DIAG
// The replay benchmark starts a sample over its window (netplay_modsample=1).
const char *moduleSampleStart(double secs, const char *label) { return startSample(secs, label); }
const char *moduleSampleResult() { return sampleResult(); } // callprobe
#endif

void registerHookMapLua() {
    lua::registerFunction("DucielPerf_HookMap", &luaHookMap);
    lua::registerFunction("DucielPerf_GetHookMap", &luaGetHookMap);
#ifdef DP_DIAG
    lua::registerFunction("DucielPerf_ModuleSample", &luaModuleSample);
    lua::registerFunction("DucielPerf_GetModuleSample", &luaGetModuleSample);
#endif
}
#endif

} // namespace perf
