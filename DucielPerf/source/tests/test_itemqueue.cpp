// Tests for the guard of the deferred item queue of OctoWoW's WoW.exe (src/modules/itemqueue.cpp).
//
// The queue's own machine code runs: its three functions (the bytes of itemqueue_core.h) are put
// at their addresses, 0xD08000.., with the client functions they call replaced by ours (the
// object lookup 0x468460, the look rebuild 0x5DEE30, the main loop's poll 0x4245B0, the end of
// the object manager 0x467700). Each scenario runs without the guard first, to show the bug, then
// with the module installed as in the game. When WoW.exe is there (WOW_EXE or
// D:/OctoWoW/WoW.exe), its bytes are compared too.
//
// The addresses must be free: the test runs itself again as a child with the range reserved, as
// tests/test_camclock.cpp does.
#include <windows.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

// The client's image is at 0x400000, not this program.
#include "../src/core/core.h"
#include "../src/modules/itemqueue_core.h"
#include "../src/modules/modules.h"
#include "../src/modules/prologue_core.h"

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-88s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

constexpr uint32_t IMAGE = 0x400000, IMAGE_SIZE = 0x926000; // SizeOfImage of that WoW.exe
constexpr uint32_t RESERVE = 0x92B000;

static int runAsChild() {
    char self[MAX_PATH], child[MAX_PATH];
    GetModuleFileNameA(nullptr, self, sizeof self);
    snprintf(child, sizeof child, "%s.child.exe", self);
    {
        FILE *f = fopen(self, "rb");
        if (!f) return printf("  cannot read %s\n", self), 1;
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        uint8_t *d = (uint8_t *)malloc(n);
        size_t got = fread(d, 1, n, f);
        fclose(f);
        uint32_t pe = *(uint32_t *)(d + 0x3C);
        *(uint16_t *)(d + pe + 24 + 70) &= (uint16_t) ~(0x40 | 0x20); // no ASLR: the low addresses stay free
        f = fopen(child, "wb");
        if (!f || fwrite(d, 1, got, f) != got) return printf("  cannot write %s\n", child), 1;
        fclose(f);
        free(d);
    }
    SetEnvironmentVariableA("ITEMQUEUE_CHILD", "1");
    STARTUPINFOA si = {sizeof si};
    PROCESS_INFORMATION pi;
    if (!CreateProcessA(child, GetCommandLineA(), nullptr, nullptr, TRUE, CREATE_SUSPENDED, nullptr, nullptr, &si, &pi))
        return printf("  CreateProcess failed (%lu)\n", GetLastError()), 1;
    VirtualAllocEx(pi.hProcess, (void *)(uintptr_t)IMAGE, RESERVE, MEM_RESERVE, PAGE_NOACCESS);
    ResumeThread(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    return (int)code;
}

// --- What the module asks of the DLL's core ----------------------------------------------------

static char g_log[4][300];
static int g_logs;
void log_write(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_log[g_logs++ & 3], sizeof g_log[0], fmt, ap);
    va_end(ap);
}
static const char *lastLog() { return g_logs ? g_log[(g_logs - 1) & 3] : ""; }
static int g_writes;
void patch_bytes(uintptr_t target, const void *bytes, size_t len) {
    memcpy((void *)target, bytes, len);
    g_writes++;
}
static void jmpTo(uintptr_t at, const void *fn) {
    uint8_t *p = (uint8_t *)at;
    p[0] = 0xE9;
    int32_t rel = (int32_t)((uintptr_t)fn - (at + 5));
    memcpy(p + 1, &rel, 4);
}
static void __cdecl managerFree();
bool hook_create(uintptr_t target, void *detour, void **original, const char *) {
    if (target != itemqueue::ADDR_MANAGER_FREE) return false;
    jmpTo(target, detour);
    *original = (void *)&managerFree;
    g_writes++;
    return true;
}

// The module reads WoW.exe's image through GetModuleHandleA(nullptr).
static HMODULE clientImage() { return (HMODULE)(uintptr_t)IMAGE; }
#define GetModuleHandleA(x) clientImage()
#include "../src/modules/itemqueue.cpp"
#undef GetModuleHandleA

// --- The client around the queue ---------------------------------------------------------------

using namespace itemqueue;
static uint32_t &dw(uintptr_t at) { return *(uint32_t *)at; }

struct Player { // the object's fields the queue's code reads
    uint32_t pad0[2];
    uint32_t *desc; // +8: GUID first
    uint8_t pad1[0xE68 - 12];
    uint32_t *fields; // +0xE68: where the visible items' offsets count from
    uint32_t d[2];
    uint32_t items[19 * 12];
};
static_assert(offsetof(Player, fields) == 0xE68, "layout");

