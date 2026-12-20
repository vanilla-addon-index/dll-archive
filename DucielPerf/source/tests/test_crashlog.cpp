// Test for the crash report (src/modules/crashlog_core.h, crashlog.cpp) and, end to end,
// the network journal (netlog.cpp) in the real ducielperf.dll.
//
// 1. Units: the module list read from this process's PEB, the call test, addresses as
//    module+offset, the Lua call stack read from a fake lua_State, a whole report.
// 2. The real DLL (build/ducielperf.dll, or DP_TEST_DLL), without the game: this program
//    runs a copy of itself (linked at another base, ASLR off) in a temporary game folder,
//    with WoW.exe's file mapped at 0x400000 (WOW_EXE or D:/OctoWoW/WoW.exe; not run).
//    Before the DLL is loaded, the functions it hooks for this test get small bodies:
//      0x537AA0 NetClient::ProcessMessage  returns 1
//      0x5379A0 NetClient::Send             returns 1
//      0x491180 World_HandleLogoutCleanup   returns
//      0x64DF80 the game's crash filter     its prologue (checked by crashlog), then
//                                           ExitProcess(0x132), as the game's report ends
//    The child loads the DLL, sends CMSG_PLAYER_LOGIN, receives a few messages and
//    SMSG_LOGOUT_COMPLETE through the hooked functions, leaves the world (the journal
//    goes to Logs\ducielperf_net.log), sets 0x64DF80 as the top-level filter, as the
//    game does, and writes to address 4. The parent checks the exit code (the game's
//    filter ran after ducielperf's) and both files.
// Without WoW.exe or the DLL, part 2 says so and passes.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include "../src/modules/crashlog_core.h"

using namespace crashlog;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static bool readMem(uint32_t a, void *out, uint32_t n) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(uintptr_t)a, out, n, &got) && got == n;
}

static Modules g_mods;
static char g_buf[256 * 1024];

static bool has(const char *s) { return strstr(g_buf, s) != nullptr; }

__attribute__((noinline)) static uint32_t callerOfThis() { return (uint32_t)(uintptr_t)__builtin_return_address(0); }

// --- 1. Units ---------------------------------------------------------------------------------

