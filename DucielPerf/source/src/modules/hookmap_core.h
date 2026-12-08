// Hook map (0.9.67, docs/hook-map.md): the pure part of /dperf hooks and /dperf modsample
// (no game access; tested by tests/test_hookmap.cpp). The game side is
// hookmap.cpp.
//
// /dperf hooks compares WoW.exe's code in memory with WoW.exe on disk. Every
// differing run of bytes is a patch; decodeAt() reads the jump or call that
// another DLL wrote there and its destination. A detour that was itself
// hooked later shows up as a trampoline: a copy of the overwritten prologue
// followed by a jump back to the patch + N. isReturnJump() recognises that
// jump; when the copied prologue starts with a jump into another DLL, that
// DLL hooked the function first (an overlap).
//
// /dperf modsample counts main-thread samples per code address; Hist is the
// fixed-size counter it fills while the main thread is suspended (no
// allocation there).
#pragma once

#include <stdint.h>
#include <string.h>

namespace hookmap {

enum Kind {
    K_NONE = 0,
    K_JMP,      // E9 rel32
    K_CALL,     // E8 rel32
    K_JMPSHORT, // EB rel8
    K_JMPIND,   // FF 25 [abs32]: destination read from abs32
    K_PUSHRET,  // 68 imm32 C3
    K_MOVJMP,   // B8 imm32 FF E0 (mov eax, imm; jmp eax)
};

inline const char *kindName(int k) {
    switch (k) {
    case K_JMP: return "jmp";
    case K_CALL: return "call";
    case K_JMPSHORT: return "jmp short";
    case K_JMPIND: return "jmp [ptr]";
    case K_PUSHRET: return "push/ret";
    case K_MOVJMP: return "mov eax/jmp eax";
    default: return "?";
    }
}

struct Insn {
    int kind;
    uint32_t len;    // instruction length
    uint32_t target; // destination; for K_JMPIND the pointer's address (dest = *target)
};

// Decodes a control transfer at `code` (n bytes readable), located at virtual address va.
inline Insn decodeAt(const uint8_t *code, uint32_t n, uint32_t va) {
    Insn r = {K_NONE, 0, 0};
    if (n >= 5 && (code[0] == 0xE9 || code[0] == 0xE8)) {
        int32_t rel;
        memcpy(&rel, code + 1, 4);
        r.kind = code[0] == 0xE9 ? K_JMP : K_CALL;
        r.len = 5;
        r.target = va + 5 + (uint32_t)rel;
    } else if (n >= 2 && code[0] == 0xEB) {
        r.kind = K_JMPSHORT;
        r.len = 2;
        r.target = va + 2 + (uint32_t)(int32_t)(int8_t)code[1];
    } else if (n >= 6 && code[0] == 0xFF && code[1] == 0x25) {
        r.kind = K_JMPIND;
        r.len = 6;
        memcpy(&r.target, code + 2, 4);
    } else if (n >= 6 && code[0] == 0x68 && code[5] == 0xC3) {
        r.kind = K_PUSHRET;
        r.len = 6;
        memcpy(&r.target, code + 1, 4);
    } else if (n >= 7 && code[0] == 0xB8 && code[5] == 0xFF && code[6] == 0xE0) {
        r.kind = K_MOVJMP;
        r.len = 7;
        memcpy(&r.target, code + 1, 4);
    }
    return r;
}

// A differing run of bytes [start, start + len) between the file image and memory.
struct Range {
    uint32_t start, len;
};

// Differing runs of file[] vs mem[] (n bytes, first byte at va). Runs closer
// than `gap` bytes are merged (one patch rewrites a 5-byte jump plus a few
// nops). Returns the number of runs, at most cap stored in out.
inline uint32_t diffRanges(const uint8_t *file, const uint8_t *mem, uint32_t n, uint32_t va, uint32_t gap,
                           Range *out, uint32_t cap, uint32_t *total = nullptr) {
    uint32_t count = 0, i = 0;
    while (i < n) {
        if (file[i] == mem[i]) {
            // Fast skip of equal 4-byte words.
            while (i + 4 <= n && memcmp(file + i, mem + i, 4) == 0) i += 4;
            while (i < n && file[i] == mem[i]) i++;
            continue;
        }
        uint32_t s = i, last = i;
        while (i < n && i - last <= gap) {
            if (file[i] != mem[i]) last = i;
            i++;
        }
        if (count < cap) out[count] = {va + s, last - s + 1};
        count++;
    }
    if (total) *total = count;
    return count < cap ? count : cap;
}

// The patch instruction for a differing run starting at range_start: tries the
// run's start and up to 4 bytes before it (a rewritten call keeps its E8 and
// only the displacement differs). mem points at va_base's bytes in memory
// (mem_len readable). Returns the decoded instruction and its address.
// First pass: an instruction covering the whole run (or its first 5 bytes:
// a jmp plus nops); a displacement byte that happens to read as EB covers only
// part of it. Second pass: any instruction covering the run's first byte.
inline Insn patchInsn(const uint8_t *mem, uint32_t mem_len, uint32_t va_base, uint32_t range_start,
                      uint32_t range_len, uint32_t *insn_va) {
    uint32_t need = range_start + (range_len < 5 ? range_len : 5);
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t back = 0; back <= 4; back++) {
            if (range_start - va_base < back) break;
            uint32_t va = range_start - back;
            uint32_t off = va - va_base;
            Insn r = decodeAt(mem + off, mem_len - off, va);
            if (r.kind != K_NONE && va + r.len >= (pass == 0 ? need : range_start + 1)) {
                *insn_va = va;
                return r;
            }
        }
    }
    *insn_va = range_start;
    Insn none = {K_NONE, 0, 0};
    return none;
}