static std::vector<Player *> g_world; // the objects of the present manager
static Player g_p[3], g_other;
static int g_lookups_without_manager, g_polls, g_manager;
struct Rebuild {
    Player *p;
    uint32_t field, old0, now0, flag;
};
static std::vector<Rebuild> g_rebuilds;
static void (*g_poll)();
static void (*g_in_rebuild)();

static void *__fastcall lookup(uint32_t, const char *, uint32_t lo, uint32_t hi, uint32_t) {
    if (!dw(ADDR_MANAGER)) return g_lookups_without_manager++, nullptr; // the client reads 0x24 there: ERROR #132
    for (Player *p : g_world)
        if (p->d[0] == lo && p->d[1] == hi) return p;
    return nullptr;
}
static void __fastcall rebuild(Player *p, int, uint32_t field, const uint32_t *old) {
    g_rebuilds.push_back({p, field, old[0], p->items[field / 4], dw(ADDR_FLUSHING)});
    if (g_in_rebuild) {
        void (*f)() = g_in_rebuild;
        g_in_rebuild = nullptr;
        f();
    }
}
static void __stdcall poll(uint32_t) {
    g_polls++;
    if (g_poll) g_poll();
}
static void __cdecl managerFree() { dw(ADDR_MANAGER) = 0, g_world.clear(); }

static void newWorld(std::initializer_list<Player *> players) {
    dw(ADDR_MANAGER) = 0x1B02EE08 + 16 * ++g_manager;
    g_world = players;
}
static void initPlayer(Player &p, uint32_t lo) {
    memset(&p, 0, sizeof p);
    p.desc = p.d, p.d[0] = lo, p.fields = p.items;
}

// A client with the queue, not guarded.
static void client() {
    memset((void *)ADDR_ENQUEUE, 0, ADDR_END - ADDR_ENQUEUE);
    memcpy((void *)ADDR_ENQUEUE, k_enqueue, sizeof k_enqueue);
    memcpy((void *)ADDR_WRAPPER, k_wrapper, sizeof k_wrapper);
    memcpy((void *)ADDR_FLUSH, k_flush, sizeof k_flush);
    uint8_t *site = (uint8_t *)SITE_POLL;
    site[0] = 0xE8;
    int32_t rel = (int32_t)(ADDR_WRAPPER - (SITE_POLL + 5));
    memcpy(site + 1, &rel, 4);
    jmpTo(ADDR_POLL, (void *)&poll);
    jmpTo(0x468460, (void *)&lookup);
    jmpTo(0x5DEE30, (void *)&rebuild);
    memcpy((void *)ADDR_MANAGER_FREE, k_manager_free, sizeof k_manager_free);
    g_flush_orig = ADDR_FLUSH;
    o_manager_free = nullptr;
    g_stats = {};
    g_logged = 0, g_logs = 0, g_writes = 0;
    g_lookups_without_manager = g_polls = 0;
    g_rebuilds.clear();
    g_poll = g_in_rebuild = nullptr;
    for (int i = 0; i < 3; i++) initPlayer(g_p[i], 0x3B9C5200 + i);
    initPlayer(g_other, 0x3B9C5200); // the same player, seen in the next world
    newWorld({&g_p[0], &g_p[1], &g_p[2]});
}
// The module installed, or (off) the end of the manager reachable without it.
static bool setUp(bool guarded) {
    client();
    if (guarded) return itemqueue::install();
    jmpTo(ADDR_MANAGER_FREE, (void *)&managerFree);
    return true;
}

typedef void(__fastcall *EnqueueFn)(Player *, int, uint32_t field, const uint32_t *old);
static void wear(Player &p, int slot, uint32_t item) { // the update handler: new fields, then the callback
    uint32_t old[12];
    memcpy(old, p.items + slot * 12, sizeof old);
    p.items[slot * 12] = item;
    ((EnqueueFn)ADDR_ENQUEUE)(&p, 0, (uint32_t)slot * 48, old);
}
static void loopTurn() { // the main loop's call at 0x42101D
    uintptr_t fn = callsite::callTarget((const uint8_t *)SITE_POLL, SITE_POLL);
    ((void(__stdcall *)(uint32_t))fn)(0);
}
static void leaveWorld() { ((void(__cdecl *)())ADDR_MANAGER_FREE)(); }

