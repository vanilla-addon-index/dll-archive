// Test for nampower's pointer checks (np_ptrcheck, 1.2): src/modules/perf_ptrcheck.cpp itself,
// with stubbed core services, redirecting the import of
//   1. an image built here with nampower 5.0.2's headers, its IsReadableMemory (machine code of
//      ptrcheck_core.h, relocated) and its import slot;
//   2. a copy of the installed nampower.dll (NAMPOWER_DLL, else D:/OctoWoW/dll/nampower.dll),
//      mapped by Windows as a DLL but not run (no DllMain, imports filled in here); skipped when
//      absent or another version.
// Every answer is compared with the one nampower gives with the setting off (VirtualQuery).
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "../src/core/core.h"
#include "../src/modules/framestats.h"
#include "../src/modules/perf.h"
#include "../src/modules/ptrcheck_core.h"

// --- Stand-ins ----------------------------------------------------------------------------
static char g_log[4096];
static int g_setting = 1;
void log_write(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    size_t n = strlen(g_log);
    vsnprintf(g_log + n, sizeof g_log - n, fmt, a);
    strncat(g_log, "\n", sizeof g_log - strlen(g_log) - 1);
    va_end(a);
}
int config_int(const char *key, int def) { return strcmp(key, "np_ptrcheck") == 0 ? g_setting : def; }
void patch_bytes(uintptr_t target, const void *bytes, size_t len) {
    DWORD old;
    if (!VirtualProtect((LPVOID)target, len, PAGE_READWRITE, &old)) return;
    memcpy((void *)target, bytes, len);
    VirtualProtect((LPVOID)target, len, old, &old);
}
namespace infolog {
void event(const char *, ...) {}
}
namespace fstats {
volatile bool g_counting;
volatile DWORD g_main_tid;
const char *const k_counter_names[COUNTER_COUNT] = {};
static uint32_t g_checks, g_fast;
void end(Counter c, int64_t t0, uint64_t) { if (t0 && c == NP_PTR_CHECK) g_checks++; }
void add(Counter c, uint32_t calls, uint64_t, int64_t) { if (g_counting && c == NP_PTR_FAST) g_fast += calls; }
}

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-84s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

typedef bool(__cdecl *IsReadableFn)(const void *, size_t);
static IsReadableFn g_fn;

// The check with the setting on and off; `same` is cleared when they differ.
static bool g_same = true;
static bool readable(const void *p, size_t n) {
    perf::g_sw_ptrcheck.on = true;
    bool a = g_fn(p, n);
    perf::g_sw_ptrcheck.on = false;
    bool b = g_fn(p, n);
    perf::g_sw_ptrcheck.on = true;
    if (a != b) g_same = false;
    return a;
}
// The setting on: was VirtualQuery left out for this check?
static bool fastAnswer(const void *p, size_t n) {
    uint32_t c = fstats::g_checks, f = fstats::g_fast;
    g_fn(p, n);
    return fstats::g_checks > c && fstats::g_checks - c == fstats::g_fast - f;
}