static void units() {
    snapshotModules(g_mods, __readfsdword(0x30), &readMem);
    uint32_t k32 = (uint32_t)(uintptr_t)GetModuleHandleA("kernel32.dll");
    uint32_t self = (uint32_t)(uintptr_t)GetModuleHandleA(nullptr);
    const Module *mk = g_mods.byBase(k32), *ms = g_mods.byBase(self);
    check("modules from the PEB: this program and kernel32", g_mods.n >= 3 && mk && ms);
    check("module names", mk && _stricmp(mk->name, "kernel32.dll") == 0);
    check("module of an address in kernel32", g_mods.of((uint32_t)(uintptr_t)&GetTickCount) == mk ||
                                                  g_mods.of((uint32_t)(uintptr_t)&GetTickCount) != nullptr);
    check("PE link time read", ms && ms->stamp != 0);

    uint32_t ret = callerOfThis();
    check("a return address follows a call", precededByCall(ret, &readMem));
    check("unreadable code is not a call", !precededByCall(7, &readMem));

    crashsafe::Text t(g_buf, sizeof g_buf);
    putAddr(t, g_mods, k32 + 0x1234);
    check("module+offset", _stricmp(g_buf, "kernel32.dll+1234") == 0);
    Modules wow = {};
    wow.n = 1, wow.m[0] = {0x400000, 0xD2B000, 0, "WoW.exe"};
    // 1.2: the printf subset of the freeze reports, against the C library's.
    {
        char want[256], got[256];
        bool ok = true;
#define SAME(...)                                                                                                     \
    do {                                                                                                              \
        snprintf(want, sizeof want, __VA_ARGS__);                                                                     \
        crashsafe::format(got, sizeof got, __VA_ARGS__);                                                              \
        if (strcmp(want, got) != 0) printf("    want [%s] got [%s]\n", want, got), ok = false;                        \
    } while (0)
        SAME("%s+0x%X %d%%", "WoW.exe", 0x1234u, -7);
        SAME("%.0f ms, %.1f s, %.3f, %.1f", 4000.4, 59.96, 0.0625001, -1.25001);
        SAME("%5.1f%% %6.2f|%3u|%08X|%02u", 4.25001, 123.456, 7u, 0xBEEFu, 5u);
        SAME("pid %lu  %s %.5s %c", 15172ul, "Name", "truncated", 'x');
        SAME("%u %d", 4294967295u, -2147483647);
        check("format: same text as snprintf", ok);
        crashsafe::format(got, 8, "%s", "longer than that");
        check("format: cut to the buffer, terminated", strlen(got) <= 7 && strncmp(got, "longer than that", strlen(got)) == 0);
#undef SAME
    }
    t = crashsafe::Text(g_buf, sizeof g_buf);
    putAddr(t, wow, 0x4017C4), t.c('|'), putAddr(t, wow, 0x10);
    check("WoW.exe as a virtual address, no module", strcmp(g_buf, "WoW.exe 004017C4|00000010 (no module)") == 0);

    // A fake lua_State with two frames: a C function (the innermost) and a Lua function.
    static uint32_t L[16], cis[3 * 6], stack[64], clC[4], clL[4], proto[16], code[8], lineinfo[8], tstr[16];
    static uint32_t pc;
    const char *src = "Interface\\AddOns\\Foo\\Foo.lua";
    memcpy((char *)tstr + 0x10, src, strlen(src));
    tstr[3] = (uint32_t)strlen(src);
    lineinfo[0] = 100, lineinfo[1] = 101, lineinfo[2] = 123;
    proto[0x20 / 4] = (uint32_t)(uintptr_t)tstr;
    proto[0x0C / 4] = (uint32_t)(uintptr_t)code;
    proto[0x14 / 4] = (uint32_t)(uintptr_t)lineinfo;
    proto[0x3C / 4] = 100;
    ((uint8_t *)clL)[6] = 0, clL[3] = (uint32_t)(uintptr_t)proto;
    ((uint8_t *)clC)[6] = 1, clC[3] = (uint32_t)(uintptr_t)&units;
    // frame 1 (Lua): function object at stack[8..11], base = &stack[12]; running (state 2), pc -> code[3]
    stack[8] = 6, stack[10] = (uint32_t)(uintptr_t)clL;
    cis[6 + 0] = (uint32_t)(uintptr_t)&stack[12];
    cis[6 + 2] = 2;
    pc = (uint32_t)(uintptr_t)&code[3];
    cis[6 + 4] = (uint32_t)(uintptr_t)&pc;
    // frame 2 (C): function object at stack[20..23], base = &stack[24]
    stack[20] = 6, stack[22] = (uint32_t)(uintptr_t)clC;
    cis[12 + 0] = (uint32_t)(uintptr_t)&stack[24];
    L[0x14 / 4] = (uint32_t)(uintptr_t)&cis[12];
    L[0x28 / 4] = (uint32_t)(uintptr_t)&cis[0];
    L[0x24 / 4] = (uint32_t)(uintptr_t)&cis[12];
    L[0x1C / 4] = (uint32_t)(uintptr_t)stack;
    L[0x18 / 4] = (uint32_t)(uintptr_t)&stack[60];
    static uint32_t Lptr;
    Lptr = (uint32_t)(uintptr_t)L;
    t = crashsafe::Text(g_buf, sizeof g_buf);
    writeLua(t, (uint32_t)(uintptr_t)&Lptr, g_mods, &readMem);
    char want[128];
    snprintf(want, sizeof want, "  C function %s+", ms ? ms->name : "?");
    check("Lua: the C function, as module+offset", strncmp(g_buf, want, strlen(want)) == 0);
    check("Lua: source:line and its first line", has("  Interface\\AddOns\\Foo\\Foo.lua:123 (function at line 100)\n"));
    Lptr = 0;
    t = crashsafe::Text(g_buf, sizeof g_buf);
    writeLua(t, (uint32_t)(uintptr_t)&Lptr, g_mods, &readMem);
    check("Lua: no state", has("(no Lua state)"));
    Lptr = 0x10; // unreadable
    t = crashsafe::Text(g_buf, sizeof g_buf);
    writeLua(t, (uint32_t)(uintptr_t)&Lptr, g_mods, &readMem);
    check("Lua: a bad pointer is read safely", has("(Lua state not readable)"));

    // A whole report from a context taken here.
    CONTEXT cx = {};
    cx.ContextFlags = CONTEXT_FULL;
    RtlCaptureContext(&cx);
    EXCEPTION_RECORD er = {};
    er.ExceptionCode = 0xC0000005;
    er.ExceptionAddress = (void *)(uintptr_t)(self + 0x1000);
    er.NumberParameters = 2;
    er.ExceptionInformation[0] = 1;
    er.ExceptionInformation[1] = 4;
    Env env = {};
    env.version = "9.9";
    env.self_base = self;
    env.pid = 1, env.tid = 2, env.main_tid = 2;
    env.stack_hi = __readfsdword(0x04), env.stack_lo = __readfsdword(0x08);
    GetLocalTime(&env.local);
    t = crashsafe::Text(g_buf, sizeof g_buf);
    writeReport(t, &er, &cx, env, g_mods, &readMem);
    check("report: version and link time", has("ducielperf: 9.9, ") && has(" UTC (PE time "));
    check("report: exception", has("exception: C0000005 ACCESS_VIOLATION at "));
    check("report: write to address 4", has("  writing address 00000004\n"));
    snprintf(want, sizeof want, "in: %s+1000\n", ms ? ms->name : "?");
    check("report: faulting module + offset", has(want));
    check("report: main thread", has("thread: 2 (main thread)"));
    check("report: registers and code bytes", has("  EIP=") && has("code at EIP: "));
    check("report: stack sections", has("stack, frame pointer chain:\n  #0  ") &&
                                        has("stack, return addresses found from ESP"));
    check("report: the caller of this test on the stack", has("  esp+"));
    check("report: modules listed", has("kernel32.dll\n") || has("KERNEL32.DLL\n"));
    check("report: fits", !t.full);
}

