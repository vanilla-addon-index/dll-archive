// Crash report (crashlog, 1.0.1): the report's text, tested by tests/test_crashlog.cpp.
// crashlog.cpp calls it from the game's crash filter, so everything here is crash-safe:
// no allocation, no lock, no C library; every read of memory that may be bad goes
// through `ReadFn` (ReadProcessMemory in the game: a failed read is a return value,
// never a second exception).
//
//   Modules         the loaded modules, read from the PEB's loader list (no loader lock)
//   writeReport     version, exception, faulting module + offset, registers, code bytes,
//                   frame pointer chain, return addresses found on the stack, the running
//                   Lua functions, the network journal, the module list
// Addresses in WoW.exe are written as virtual addresses (base 0x400000, as in the game's
// own crash report and the docs); others as module+offset.
#pragma once

#include <stdint.h>
#include <windows.h>

#include "crashsafe_text.h"

namespace crashlog {

typedef bool (*ReadFn)(uint32_t addr, void *out, uint32_t n);

inline bool rd32(ReadFn rd, uint32_t a, uint32_t *v) { return rd(a, v, 4); }

constexpr uint32_t MAX_MODULES = 256;

struct Module {
    uint32_t base, end, stamp;
    char name[48];
};

struct Modules {
    Module m[MAX_MODULES];
    uint32_t n;