static void cases() {
    char *p = (char *)VirtualAlloc(nullptr, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    DWORD old;
    check("never touched page: readable, through VirtualQuery", readable(p, 4) && !fastAnswer(p, 4));
    memset(p, 1, 0x10000);
    check("read-write page in memory: readable, without VirtualQuery", readable(p + 0x123, 4) && fastAnswer(p + 0x123, 4));
    check("null pointer, size 0: refused", !readable(nullptr, 4) && !readable(p, 0));
    check("addresses outside the process: refused", !readable((void *)8, 4) && !readable((void *)0xFFFFFFF0, 4) &&
                                                         !readable((void *)0xFFFF0000, 4));
    static const DWORD k_ok[] = {PAGE_READONLY, PAGE_READWRITE, PAGE_EXECUTE_READ, PAGE_EXECUTE_READWRITE};
    bool ok = true;
    for (DWORD pr : k_ok) {
        VirtualProtect(p, 0x1000, pr, &old);
        ok &= readable(p, 20) && *(volatile char *)p == 1 && readable(p, 20);
    }
    check("protection changed to read-only, execute-read, ...: readable", ok);
    VirtualProtect(p, 0x1000, PAGE_EXECUTE, &old);
    check("execute only: as VirtualQuery answers, through it", readable(p, 4) && !fastAnswer(p, 4));
    VirtualProtect(p, 0x1000, PAGE_NOACCESS, &old);
    check("answered readable just before, then PAGE_NOACCESS: refused at once", !readable(p, 4));
    VirtualProtect(p, 0x1000, PAGE_READWRITE, &old);
    check("made readable again: readable", readable(p, 4) && *(volatile char *)p == 1);
    VirtualProtect(p, 0x1000, PAGE_READWRITE | PAGE_GUARD, &old);
    MEMORY_BASIC_INFORMATION m;
    bool guard = !readable(p, 4);
    VirtualQuery(p, &m, sizeof m);
    check("guard page: refused, and still a guard page afterwards", guard && (m.Protect & PAGE_GUARD));
    VirtualProtect(p, 0x1000, PAGE_READWRITE, &old);

    // Ranges over two pages with different protections (two regions).
    p[0xFFF] = p[0x1000] = 1;
    VirtualProtect(p + 0x1000, 0x1000, PAGE_READONLY, &old);
    check("range over two regions, both readable: readable, without VirtualQuery",
          readable(p + 0xFF0, 20) && fastAnswer(p + 0xFF0, 20));
    VirtualProtect(p + 0x1000, 0x1000, PAGE_NOACCESS, &old);
    check("range over two regions, the second not readable: refused", !readable(p + 0xFF0, 20));
    check("range ending at that border: readable", readable(p + 0xFEC, 20));
    check("range starting in the unreadable region: refused", !readable(p + 0x1FF0, 20));
    VirtualProtect(p + 0x1000, 0x1000, PAGE_READWRITE, &old);
    VirtualFree(p + 0x1000, 0x1000, MEM_DECOMMIT);
    check("range into a decommitted page: refused", !readable(p + 0xFF0, 20) && !readable(p + 0x1000, 4));
    check("range before and after it: readable", readable(p, 0x1000) && readable(p + 0x2000, 0xE000));
    check("range over it: refused", !readable(p, 0x10000));

    bool before = fastAnswer(p + 0x2000, 4);
    VirtualFree(p, 0, MEM_RELEASE);
    check("answered readable just before, then the region freed: refused at once", before && !readable(p + 0x2000, 4));
    char *q = (char *)VirtualAlloc(p, 0x10000, MEM_RESERVE, PAGE_READWRITE);
    check("reserved, not committed: refused", q && !readable(q, 4));
    VirtualFree(q, 0, MEM_RELEASE);

    HANDLE map = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 0x2000, nullptr);
    char *v = (char *)MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    v[0] = 1;
    bool mapped = readable(v, 4);
    UnmapViewOfFile(v);
    check("file mapping: readable, refused once unmapped", mapped && !readable(v, 4));
    CloseHandle(map);

    static const char k_rdata[] = "constant of this program";
    check("a DLL's or the program's own constants (a vtable): readable, without VirtualQuery",
          readable(k_rdata, 20) && k_rdata[0] == 'c' && fastAnswer(k_rdata, 20));

    // Page trimmed from the working set (Windows short of memory): not in memory, not lost.
    char *t = (char *)VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    t[0] = 1;
    VirtualUnlock(t, 0x1000); // not locked: removes the page from the working set
    check("page out of the working set: readable, through VirtualQuery", !fastAnswer(t, 4) && readable(t, 4));
    VirtualFree(t, 0, MEM_RELEASE);
    check("same answers as VirtualQuery in every case above", g_same);

    // Random states over 64 pages: 40,000 changes and checks.
    g_same = true;
    const int N = 64;
    char *a = (char *)VirtualAlloc(nullptr, N * 0x1000, MEM_RESERVE, PAGE_READWRITE);
    uint32_t r = 12345, yes = 0, no = 0, fast0 = fstats::g_fast;
    auto rnd = [&](uint32_t n) { r = r * 1103515245u + 12345u; return (r >> 8) % n; };
    static const DWORD k_prot[] = {PAGE_READWRITE, PAGE_READONLY, PAGE_NOACCESS, PAGE_EXECUTE_READWRITE,
                                   PAGE_READWRITE | PAGE_GUARD, PAGE_EXECUTE_READ, PAGE_EXECUTE, PAGE_READWRITE};
    for (int i = 0; i < 40000; i++) {
        char *pg = a + rnd(N) * 0x1000;
        switch (rnd(4)) {
        case 0: VirtualAlloc(pg, 0x1000, MEM_COMMIT, PAGE_READWRITE); break;
        case 1: if (rnd(3) == 0) VirtualFree(pg, 0x1000, MEM_DECOMMIT); break;
        case 2: VirtualProtect(pg, 0x1000, k_prot[rnd(8)], &old); break;
        default:
            if (VirtualQuery(pg, &m, sizeof m) && m.State == MEM_COMMIT && m.Protect == PAGE_READWRITE) *pg = 1;
        }
        uint32_t off = rnd(N * 0x1000), len = 1 + rnd(0x2800);
        if (off + len > N * 0x1000u) len = N * 0x1000u - off;
        (readable(a + off, len) ? yes : no)++;
        (readable(pg, 20) ? yes : no)++;
    }
    printf("  random: %u readable, %u refused, %u pages answered without VirtualQuery\n", yes, no, fstats::g_fast - fast0);
    check("40,000 random page states: the same answers as VirtualQuery", g_same && yes > 1000 && no > 1000 &&
                                                                              fstats::g_fast - fast0 > 1000);
    VirtualFree(a, 0, MEM_RELEASE);
}

