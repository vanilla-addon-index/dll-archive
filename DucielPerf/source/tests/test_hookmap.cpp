// Test for the hook map's pure part (src/modules/hookmap_core.h).
#include <stdio.h>
#include <string.h>

#include "../src/modules/hookmap_core.h"

using namespace hookmap;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

static Hist<64> g_h; // static: the table is large for the stack in bigger sizes

int main() {
    printf("test_hookmap\n");

    // --- decodeAt ---
    uint8_t b[16] = {0};
    b[0] = 0xE9;
    put32(b + 1, 0x10001000u - (0x76B2C0u + 5));
    Insn j = decodeAt(b, 16, 0x76B2C0);
    check("E9 rel32 -> destination", j.kind == K_JMP && j.len == 5 && j.target == 0x10001000u);
    b[0] = 0xE8;
    put32(b + 1, (uint32_t)-0x20);
    j = decodeAt(b, 16, 0x765799);
    check("E8 backwards", j.kind == K_CALL && j.target == 0x765799u + 5 - 0x20);
    uint8_t s[2] = {0xEB, 0xFE};
    j = decodeAt(s, 2, 0x401000);
    check("EB rel8 (self loop)", j.kind == K_JMPSHORT && j.target == 0x401000);
    uint8_t ind[6] = {0xFF, 0x25, 0, 0, 0, 0};
    put32(ind + 2, 0x00C0FFEE);
    j = decodeAt(ind, 6, 0x500000);
    check("FF 25 [abs]: pointer address", j.kind == K_JMPIND && j.len == 6 && j.target == 0x00C0FFEE);
    uint8_t pr[6] = {0x68, 0, 0, 0, 0, 0xC3};
    put32(pr + 1, 0x10203040);
    j = decodeAt(pr, 6, 0x500000);
    check("push imm / ret", j.kind == K_PUSHRET && j.target == 0x10203040);
    uint8_t mj[7] = {0xB8, 0, 0, 0, 0, 0xFF, 0xE0};
    put32(mj + 1, 0x11223344);
    j = decodeAt(mj, 7, 0x500000);
    check("mov eax / jmp eax", j.kind == K_MOVJMP && j.target == 0x11223344);
    uint8_t pro[3] = {0x55, 0x8B, 0xEC};
    check("plain prologue: no jump", decodeAt(pro, 3, 0x500000).kind == K_NONE);
    check("truncated E9: no jump", decodeAt(b, 4, 0x500000).kind == K_NONE);
    uint8_t push_only[6] = {0x68, 1, 2, 3, 4, 0x90};
    check("push without ret: no jump", decodeAt(push_only, 6, 0x500000).kind == K_NONE);

    // --- diffRanges ---
    uint8_t file[256], mem[256];
    for (int i = 0; i < 256; i++) file[i] = mem[i] = (uint8_t)(i * 7);
    Range r[8];
    uint32_t total = 0;
    check("identical: no runs", diffRanges(file, mem, 256, 0x401000, 3, r, 8, &total) == 0 && total == 0);
    // A 5-byte jmp at +0x40 and a nop 2 bytes later (merged), a 1-byte change at +0x90.
    memset(mem + 0x40, 0xAA, 5);
    mem[0x47] ^= 0xFF;
    mem[0x90] ^= 0x01;
    uint32_t n = diffRanges(file, mem, 256, 0x401000, 3, r, 8, &total);
    check("two runs (close changes merged)", n == 2 && total == 2);
    check("first run 0x401040, 8 bytes", n >= 1 && r[0].start == 0x401040 && r[0].len == 8);
    check("second run 0x401090, 1 byte", n >= 2 && r[1].start == 0x401090 && r[1].len == 1);
    mem[0xFF] ^= 1;
    n = diffRanges(file, mem, 256, 0x401000, 3, r, 8, &total);
    check("change in the last byte", n == 3 && r[2].start == 0x4010FF && r[2].len == 1);
    n = diffRanges(file, mem, 256, 0x401000, 3, r, 2, &total);
    check("cap: 2 stored, 3 counted", n == 2 && total == 3);

    // --- patchInsn ---
    uint8_t code[64];
    memset(code, 0x90, sizeof code);
    // A call at +0x10 whose displacement was rewritten: the run starts at +0x11.
    code[0x10] = 0xE8;
    put32(code + 0x11, 0x10000000u - (0x500010u + 5));
    uint32_t at = 0;
    Insn p = patchInsn(code, 64, 0x500000, 0x500011, 4, &at);
    check("rewritten call: found 1 byte back", p.kind == K_CALL && at == 0x500010 && p.target == 0x10000000u);
    // A jmp written over a prologue: the run starts at the jmp.
    code[0x30] = 0xE9;
    put32(code + 0x31, 0x20000000u - (0x500030u + 5));
    p = patchInsn(code, 64, 0x500000, 0x500030, 5, &at);
    check("prologue jmp at the run start", p.kind == K_JMP && at == 0x500030 && p.target == 0x20000000u);
    // Data change: nothing decodable covering it.
    code[0x20] = 0x12;
    p = patchInsn(code, 64, 0x500000, 0x500020, 1, &at);
    check("data change: no instruction", p.kind == K_NONE && at == 0x500020);
    // At the start of the buffer: no reading before it.
    p = patchInsn(code + 0x30, 34, 0x500030, 0x500030, 5, &at);
    check("run at the buffer start", p.kind == K_JMP && at == 0x500030);

    // --- isReturnJump ---
    Insn rj = {K_JMP, 5, 0x76B2C5};
    check("trampoline end: site + 5", isReturnJump(rj, 0x76B2C0));
    rj.target = 0x76B2D0;
    check("site + 16 still counts", isReturnJump(rj, 0x76B2C0));
    rj.target = 0x76B2D1;
    check("site + 17 does not", !isReturnJump(rj, 0x76B2C0));
    rj.target = 0x76B2C0;
    check("the site itself does not (a jump to the hook)", !isReturnJump(rj, 0x76B2C0));
    rj.kind = K_CALL;
    rj.target = 0x76B2C5;
    check("a call is not a return jump", !isReturnJump(rj, 0x76B2C0));

    // --- Hist ---
    g_h.clear();
    for (uint32_t k = 1; k <= 10; k++) g_h.add(k * 16, k);
    g_h.add(0, 5);
    check("counts", g_h.get(16) == 1 && g_h.get(160) == 10 && g_h.get(32) == 2);
    check("key 0 ignored", g_h.get(0) == 0 && g_h.used == 10);
    uint32_t top[3];
    uint32_t nt = g_h.top(top, 3);
    check("top 3 in order", nt == 3 && g_h.key[top[0]] == 160 && g_h.key[top[1]] == 144 && g_h.key[top[2]] == 128);
    for (uint32_t k = 100; k < 200; k++) g_h.add(k * 16);
    check("fills to 3/4, then drops", g_h.used == 48 && g_h.dropped == 100 - 38);
    check("existing keys still count when full", (g_h.add(160), g_h.get(160) == 11));
    uint32_t top10[10];
    nt = g_h.top(top10, 10);
    bool sorted = nt == 10;
    for (uint32_t i = 1; i < nt; i++)
        if (g_h.count[top10[i - 1]] < g_h.count[top10[i]]) sorted = false;
    check("top 10 sorted by count", sorted);

    // --- modules ---
    Mod mods[2] = {{0x400000, 0xC00000, "WoW.exe"}, {0x10000000, 0x10320000, "ClassicAPI.dll"}};
    check("modIndex inside / at end / outside", modIndex(mods, 2, 0x76B2C0) == 0 &&
                                                   modIndex(mods, 2, 0x10320000) == -1 &&
                                                   modIndex(mods, 2, 0x1031FFFF) == 1 && modIndex(mods, 2, 0x100) == -1);
    check("system modules, any case", isSystemModule("ntdll.dll") && isSystemModule("KERNELBASE.dll") &&
                                          isSystemModule("KERNEL32.DLL") && !isSystemModule("ClassicAPI.dll") &&
                                          !isSystemModule("ntdll.dllx") && !isSystemModule("d3d9.dll"));

    const char *win = "C:\\Windows";
    check("Windows path: System32, SysWOW64, WinSxS, any case",
          isWindowsPath("C:\\WINDOWS\\SysWOW64\\ntdll.dll", win) && isWindowsPath("c:\\windows\\system32\\x.dll", win) &&
              isWindowsPath("C:\\Windows\\WinSxS\\x86_foo\\comctl32.dll", win));
    check("Windows path: driver in System32\\DriverStore",
          isWindowsPath("C:\\Windows\\System32\\DriverStore\\FileRepository\\nv\\nvoglv32.dll", win));
    check("not Windows: AppPatch shim, game folder, prefix only",
          !isWindowsPath("C:\\Windows\\AppPatch\\AcSpecfc.dll", win) &&
              !isWindowsPath("D:\\OctoWoW\\dll\\ClassicAPI.dll", win) &&
              !isWindowsPath("C:\\Windows2\\System32\\x.dll", win) && !isWindowsPath("C:\\Windows", win));
    check("not Windows: no windir", !isWindowsPath("C:\\Windows\\System32\\x.dll", ""));

    printf(g_failures ? "test_hookmap: %d FAILED\n" : "test_hookmap: all ok\n", g_failures);
    return g_failures ? 1 : 0;
}