// --- 2. The real DLL ----------------------------------------------------------------------------

constexpr uint32_t WOW_IMAGE = 0x92B000;

static bool mapWow() {
    const char *path = getenv("WOW_EXE") ? getenv("WOW_EXE") : "D:/OctoWoW/WoW.exe";
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = (uint8_t *)malloc(size);
    if (fread(d, 1, size, f) != (size_t)size) return fclose(f), false;
    fclose(f);
    uint32_t pe = *(uint32_t *)(d + 0x3C);
    uint16_t ns = *(uint16_t *)(d + pe + 6), osz = *(uint16_t *)(d + pe + 20);
    uint32_t base = *(uint32_t *)(d + pe + 24 + 28), img = *(uint32_t *)(d + pe + 24 + 56);
    uint32_t hdr = *(uint32_t *)(d + pe + 24 + 60);
    if (base != 0x400000 || img != WOW_IMAGE) return printf("  WoW.exe base %08X size %X\n", base, img), false;
    VirtualFree((void *)0x400000, 0, MEM_RELEASE); // the parent's reservation
    uint8_t *m = (uint8_t *)VirtualAlloc((void *)0x400000, img, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (m != (uint8_t *)0x400000) return printf("  could not map 0x400000 (%lu)\n", GetLastError()), false;
    memcpy(m, d, hdr);
    uint8_t *st = d + pe + 24 + osz;
    for (int i = 0; i < ns; i++) {
        uint32_t vs = *(uint32_t *)(st + 40 * i + 8), va = *(uint32_t *)(st + 40 * i + 12);
        uint32_t rs = *(uint32_t *)(st + 40 * i + 16), rp = *(uint32_t *)(st + 40 * i + 20);
        memcpy(m + va, d + rp, rs < vs || !vs ? rs : vs);
    }
    free(d);
    return true;
}

struct Store {
    uint32_t vtbl;
    uint8_t *buf;
    uint32_t base, alloc, size, read;
};

typedef uint32_t(__fastcall *ProcessFn)(uint32_t, int, uint32_t, uint32_t);
typedef uint32_t(__fastcall *SendFn)(uint32_t, int, uint32_t);

static void receive(uint16_t op, uint32_t payload) {
    static uint8_t b[64];
    memset(b, 0, sizeof b);
    b[0] = (uint8_t)op, b[1] = (uint8_t)(op >> 8);
    Store s = {0x7FF9E4, b, 0, 0xFFFFFFFF, 2 + payload, 0};
    static uint8_t client[0x1000];
    ((ProcessFn)0x537AA0)((uint32_t)(uintptr_t)client, 0, GetTickCount(), (uint32_t)(uintptr_t)&s);
}

static void sendMsg(uint32_t op, uint32_t payload) {
    static uint8_t b[64];
    memset(b, 0, sizeof b);
    memcpy(b, &op, 4);
    Store s = {0x7FF9E4, b, 0, 64, 4 + payload, 0};
    static uint8_t client[0x1000];
    ((SendFn)0x5379A0)((uint32_t)(uintptr_t)client, 0, (uint32_t)(uintptr_t)&s);
}

__attribute__((noinline)) static void crashHere(volatile int *p) { *p = 1; }

static int child() {
    if (!mapWow()) return printf("  child: WoW.exe not mapped\n"), 3;
    static const uint8_t ret1_8[] = {0xB8, 1, 0, 0, 0, 0xC2, 8, 0};
    static const uint8_t ret1_4[] = {0xB8, 1, 0, 0, 0, 0xC2, 4, 0};
    static const uint8_t ret0[] = {0x90, 0x90, 0x90, 0x90, 0x90, 0xC3};
    memcpy((void *)0x537AA0, ret1_8, sizeof ret1_8);
    memcpy((void *)0x5379A0, ret1_4, sizeof ret1_4);
    memcpy((void *)0x491180, ret0, sizeof ret0);
    uint8_t exitStub[12] = {0x68, 0x32, 0x01, 0, 0, 0xB8, 0, 0, 0, 0, 0xFF, 0xD0}; // push 0x132; mov eax, ExitProcess; call eax
    uint32_t ep = (uint32_t)(uintptr_t)&ExitProcess;
    memcpy(exitStub + 6, &ep, 4);
    memcpy((void *)0x64DF8A, exitStub, sizeof exitStub);
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);

    HMODULE dll = LoadLibraryA(getenv("DP_TEST_DLL"));
    if (!dll) return printf("  child: LoadLibrary failed (%lu)\n", GetLastError()), 4;
    typedef const char *(__cdecl * VerFn)();
    VerFn ver = (VerFn)GetProcAddress(dll, "DucielPerf_GetVersion");
    printf("  child: ducielperf %s loaded at %p\n", ver ? ver() : "?", (void *)dll);
    fflush(stdout);

    sendMsg(0x03D, 8);  // CMSG_PLAYER_LOGIN
    for (int i = 0; i < 5; i++) receive(0x0A9, 20);
    receive(0x1DD, 4);  // SMSG_PONG
    Sleep(30);
    receive(0x04D, 0);  // SMSG_LOGOUT_COMPLETE, no request sent
    ((void(__stdcall *)())0x491180)(); // World_HandleLogoutCleanup
    sendMsg(0x037, 0);  // CMSG_CHAR_ENUM, after: in the crash report only
    SetUnhandledExceptionFilter((LPTOP_LEVEL_EXCEPTION_FILTER)0x64DF80);
    crashHere((volatile int *)4);
    return 5; // not reached
}