static bool __cdecl protectedRead(const void *p, size_t n) { // for comparison: copies through the kernel, which
    char b[32];                                              // refuses bad addresses (but uses up a guard page)
    SIZE_T got;
    return ReadProcessMemory(GetCurrentProcess(), p, b, n, &got) && got == n;
}

static void costs() {
    const bool counting = fstats::g_counting;
    fstats::g_counting = false;
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    printf("  one check, microseconds (best of 5):   off (VirtualQuery)      on    ReadProcessMemory\n");
    double worst_on = 0, off16 = 0;
    static const uint32_t k_kb[] = {4, 64, 1024, 4096, 16384, 65536};
    for (uint32_t kb : k_kb) {
        char *p = (char *)VirtualAlloc(nullptr, kb * 1024, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!p) break;
        for (uint32_t i = 0; i < kb * 1024; i += 4096) p[i] = 1;
        double best[3] = {1e9, 1e9, 1e9};
        for (int round = 0; round < 5; round++)
            for (int mode = 0; mode < 3; mode++) {
                const int n = mode == 0 && kb > 1024 ? 100 : 2000;
                perf::g_sw_ptrcheck.on = mode == 1;
                IsReadableFn fn = mode == 2 ? &protectedRead : g_fn;
                QueryPerformanceCounter(&t0);
                for (int i = 0; i < n; i++) fn(p + 64, 4);
                QueryPerformanceCounter(&t1);
                double us = (t1.QuadPart - t0.QuadPart) * 1e6 / f.QuadPart / n;
                if (us < best[mode]) best[mode] = us;
            }
        printf("    in a region of %6u KB  %18.2f  %14.2f  %14.2f\n", kb, best[0], best[1], best[2]);
        if (best[1] > worst_on) worst_on = best[1];
        if (kb == 16384) off16 = best[0];
        VirtualFree(p, 0, MEM_RELEASE);
    }
    perf::g_sw_ptrcheck.on = true;
    fstats::g_counting = counting;
    check("in a 16 MB region, the check costs less than a tenth of VirtualQuery's", worst_on * 10 < off16);
}