// A trampoline's last instruction: E9 back into the hooked function, just past
// the bytes the hook overwrote (5..16 bytes after the patch address).
inline bool isReturnJump(const Insn &j, uint32_t patch_va) {
    return j.kind == K_JMP && j.target > patch_va && j.target <= patch_va + 16;
}

// --- Sample counter ---------------------------------------------------------------------

// Open-addressing counter keyed by a code address (0 is never a key). Fixed size:
// add() never allocates, and a full table counts into `dropped`.
template <uint32_t SIZE> struct Hist {
    static_assert((SIZE & (SIZE - 1)) == 0, "power of two");
    uint32_t key[SIZE];
    uint32_t count[SIZE];
    uint32_t used, dropped;

    void clear() {
        memset(key, 0, sizeof key);
        memset(count, 0, sizeof count);
        used = dropped = 0;
    }
    void add(uint32_t k, uint32_t n = 1) {
        if (!k) return;
        uint32_t h = (k * 2654435761u) & (SIZE - 1);
        for (uint32_t probe = 0; probe < SIZE; probe++, h = (h + 1) & (SIZE - 1)) {
            if (key[h] == k) {
                count[h] += n;
                return;
            }
            if (!key[h]) {
                if (used * 4 >= SIZE * 3) break; // keep probes short: at 3/4 full, drop
                key[h] = k;
                count[h] = n;
                used++;
                return;
            }
        }
        dropped += n;
    }
    uint32_t get(uint32_t k) const {
        if (!k) return 0;
        uint32_t h = (k * 2654435761u) & (SIZE - 1);
        for (uint32_t probe = 0; probe < SIZE; probe++, h = (h + 1) & (SIZE - 1)) {
            if (key[h] == k) return count[h];
            if (!key[h]) return 0;
        }
        return 0;
    }
    // The n largest entries (by count, then by key), indices into key[]/count[].
    uint32_t top(uint32_t *idx, uint32_t n) const {
        uint32_t m = 0;
        for (uint32_t i = 0; i < SIZE; i++) {
            if (!key[i]) continue;
            uint32_t j = m < n ? m++ : n;
            if (j == n) {
                if (!better(i, idx[n - 1])) continue;
                j = n - 1;
            }
            while (j > 0 && better(i, idx[j - 1])) {
                idx[j] = idx[j - 1];
                j--;
            }
            idx[j] = i;
        }
        return m;
    }

  private:
    bool better(uint32_t a, uint32_t b) const {
        return count[a] != count[b] ? count[a] > count[b] : key[a] < key[b];
    }
};

// A module of the process (half-open range) for attributing addresses.
struct Mod {
    uint32_t base, end;
    char name[40];
    bool windows; // a Windows module (isWindowsPath), not one of the game's
};

// Index of the module holding a, or -1. mods need not be sorted.
inline int modIndex(const Mod *mods, uint32_t n, uint32_t a) {
    for (uint32_t i = 0; i < n; i++)
        if (a >= mods[i].base && a < mods[i].end) return (int)i;
    return -1;
}

// Windows system modules (attributed as "Windows"): ntdll, kernel32, kernelbase,
// user32, win32u, gdi32*, ucrtbase, msvcrt, combase, rpcrt4, sechost, advapi32.
inline bool isSystemModule(const char *name) {
    static const char *const sys[] = {"ntdll.dll",  "kernel32.dll", "kernelbase.dll", "user32.dll",
                                      "win32u.dll", "gdi32.dll",    "gdi32full.dll",  "ucrtbase.dll",
                                      "msvcrt.dll", "combase.dll",  "rpcrt4.dll",     "sechost.dll",
                                      "advapi32.dll", "msvcp_win.dll"};
    for (const char *s : sys) {
        const char *a = name, *b = s;
        for (;; a++, b++) {
            char x = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a;
            if (x != *b) break;
            if (!x) return true;
        }
    }
    return false;
}

// A Windows module: under <windir>\System32, \SysWOW64 or \WinSxS (drivers in
// System32\DriverStore count). Compatibility shims (<windir>\AppPatch) and
// everything in the game folder do not. Case-insensitive; windir without a
// trailing backslash, e.g. "C:\Windows".
inline bool isWindowsPath(const char *path, const char *windir) {
    if (!path || !windir || !*windir) return false;
    auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c == '/' ? '\\' : c; };
    size_t n = strlen(windir);
    for (size_t i = 0; i < n; i++)
        if (lower(path[i]) != lower(windir[i])) return false;
    static const char *const dirs[] = {"\\system32\\", "\\syswow64\\", "\\winsxs\\"};
    for (const char *d : dirs) {
        size_t k = 0;
        while (d[k] && lower(path[n + k]) == d[k]) k++;
        if (!d[k]) return true;
    }
    return false;
}

} // namespace hookmap