static void scenarios(bool on) {
    const char *who = on ? "guard" : "without";
    char t[160];
    auto say = [&](const char *s, bool ok) { snprintf(t, sizeof t, "%-8s %s", who, s), check(t, ok); };

    say("installed", setUp(on));
    wear(g_p[0], 0, 100), wear(g_p[1], 4, 200), wear(g_p[0], 0, 101);
    say("changes wait in the queue, one entry per player and item", dw(ADDR_COUNT) == 2 && g_rebuilds.empty());
    loopTurn();
    say("the next turn rebuilds both looks, with the item from before the first change",
        g_rebuilds.size() == 2 && g_rebuilds[0].p == &g_p[0] && g_rebuilds[0].old0 == 0 && g_rebuilds[0].now0 == 101 &&
            g_rebuilds[1].p == &g_p[1] && g_rebuilds[1].field == 4 * 48 && g_polls == 1);
    say("  with the flushing flag set, then everything cleared",
        g_rebuilds.size() == 2 && g_rebuilds[0].flag == 1 && !dw(ADDR_FLUSHING) && !dw(ADDR_COUNT));
    g_rebuilds.clear();
    wear(g_p[2], 1, 7), wear(g_p[2], 1, 0);
    loopTurn();
    say("an item put back in the same turn: no rebuild", g_rebuilds.empty() && dw(0xD0880C) == 1);
    wear(g_p[0], 2, 5);
    g_in_rebuild = [] { wear(g_p[1], 3, 6); };
    loopTurn();
    say("a change made by a rebuild is applied at once, not queued",
        g_rebuilds.size() == 2 && g_rebuilds[1].p == &g_p[1] && !dw(ADDR_COUNT) && !dw(ADDR_FLUSHING));
    g_rebuilds.clear();
    g_world.pop_back();
    wear(g_p[2], 0, 9);
    loopTurn();
    say("a player gone since: skipped", g_rebuilds.empty() && !dw(ADDR_COUNT));
    for (uint32_t i = 0; i < 1025; i++) {
        g_p[0].d[0] = 0x10000 + i;
        wear(g_p[0], 0, 1000 + i);
    }
    say("a full queue (1024): the next change is applied at once", dw(ADDR_COUNT) == 1024 && g_rebuilds.size() == 1);
    g_p[0].d[0] = 0x3B9C5200;
    loopTurn();
    say("  and the queue empties", !dw(ADDR_COUNT));

    // The crash: the change comes with the messages of one turn, and the next turn's events
    // take the client out of the world before the flush.
    setUp(on);
    wear(g_p[1], 0, 300);
    g_poll = leaveWorld;
    loopTurn();
    g_poll = nullptr;
    if (on) {
        say("world left with an entry in the queue: no lookup without a manager", g_lookups_without_manager == 0);
        say("  the queue is empty, the flag clear, the log says so",
            !dw(ADDR_COUNT) && !dw(ADDR_FLUSHING) && g_stats.leave_dropped == 1 && strstr(lastLog(), "dropped"));
    } else {
        say("world left with an entry in the queue: looked up without a manager (the crash)",
            g_lookups_without_manager == 1);
    }
    // An entry that comes once the manager is gone (or a manager ended some other way).
    setUp(on);
    wear(g_p[1], 0, 300), wear(g_p[2], 0, 300);
    dw(ADDR_MANAGER) = 0;
    loopTurn();
    say(on ? "entries found without a manager: dropped by the flush" : "entries found without a manager: the crash",
        on ? g_lookups_without_manager == 0 && !dw(ADDR_COUNT) && g_stats.flush_dropped == 2
           : g_lookups_without_manager == 2);

    // A world change: the old manager ends and the new one is made in the same turn.
    setUp(on);
    wear(g_p[0], 0, 400);
    g_other.items[0] = 400; // worn there too: not what the entry has as the old item
    g_poll = [] { leaveWorld(), newWorld({&g_other}); };
    loopTurn();
    g_poll = nullptr;
    say(on ? "world changed: the old world's entry is not applied in the new one"
           : "world changed: the old world's entry is applied in the new one",
        g_rebuilds.size() == (on ? 0u : 1u) && !dw(ADDR_COUNT));
    g_rebuilds.clear();
    wear(g_other, 0, 1);
    loopTurn();
    say("  and the new world's changes are", g_rebuilds.size() == 1 && g_rebuilds[0].p == &g_other);
}