// Installs on `base` (found as nampower.dll by the module under test) and runs everything.
static void runOn(HMODULE base, const ptrcheck::Build &b, bool real_module) {
    g_fn = (IsReadableFn)((uint8_t *)base + b.fn);
    check("np_ptrcheck on: installed, the import redirected",
          perf::installPtrCheck() && *(uintptr_t *)((uint8_t *)base + b.iat) != (uintptr_t)&VirtualQuery);
    cases();
    if (real_module) costs();
    perf::ptrCheckRemove();
    check("removed: the import is VirtualQuery again",
          *(uintptr_t *)((uint8_t *)base + b.iat) ==
              (uintptr_t)GetProcAddress(GetModuleHandleA("kernel32.dll"), "VirtualQuery"));
}

static void fillImport(uint8_t *base, const ptrcheck::Build &b) {
    uintptr_t vq = (uintptr_t)GetProcAddress(GetModuleHandleA("kernel32.dll"), "VirtualQuery");
    patch_bytes((uintptr_t)(base + b.iat), &vq, 4);
}

// A DLL file with nampower 5.0.2's link time, image size, IsReadableMemory and (at 0x1F800) a second
// VirtualQuery call, as its MinHook has.
static uint32_t secondCall(const ptrcheck::Build &) { return 0x1F800; }
static bool writeImage(const char *path, const ptrcheck::Build &b) {
    static uint8_t f[0x80000];
    memset(f, 0, sizeof f);
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)f;
    dos->e_magic = IMAGE_DOS_SIGNATURE;
    dos->e_lfanew = 0x80;
    IMAGE_NT_HEADERS32 *nt = (IMAGE_NT_HEADERS32 *)(f + 0x80);
    nt->Signature = IMAGE_NT_SIGNATURE;
    nt->FileHeader.Machine = IMAGE_FILE_MACHINE_I386;
    nt->FileHeader.NumberOfSections = 2;
    nt->FileHeader.TimeDateStamp = b.link_time;
    nt->FileHeader.SizeOfOptionalHeader = sizeof nt->OptionalHeader;
    nt->FileHeader.Characteristics = IMAGE_FILE_EXECUTABLE_IMAGE | IMAGE_FILE_32BIT_MACHINE | IMAGE_FILE_DLL;
    IMAGE_OPTIONAL_HEADER32 &o = nt->OptionalHeader;
    o.Magic = IMAGE_NT_OPTIONAL_HDR32_MAGIC;
    o.ImageBase = b.preferred;
    o.SectionAlignment = o.FileAlignment = 0x1000;
    o.MajorSubsystemVersion = o.MajorOperatingSystemVersion = 6;
    o.SizeOfImage = b.image_size;
    o.SizeOfHeaders = 0x1000;
    o.Subsystem = IMAGE_SUBSYSTEM_WINDOWS_GUI;
    o.DllCharacteristics = IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE;
    o.NumberOfRvaAndSizes = 16;
    o.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC] = {0x7C000, 16};
    IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    memcpy(s[0].Name, ".text", 5);
    s[0].VirtualAddress = s[0].PointerToRawData = 0x1000;
    s[0].Misc.VirtualSize = s[0].SizeOfRawData = 0x45000;
    s[0].Characteristics = IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ;
    memcpy(s[1].Name, ".rdata", 6);
    s[1].VirtualAddress = s[1].PointerToRawData = 0x46000;
    s[1].Misc.VirtualSize = s[1].SizeOfRawData = 0x3A000;
    s[1].Characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ;
    memcpy(f + b.fn, ptrcheck::k_fn, sizeof ptrcheck::k_fn);
    const uint32_t c = secondCall(b);
    // push 1Ch; push [esp+0Ch]; push [esp+0Ch]; call [slot]; ret  (cdecl: addr, out)
    static const uint8_t code[] = {0x6A, 0x1C, 0xFF, 0x74, 0x24, 0x0C, 0xFF, 0x74, 0x24, 0x0C, 0xFF, 0x15, 0, 0, 0, 0, 0xC3};
    memcpy(f + c, code, sizeof code);
    *(uint32_t *)(f + c + 12) = b.preferred + b.iat;
    // One relocation block per page: IsReadableMemory's operand, the second call's.
    uint32_t r1 = b.fn + b.iat_operand, r2 = c + 12;
    uint32_t *rel = (uint32_t *)(f + 0x7C000);
    rel[0] = r1 & ~0xFFFu, rel[1] = 10, *(uint16_t *)&rel[2] = (uint16_t)(0x3000 | (r1 & 0xFFF));
    uint8_t *n2 = f + 0x7C000 + 10;
    uint32_t h[2] = {r2 & ~0xFFFu, 10};
    uint16_t e = (uint16_t)(0x3000 | (r2 & 0xFFF));
    memcpy(n2, h, 8), memcpy(n2 + 8, &e, 2);
    o.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC].Size = 20;
    HANDLE fh = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD w = 0;
    bool ok = fh != INVALID_HANDLE_VALUE && WriteFile(fh, f, sizeof f, &w, nullptr) && w == sizeof f;
    if (fh != INVALID_HANDLE_VALUE) CloseHandle(fh);
    return ok;
}