    const Module *of(uint32_t a) const {
        for (uint32_t i = 0; i < n; i++)
            if (a >= m[i].base && a < m[i].end) return &m[i];
        return nullptr;
    }
    const Module *byBase(uint32_t b) const {
        for (uint32_t i = 0; i < n; i++)
            if (m[i].base == b) return &m[i];
        return nullptr;
    }
};

// The loader's module list (x86 PEB: +0x0C Ldr; PEB_LDR_DATA +0x0C InLoadOrderModuleList;
// LDR_DATA_TABLE_ENTRY +0x18 DllBase, +0x20 SizeOfImage, +0x2C BaseDllName) and each
// module's PE link time (TimeDateStamp).
inline void snapshotModules(Modules &out, uint32_t peb, ReadFn rd) {
    out.n = 0;
    uint32_t ldr, head, link;
    if (!rd32(rd, peb + 0x0C, &ldr) || !ldr) return;
    head = ldr + 0x0C;
    if (!rd32(rd, head, &link)) return;
    for (uint32_t guard = 0; link && link != head && guard < 1024 && out.n < MAX_MODULES; guard++) {
        uint32_t base, size, next;
        uint16_t len;
        uint32_t name_ptr;
        if (!rd32(rd, link, &next) || !rd32(rd, link + 0x18, &base) || !rd32(rd, link + 0x20, &size) ||
            !rd(link + 0x2C, &len, 2) || !rd32(rd, link + 0x30, &name_ptr))
            break;
        if (base && size) {
            Module &m = out.m[out.n++];
            m.base = base, m.end = base + size, m.stamp = 0;
            uint32_t chars = len / 2;
            if (chars > sizeof m.name - 1) chars = sizeof m.name - 1;
            uint16_t w[sizeof m.name];
            uint32_t k = 0;
            if (name_ptr && chars && rd(name_ptr, w, chars * 2))
                for (; k < chars; k++) m.name[k] = w[k] >= 32 && w[k] < 127 ? (char)w[k] : '?';
            m.name[k] = 0;
            uint32_t lfanew;
            if (rd32(rd, base + 0x3C, &lfanew) && lfanew < 0x1000) rd32(rd, base + lfanew + 8, &m.stamp);
        }
        link = next;
    }
}

inline bool isWowExe(const Module *m) { return m && m->base == 0x400000; }

// "WoW.exe 004017C4", "ClassicAPI.dll+2414E", or "00123456 (no module)".
inline void putAddr(crashsafe::Text &t, const Modules &mods, uint32_t a) {
    const Module *m = mods.of(a);
    if (!m) {
        t.hex(a), t.s(" (no module)");
        return;
    }
    if (isWowExe(m)) {
        t.s(m->name[0] ? m->name : "WoW.exe"), t.c(' '), t.hex(a);
        return;
    }
    t.s(m->name[0] ? m->name : "?"), t.s("+"), t.hex(a - m->base, 1);
}

// Does the instruction just before `ret` look like a call? (filters stale stack data;
// the same test as the freeze watchdog's)
inline bool precededByCall(uint32_t ret, ReadFn rd) {
    uint8_t b[7];
    if (ret < 7 || !rd(ret - 7, b, 7)) return false;
    if (b[2] == 0xE8) return true;                                              // call rel32
    if (b[5] == 0xFF && (b[6] & 0xF8) == 0xD0) return true;                     // call reg
    if (b[4] == 0xFF && ((b[5] & 0xF8) == 0x50 || b[5] == 0x14)) return true;   // call [reg+d8] / [sib]
    if (b[3] == 0xFF && (b[4] & 0xF8) == 0x50 && (b[4] & 7) == 4) return true;  // call [sib+d8]
    if (b[1] == 0xFF && (b[2] == 0x15 || (b[2] & 0xF8) == 0x90)) return true;   // call [abs] / [reg+d32]
    if (b[0] == 0xFF && b[1] == 0x94) return true;                              // call [sib+d32]
    if (b[5] == 0xFF && (b[6] & 0xF8) == 0x10) return true;                     // call [reg]
    return false;
}

inline const char *exceptionName(uint32_t code) {
    switch (code) {
    case 0xC0000005: return "ACCESS_VIOLATION";
    case 0xC00000FD: return "STACK_OVERFLOW";
    case 0xC000001D: return "ILLEGAL_INSTRUCTION";
    case 0xC0000096: return "PRIVILEGED_INSTRUCTION";
    case 0xC0000094: return "INTEGER_DIVIDE_BY_ZERO";
    case 0xC0000095: return "INTEGER_OVERFLOW";
    case 0xC000008C: return "ARRAY_BOUNDS_EXCEEDED";
    case 0xC000008E: return "FLOAT_DIVIDE_BY_ZERO";
    case 0xC0000090: return "FLOAT_INVALID_OPERATION";
    case 0xC0000006: return "IN_PAGE_ERROR";
    case 0xC0000374: return "HEAP_CORRUPTION";
    case 0xC0000409: return "STACK_BUFFER_OVERRUN";
    case 0x80000002: return "DATATYPE_MISALIGNMENT";
    case 0x80000003: return "BREAKPOINT";
    case 0xE06D7363: return "C++ exception";
    default: return nullptr;
    }
}

// Where the game keeps its Lua state, and the main thread (for the Lua section).
struct Env {
    const char *version;    // DP_VERSION
    uint32_t self_base;     // ducielperf.dll
    uint32_t pid, tid, main_tid;
    uint32_t stack_lo, stack_hi; // the faulting thread's stack (TEB StackLimit, StackBase)
    uint32_t lua_state_ptr;      // address of the game's lua_State* (0: no Lua section)
    SYSTEMTIME local;
    void (*net)(crashsafe::Text &t, uint32_t n); // the network journal's last n messages (null: none)
    uint32_t net_n;
};

// The running Lua functions, innermost first (the freeze watchdog's reading, all frames):
// lua_State +0x14 ci, +0x28 base_ci, +0x24 end_ci, +0x1C stack, +0x18 stack_last;
// CallInfo 0x18 bytes: +0 base, +0x08 state, +0x0C savedpc, +0x10 pc pointer.
inline void writeLua(crashsafe::Text &t, uint32_t lua_state_ptr, const Modules &mods, ReadFn rd) {
    uint32_t L, ci, base_ci, end_ci, stack, stack_last;
    if (!lua_state_ptr || !rd32(rd, lua_state_ptr, &L) || !L) {
        t.s("  (no Lua state)\n");
        return;
    }
    if (!rd32(rd, L + 0x14, &ci) || !rd32(rd, L + 0x28, &base_ci) || !rd32(rd, L + 0x24, &end_ci) ||
        !rd32(rd, L + 0x1C, &stack) || !rd32(rd, L + 0x18, &stack_last)) {
        t.s("  (Lua state not readable)\n");
        return;
    }
    if (ci < base_ci || ci > end_ci || (ci - base_ci) % 0x18 != 0) {
        t.s("  (Lua call stack not readable)\n");
        return;
    }
    if (ci == base_ci) {
        t.s("  (no Lua function running)\n");
        return;
    }
    int shown = 0;
    for (int i = 0; i < 64 && ci > base_ci && shown < 12; i++, ci -= 0x18) {
        uint32_t base, tt, cl, proto;
        uint8_t isC;
        if (!rd32(rd, ci, &base) || base < stack + 16 || base > stack_last) break;
        if (!rd32(rd, base - 16, &tt) || tt != 6 || !rd32(rd, base - 16 + 8, &cl)) continue;
        if (!rd(cl + 6, &isC, 1) || !rd32(rd, cl + 0x0C, &proto)) break;
        shown++;
        if (isC) {
            t.s("  C function "), putAddr(t, mods, proto), t.nl();
            continue;
        }
        uint32_t ts, len, linedefined, code, lineinfo, savedpc, line;
        char src[128];
        if (!rd32(rd, proto + 0x20, &ts) || !rd32(rd, ts + 0x0C, &len)) break;
        if (len >= sizeof src) len = sizeof src - 1;
        if (!rd(ts + 0x10, src, len)) break;
        src[len] = 0;
        t.s("  "), t.s(src);
        uint32_t state, pcp, pc;
        bool live = rd32(rd, ci + 0x08, &state) && (state & 2) && rd32(rd, ci + 0x10, &pcp) && rd32(rd, pcp, &pc);
        if (live) savedpc = pc;
        if ((live || rd32(rd, ci + 0x0C, &savedpc)) && rd32(rd, proto + 0x0C, &code) &&
            rd32(rd, proto + 0x14, &lineinfo) && savedpc > code && (savedpc - code) / 4 < 1000000 &&
            rd32(rd, lineinfo + ((savedpc - code) / 4 - 1) * 4, &line))
            t.c(':'), t.dec(line);
        if (rd32(rd, proto + 0x3C, &linedefined)) t.s(" (function at line "), t.dec(linedefined), t.c(')');
        t.nl();
    }
    if (!shown) t.s("  (no Lua function found on the call stack)\n");
}

inline void putReg(crashsafe::Text &t, const Modules &mods, const char *name, uint32_t v) {
    t.s("  "), t.s(name), t.c('='), t.hex(v);
    if (mods.of(v)) t.s("  "), putAddr(t, mods, v);
    t.nl();
}

inline void writeReport(crashsafe::Text &t, const EXCEPTION_RECORD *er, const CONTEXT *cx, const Env &env,
                        const Modules &mods, ReadFn rd) {
    using crashsafe::putDate;
    t.s("\n===== ");
    t.dec(env.local.wYear, 4, '0'), t.c('-'), t.dec(env.local.wMonth, 2, '0'), t.c('-'), t.dec(env.local.wDay, 2, '0');
    t.c(' '), t.dec(env.local.wHour, 2, '0'), t.c(':'), t.dec(env.local.wMinute, 2, '0'), t.c(':');
    t.dec(env.local.wSecond, 2, '0');
    t.s("  crash (process "), t.dec(env.pid), t.s(")\n");

    t.s("ducielperf: "), t.s(env.version);
    const Module *self = mods.byBase(env.self_base);
    if (self) {
        t.s(", "), t.s(self->name), t.s(" linked ");
        putDate(t, crashsafe::dateOf(self->stamp));
        t.s(" UTC (PE time "), t.hex(self->stamp), t.s("), at "), t.hex(self->base);
    }
    t.nl();

    uint32_t code = er ? er->ExceptionCode : 0;
    uint32_t at = er ? (uint32_t)(uintptr_t)er->ExceptionAddress : (cx ? cx->Eip : 0);
    t.s("exception: "), t.hex(code);
    const char *nm = exceptionName(code);
    if (nm) t.c(' '), t.s(nm);
    t.s(" at "), t.hex(at), t.nl();
    if (er && code == 0xC0000005 && er->NumberParameters >= 2) {
        uint32_t kind = (uint32_t)er->ExceptionInformation[0], addr = (uint32_t)er->ExceptionInformation[1];
        t.s("  ");
        t.s(kind == 0 ? "reading" : kind == 1 ? "writing" : kind == 8 ? "executing" : "accessing");
        t.s(" address "), t.hex(addr), t.nl();
    }
    t.s("in: ");
    const Module *fm = mods.of(at);
    if (fm) putAddr(t, mods, at);
    else t.hex(at), t.s(" (not in any module: bad jump or generated code)");
    t.nl();
    t.s("thread: "), t.dec(env.tid);
    t.s(env.main_tid && env.tid == env.main_tid ? " (main thread)" : env.main_tid ? " (not the main thread)" : "");
    t.nl();

    if (cx) {
        t.s("\nregisters:\n");
        putReg(t, mods, "EAX", cx->Eax), putReg(t, mods, "EBX", cx->Ebx), putReg(t, mods, "ECX", cx->Ecx);
        putReg(t, mods, "EDX", cx->Edx), putReg(t, mods, "ESI", cx->Esi), putReg(t, mods, "EDI", cx->Edi);
        putReg(t, mods, "EBP", cx->Ebp), putReg(t, mods, "ESP", cx->Esp), putReg(t, mods, "EIP", cx->Eip);
        t.s("  EFL="), t.hex(cx->EFlags), t.nl();
        uint8_t bytes[16];
        t.s("code at EIP:");
        if (rd(cx->Eip, bytes, 16))
            for (int i = 0; i < 16; i++) t.c(' '), t.hex(bytes[i], 2);
        else t.s(" (not readable)");
        t.nl();

        // Frame pointer chain (code built with frame pointers: WoW.exe; others may skip frames).
        t.s("\nstack, frame pointer chain:\n");
        t.s("  #0  "), t.hex(cx->Eip), t.s("  "), putAddr(t, mods, cx->Eip), t.nl();
        uint32_t ebp = cx->Ebp;
        for (int i = 1; i < 48; i++) {
            uint32_t next, ret;
            if (ebp < env.stack_lo || ebp + 8 > env.stack_hi || (ebp & 3)) break;
            if (!rd32(rd, ebp, &next) || !rd32(rd, ebp + 4, &ret)) break;
            if (!ret) break;
            t.s("  #"), t.dec((uint64_t)i), t.s(i < 10 ? "  " : " "), t.hex(ret), t.s("  ");
            putAddr(t, mods, ret);
            t.s("  (frame "), t.hex(ebp), t.s(")\n");
            if (next <= ebp) break;
            ebp = next;
        }

        // Return addresses on the stack: catches the frames without a frame pointer.
        // Every value on the stack that points just after a call in a module: the frames
        // the chain misses, but also leftovers of calls that already returned.
        t.s("\nstack, return addresses found from ESP (newest first; older ones may be leftovers):\n");
        uint32_t esp = cx->Esp, shown = 0;
        uint32_t hi = env.stack_hi;
        if (esp >= env.stack_lo && esp < hi) {
            if (hi - esp > 32768) hi = esp + 32768;
            for (uint32_t a = esp & ~3u; a + 4 <= hi && shown < 48; a += 4) {
                uint32_t v;
                if (!rd32(rd, a, &v)) break;
                if (v < 0x10000 || !mods.of(v) || !precededByCall(v, rd)) continue;
                t.s("  esp+"), t.hex(a - esp, 4), t.s("  "), t.hex(v), t.s("  "), putAddr(t, mods, v), t.nl();
                shown++;
            }
        } else {
            t.s("  (ESP outside the thread's stack)\n");
        }
        if (!shown) t.s("  (none)\n");
    }

    t.s("\nLua (innermost first");
    if (env.main_tid && env.tid != env.main_tid) t.s("; the crash is on another thread: the main thread was elsewhere");
    t.s("):\n");
    writeLua(t, env.lua_state_ptr, mods, rd);

    t.s("\nnetwork journal:\n");
    if (env.net) env.net(t, env.net_n);
    else t.s("  (none)\n");

    t.s("\nmodules ("), t.dec(mods.n), t.s("; base-end, PE time stamp, link time):\n");
    for (uint32_t i = 0; i < mods.n; i++) {
        const Module &m = mods.m[i];
        t.s("  "), t.hex(m.base), t.c('-'), t.hex(m.end), t.s("  "), t.hex(m.stamp), t.s("  ");
        // The link time, when the stamp is one (system DLLs carry a hash instead).
        crashsafe::Date d = crashsafe::dateOf(m.stamp);
        if (d.year >= 2000 && d.year <= 2035) putDate(t, d);
        else t.s("                   ");
        t.s("  "), t.s(m.name), t.nl();
    }
}

} // namespace crashlog