static void inactive() {
    client();
    const int32_t rel = (int32_t)(ADDR_POLL - (SITE_POLL + 5));
    memcpy((void *)(SITE_POLL + 1), &rel, 4);
    memset((void *)ADDR_ENQUEUE, 0, 0x1000);
    check("a WoW.exe without the queue: nothing written, the log says so",
          !itemqueue::install() && g_writes == 0 && strstr(lastLog(), "no deferred item queue"));
    const uintptr_t at[] = {ADDR_ENQUEUE + 70, ADDR_WRAPPER + 13, ADDR_FLUSH + 30, ADDR_MANAGER_FREE + 5, SITE_POLL + 1};
    bool ok = true;
    for (uintptr_t a : at) {
        client();
        *(uint8_t *)a ^= 1;
        ok &= !itemqueue::install() && g_writes == 0 && strstr(lastLog(), "stays inactive");
    }
    check("one byte changed in any of the checked parts: nothing written, the log says so", ok);
    client();
    dw(IMAGE + 0x80 + 0x50) = 0x906000; // SizeOfImage before the queue's data ends
    check("a smaller image: nothing written, the log says so",
          !itemqueue::install() && g_writes == 0 && strstr(lastLog(), "stays inactive"));
    dw(IMAGE + 0x80 + 0x50) = IMAGE_SIZE;
    client();
    itemqueue::install();
    itemqueue::remove();
    check("removed: the wrapper calls the client's flush again", !memcmp((void *)ADDR_WRAPPER, k_wrapper, sizeof k_wrapper));
}

// The real WoW.exe's bytes, from the file.
static void realClient() {
    const char *path = getenv("WOW_EXE") ? getenv("WOW_EXE") : "D:/OctoWoW/WoW.exe";
    FILE *f = fopen(path, "rb");
    if (!f) return (void)printf("  WoW.exe not found: its bytes are not compared (skipped)\n");
    fseek(f, 0, SEEK_END);
    std::vector<uint8_t> d((size_t)ftell(f));
    fseek(f, 0, SEEK_SET);
    bool got = fread(d.data(), 1, d.size(), f) == d.size();
    fclose(f);
    if (!got) return check("WoW.exe read", false);
    const uint32_t pe = *(uint32_t *)&d[0x3C], size = *(uint32_t *)&d[pe + 0x50];
    const uint16_t ns = *(uint16_t *)&d[pe + 6], osz = *(uint16_t *)&d[pe + 20];
    auto read = [&](uintptr_t at, void *buf, size_t n) {
        memset(buf, 0, n);
        for (int i = 0; i < ns; i++) {
            const uint8_t *s = &d[pe + 24 + osz + 40 * i];
            uint32_t rva = *(uint32_t *)(s + 12), raw = *(uint32_t *)(s + 16), off = *(uint32_t *)(s + 20);
            uint32_t r = (uint32_t)at - IMAGE;
            if (r >= rva && r + n <= rva + raw) memcpy(buf, &d[off + r - rva], n);
        }
    };
    const char *what;
    State s = itemqueue::check([&](uintptr_t at, size_t n) { return at + n <= IMAGE + size; }, read, &what);
    printf("  %s: %s%s\n", path, s == PRESENT ? "the queue, as expected" : s == ABSENT ? "no queue" : "different: ", what);
    check("WoW.exe: the queue's code is the expected one, or there is none", s != DIFFERENT);
    uint8_t b[sizeof k_manager_free];
    read(ADDR_MANAGER_FREE, b, sizeof b);
    check("WoW.exe: the object manager's end is the expected code", !memcmp(b, k_manager_free, sizeof b));
}

static LONG WINAPI onException(EXCEPTION_POINTERS *x) {
    printf("  exception %08lX at %08lX\n", x->ExceptionRecord->ExceptionCode, (unsigned long)x->ContextRecord->Eip);
    ExitProcess(3);
}

int main() {
    if (!getenv("ITEMQUEUE_CHILD")) {
        fflush(stdout);
        return runAsChild();
    }
    setvbuf(stdout, nullptr, _IONBF, 0);
    AddVectoredExceptionHandler(1, &onException);
    printf("itemqueue: the deferred item queue of OctoWoW's WoW.exe, and its guard\n");
    VirtualFree((void *)(uintptr_t)IMAGE, 0, MEM_RELEASE); // the parent's reservation
    if (VirtualAlloc((void *)(uintptr_t)IMAGE, RESERVE, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE) !=
        (void *)(uintptr_t)IMAGE) {
        printf("  could not map 0x400000 (%lu)\nitemqueue: FAILED\n", GetLastError());
        return 1;
    }
    dw(IMAGE + 0x3C) = 0x80;
    dw(IMAGE + 0x80 + 0x50) = IMAGE_SIZE;
    scenarios(false);
    scenarios(true);
    inactive();
    realClient();
    printf(g_failures ? "itemqueue: %d FAILED\n" : "itemqueue: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