int main() {
    printf("test_ptrcheck\n");
    const ptrcheck::Build &b = ptrcheck::k_builds[0];
    fstats::g_main_tid = timing::threadId();
    fstats::g_counting = true;

    char dir[MAX_PATH], path[MAX_PATH];
    GetTempPathA(MAX_PATH, dir);
    snprintf(dir + strlen(dir), 64, "dp_ptrcheck_%lu", GetCurrentProcessId());
    CreateDirectoryA(dir, nullptr);
    snprintf(path, sizeof path, "%s\\nampower.dll", dir);

    printf(" nampower absent, or another version\n");
    check("nampower.dll not loaded: nothing installed, nothing logged", !perf::installPtrCheck() && !g_log[0]);
    perf::ptrCheckOnSceneEnd();
    perf::ptrCheckRemove();
    perf::ptrCheckLog("the test");
    check("still none at the first frame: the same", !perf::g_sw_ptrcheck.installed && !g_log[0]);

    auto load = [&] { return LoadLibraryExA(path, nullptr, DONT_RESOLVE_DLL_REFERENCES); };
    auto refusedImage = [&](const ptrcheck::Build &as, int alter_code) {
        bool w = writeImage(path, as);
        HMODULE m = w ? load() : nullptr;
        if (!m) return false;
        fillImport((uint8_t *)m, b);
        uint8_t x = 0x90;
        if (alter_code) patch_bytes((uintptr_t)m + b.fn + alter_code, &x, 1);
        uintptr_t slot = *(uintptr_t *)((uint8_t *)m + b.iat);
        g_log[0] = 0;
        bool r = !perf::installPtrCheck() && *(uintptr_t *)((uint8_t *)m + b.iat) == slot && strstr(g_log, "not a known build");
        FreeLibrary(m);
        return r;
    };
    ptrcheck::Build other = b;
    other.link_time++;
    check("another link time: import untouched, the log says so", refusedImage(other, 0));
    check("the same link time, one byte of IsReadableMemory different: the same", refusedImage(b, 70));

    printf(" an image with nampower %s's IsReadableMemory\n", b.name);
    HMODULE m = writeImage(path, b) ? load() : nullptr;
    check("loaded", m != nullptr);
    if (m) {
        uint8_t *base = (uint8_t *)m;
        uintptr_t theirs = (uintptr_t)&GetTickCount;
        patch_bytes((uintptr_t)(base + b.iat), &theirs, 4);
        g_log[0] = 0;
        check("import already redirected by another DLL: left to it",
              !perf::installPtrCheck() && *(uintptr_t *)(base + b.iat) == theirs && strstr(g_log, "already redirected"));
        fillImport(base, b);
        g_setting = -1;
        check("np_ptrcheck=-1: import untouched",
              !perf::installPtrCheck() && *(uintptr_t *)(base + b.iat) == (uintptr_t)GetProcAddress(GetModuleHandleA("kernel32.dll"), "VirtualQuery"));
        g_setting = 0;
        check("np_ptrcheck=0: installed (counted), answers by VirtualQuery",
              perf::installPtrCheck() && !perf::g_sw_ptrcheck.on);
        g_fn = (IsReadableFn)(base + b.fn);
        static char buf[64];
        buf[0] = 1;
        uint32_t c0 = fstats::g_checks, f0 = fstats::g_fast;
        check("  a check is counted, none without VirtualQuery", g_fn(buf, 4) && fstats::g_checks == c0 + 1 && fstats::g_fast == f0);
        perf::ptrCheckRemove();
        g_setting = 1;
        runOn(m, b, false);

        perf::installPtrCheck();
        typedef SIZE_T(__cdecl * SecondFn)(const void *, MEMORY_BASIC_INFORMATION *);
        MEMORY_BASIC_INFORMATION x, y;
        memset(&x, 0, sizeof x), memset(&y, 0, sizeof y);
        char *big = (char *)VirtualAlloc(nullptr, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READ);
        c0 = fstats::g_checks;
        ((SecondFn)(base + secondCall(b)))(big, &x);
        VirtualQuery(big, &y, sizeof y);
        check("nampower's other VirtualQuery call (its MinHook): Windows's whole answer, not counted",
              memcmp(&x, &y, sizeof x) == 0 && x.RegionSize == 0x10000 && fstats::g_checks == c0);
        VirtualFree(big, 0, MEM_RELEASE);
        g_log[0] = 0;
        g_fn(buf, 4);
        perf::ptrCheckLog("the test");
        check("the log line has the checks and those without VirtualQuery", strstr(g_log, "before the test: ") && strstr(g_log, "np_ptrcheck on"));
        perf::ptrCheckRemove();
        FreeLibrary(m);
    }

    const char *src = getenv("NAMPOWER_DLL") ? getenv("NAMPOWER_DLL") : "D:/OctoWoW/dll/nampower.dll";
    if (!CopyFileA(src, path, FALSE)) {
        printf(" %s not found: real DLL skipped\n", src);
    } else if ((m = load()) != nullptr) {
        // nampower loaded after ducielperf: found at the first frame.
        if (!ptrcheck::identify((uint8_t *)m)) {
            printf(" %s is not nampower %s: real DLL skipped\n", src, b.name);
        } else {
            printf(" the real nampower.dll (%s, mapped at %p, not run)\n", b.name, (void *)m);
            fillImport((uint8_t *)m, b);
            runOn(m, b, true);
        }
        FreeLibrary(m);
    }
    DeleteFileA(path);
    if (perf::installPtrCheck(), CopyFileA(src, path, FALSE) && !perf::g_sw_ptrcheck.installed && (m = load()) != nullptr) {
        if (ptrcheck::identify((uint8_t *)m)) {
            fillImport((uint8_t *)m, b);
            perf::ptrCheckOnSceneEnd();
            check("nampower loaded after ducielperf: installed at the first frame", perf::g_sw_ptrcheck.installed);
            perf::ptrCheckRemove();
        }
        FreeLibrary(m);
    }
    DeleteFileA(path);
    RemoveDirectoryA(dir);
    printf(g_failures ? "test_ptrcheck: %d FAILED\n" : "test_ptrcheck: all passed\n", g_failures);
    return g_failures != 0;
}