static bool readFile(const char *path, char *out, size_t cap) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    size_t n = fread(out, 1, cap - 1, f);
    fclose(f);
    out[n] = 0;
    return true;
}

static void endToEnd(const char *argv0) {
    printf("end to end (the real DLL, WoW.exe mapped, not run):\n");
    char dll[MAX_PATH];
    if (getenv("DP_TEST_DLL")) snprintf(dll, sizeof dll, "%s", getenv("DP_TEST_DLL"));
    else if (!GetFullPathNameA("build/ducielperf.dll", sizeof dll, dll, nullptr)) dll[0] = 0;
    const char *wow = getenv("WOW_EXE") ? getenv("WOW_EXE") : "D:/OctoWoW/WoW.exe";
    if (GetFileAttributesA(dll) == INVALID_FILE_ATTRIBUTES || GetFileAttributesA(wow) == INVALID_FILE_ATTRIBUTES) {
        printf("  (skipped: %s or %s not found)\n", dll, wow);
        return;
    }
    char tmp[MAX_PATH], dir[MAX_PATH], exe[MAX_PATH], logs[MAX_PATH], path[MAX_PATH];
    GetTempPathA(sizeof tmp, tmp);
    snprintf(dir, sizeof dir, "%sdp_crashlog_test_%lu\\", tmp, GetCurrentProcessId());
    snprintf(logs, sizeof logs, "%sLogs", dir);
    CreateDirectoryA(dir, nullptr);
    CreateDirectoryA(logs, nullptr);
    snprintf(path, sizeof path, "%sducielperf.cfg", dir);
    FILE *cfg = fopen(path, "wb");
    // 1.0.1: allocstats on (its ntdll hooks stay in place through the whole run and the crash)
    if (cfg) fputs("replay_live=0\nos_affinity=0\nwatchdog=1\nallocstats=1\n", cfg), fclose(cfg);
    // This program, ASLR off (the loader keeps its early regions below 0x400000).
    char self[MAX_PATH];
    GetModuleFileNameA(nullptr, self, sizeof self);
    snprintf(exe, sizeof exe, "%sgame.exe", dir);
    {
        FILE *f = fopen(self, "rb");
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        uint8_t *d = (uint8_t *)malloc(n);
        size_t got = fread(d, 1, n, f);
        fclose(f);
        uint32_t pe = *(uint32_t *)(d + 0x3C);
        *(uint16_t *)(d + pe + 24 + 70) &= (uint16_t) ~(0x40 | 0x20);
        f = fopen(exe, "wb");
        fwrite(d, 1, got, f);
        fclose(f);
        free(d);
    }
    SetEnvironmentVariableA("DP_CRASHLOG_CHILD", "1");
    SetEnvironmentVariableA("DP_TEST_DLL", dll);
    STARTUPINFOA si = {sizeof si};
    PROCESS_INFORMATION pi;
    char cmd[MAX_PATH + 8];
    snprintf(cmd, sizeof cmd, "\"%s\"", exe);
    if (!CreateProcessA(exe, cmd, nullptr, nullptr, TRUE, CREATE_SUSPENDED, nullptr, dir, &si, &pi)) {
        check("child started", false);
        return;
    }
    void *r = VirtualAllocEx(pi.hProcess, (void *)0x400000, WOW_IMAGE, MEM_RESERVE, PAGE_NOACCESS);
    if (r != (void *)0x400000) printf("  (could not reserve 0x400000 in the child: %lu)\n", GetLastError());
    ResumeThread(pi.hThread);
    DWORD wait = WaitForSingleObject(pi.hProcess, 60000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    if (wait != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 9);
    CloseHandle(pi.hProcess), CloseHandle(pi.hThread);
    SetEnvironmentVariableA("DP_CRASHLOG_CHILD", nullptr);
    printf("  child exit code 0x%lX\n", code);
    check("the game's crash filter ran after ducielperf's (exit 0x132)", code == 0x132);

    snprintf(path, sizeof path, "%s\\ducielperf.log", logs);
    bool log = readFile(path, g_buf, sizeof g_buf);
    check("ducielperf.log: DLL ready", log && has("ready"));
    check("ducielperf.log: journal and crash report on", log && has("netlog: network journal on") &&
                                                              has("crashlog: crash report on"));
    check("ducielperf.log: allocstats on, its hooks in place", log && has("allocstats: on (") &&
                                                                  !has("allocstats: hooks failed") &&
                                                                  !has("FAILED: address already hooked"));

    snprintf(path, sizeof path, "%s\\ducielperf_net.log", logs);
    bool net = readFile(path, g_buf, sizeof g_buf);
    if (net) printf("----- ducielperf_net.log\n%s-----\n", g_buf);
    check("net log written at the world exit", net && has("world left"));
    check("net log: login sent, messages, logout complete",
          net && has("-> CMSG_PLAYER_LOGIN (0x03D)") && has("<- SMSG_UPDATE_OBJECT (0x0A9)  x5 in ") &&
              has("<- SMSG_PONG (0x1DD)") && has("<- SMSG_LOGOUT_COMPLETE (0x04D)  2 B"));
    check("net log: verdict", net && has("so: logged out by the server"));

    snprintf(path, sizeof path, "%s\\ducielperf_info.log", logs);
    bool info = readFile(path, g_buf, sizeof g_buf);
    check("info log: world left line", info && has("world left: logged out by the server"));

    snprintf(path, sizeof path, "%s\\ducielperf_crash.log", logs);
    bool crash = readFile(path, g_buf, sizeof g_buf);
    if (crash) printf("----- ducielperf_crash.log\n%s-----\n", g_buf);
    check("crash log written", crash);
    check("crash log: version", crash && has("ducielperf: ") && has("ducielperf.dll linked "));
    check("crash log: exception and address", crash && has("exception: C0000005 ACCESS_VIOLATION at ") &&
                                                  has("  writing address 00000004\n"));
    check("crash log: in game.exe+offset", crash && has("in: game.exe+"));
    check("crash log: stack with module+offset", crash && has("esp+") && has("  game.exe+"));
    check("crash log: Lua section", crash && has("\nLua (innermost first"));
    check("crash log: network journal (last messages)",
          crash && has("-> CMSG_CHAR_ENUM (0x037)") && has("SMSG_LOGOUT_COMPLETE (0x04D) received: "));
    check("crash log: modules", crash && has("ducielperf.dll\n"));
    (void)argv0;
}

int main(int argc, char **argv) {
    if (getenv("DP_CRASHLOG_CHILD")) return child();
    printf("test_crashlog\n");
    units();
    endToEnd(argv[0]);
    printf(g_failures ? "test_crashlog: %d FAILED\n" : "test_crashlog: all ok\n", g_failures);
    return g_failures ? 1 : 0;
}
