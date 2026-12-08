// Test for the texture decode buffer guard (src/modules/texbuf_core.h).
//   - decisions with a stand-in size function;
//   - with the real WoW.exe (WOW_EXE, else D:/OctoWoW/WoW.exe): byte checks,
//     then the client's own mip layout code (0x5A49B0-0x5A4C01: layout, size,
//     mip count, mip size, bits per texel with its jump table relocated) is
//     copied out and run. A shared buffer of the client's size for 512x512 is
//     placed right before a no-access page, and a decode is simulated by
//     writing every mip through the pointer table: unguarded, a 1024x1024
//     texture's table points past the end; guarded, every byte lands in the
//     spare buffer and the write completes.
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

#include "../src/modules/texbuf_core.h"

using namespace texbuf;

static int g_failures;

static void check(const char *what, bool ok) {
    printf("  %-74s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

// Stand-in for 0x5A4B80: 32-bit texels for format 2, 4/3 for the mip chain.
static uint32_t fakeSize(uint32_t fmt, uint32_t w, uint32_t h) {
    uint64_t px = (uint64_t)w * h;
    return (uint32_t)(px * (fmt == 2 ? 4 : 1) * 4 / 3);
}

static void testDecide() {
    printf(" decisions\n");
    const uint32_t S = 0x1000000;
    uint32_t need = 0;
    check("not the shared buffer: client's layout", decide(2, 4096, 4096, 0x2000000, S, 512, 512, fakeSize, &need) == PASS);
    check("no buffer: client's layout", decide(2, 1024, 1024, 0, 0, 512, 512, fakeSize, &need) == PASS);
    check("512x512 in a 512x512 buffer: fits", decide(2, 512, 512, S, S, 512, 512, fakeSize, &need) == PASS);
    check("1024x256 (same texels) fits", decide(2, 1024, 256, S, S, 512, 512, fakeSize, &need) == PASS);
    need = 0;
    check("1024x1024 in 512x512: spare", decide(2, 1024, 1024, S, S, 512, 512, fakeSize, &need) == SPARE);
    check("  needs the image's size", need == fakeSize(2, 1024, 1024));
    check("515x515 in 512x512: spare", decide(2, 515, 515, S, S, 512, 512, fakeSize, &need) == SPARE);
    check("1024x1024 once ClassicAPI grew it to 1024: fits",
          decide(2, 1024, 1024, S, S, 1024, 1024, fakeSize, &need) == PASS);
    check("8192x8192: too large, left to the client",
          decide(2, 8192, 8192, S, S, 512, 512, fakeSize, &need) == TOO_BIG);
    check("65535x65535 (corrupt header): too large", decide(2, 65535, 65535, S, S, 512, 512, fakeSize, &need) == TOO_BIG);
    check("capacity beyond 16384 (another DLL): 4096 passes",
          decide(2, 4096, 4096, S, S, 20000, 20000, fakeSize, &need) == PASS);
}

// --- Real client --------------------------------------------------------------------------

struct Image {
    std::vector<uint8_t> mem;
    uint8_t *at(uint32_t va) { return &mem[va - 0x400000]; }
};

// The layout function ends with ret 8 at 0x5A4BFF (C2 08 00): the copy must take its operand.
constexpr uint32_t CODE_START = 0x5A49B0, CODE_END = 0x5A4C02;
constexpr uint32_t JUMP_TABLE = 0x5A49D8; // jmp [ecx*4+0x5A49D8], 8 entries

typedef void(__fastcall *LayoutFn)(uint32_t fmt, uint32_t w, uint32_t h, uint32_t buf);
typedef uint32_t(__fastcall *SizeFn)(uint32_t fmt, uint32_t w, uint32_t h);
typedef uint32_t(__fastcall *MipsFn)(uint32_t w, uint32_t h);

static uint8_t *g_code;
static uint8_t *reloc(uint32_t va) { return g_code + (va - CODE_START); }

static bool loadCode(Image &img) {
    g_code = (uint8_t *)VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    memcpy(g_code, img.at(CODE_START), CODE_END - CODE_START);
    // 0x5A49B5: FF 24 8D <table>; the table holds absolute addresses.
    uint8_t *jmp = reloc(0x5A49B5);
    if (!(jmp[0] == 0xFF && jmp[1] == 0x24 && jmp[2] == 0x8D)) return false;
    uint32_t t;
    memcpy(&t, jmp + 3, 4);
    if (t != JUMP_TABLE) return false;
    t = (uint32_t)(uintptr_t)reloc(JUMP_TABLE);
    memcpy(jmp + 3, &t, 4);
    for (int i = 0; i < 8; i++) {
        uint32_t e;
        memcpy(&e, reloc(JUMP_TABLE + 4 * i), 4);
        if (e < CODE_START || e >= CODE_END) return false;
        e = (uint32_t)(uintptr_t)reloc(e);
        memcpy(reloc(JUMP_TABLE + 4 * i), &e, 4);
    }
    FlushInstructionCache(GetCurrentProcess(), g_code, 4096);
    return true;
}

// A buffer of `size` bytes ending exactly where a no-access page starts.
static uint8_t *guardedBuffer(uint32_t size) {
    uint32_t pages = (size + 4095) / 4096;
    uint8_t *base = (uint8_t *)VirtualAlloc(nullptr, (pages + 1) * 4096, MEM_RESERVE, PAGE_NOACCESS);
    VirtualAlloc(base, pages * 4096, MEM_COMMIT, PAGE_READWRITE);
    return base + pages * 4096 - size;
}

static void testReal(Image &img, const char *path) {
    printf(" real client (%s)\n", path);
    auto read = [&](uint32_t va, uint8_t *b, uint32_t n) { memcpy(b, img.at(va), n); };
    const char *bad = nullptr;
    check("layout function and shared buffer allocation recognised", codeMatches(read, &bad));
    uint32_t cw, ch;
    memcpy(&cw, img.at(ADDR_CAP_W), 4);
    memcpy(&ch, img.at(ADDR_CAP_H), 4);
    check("the shared buffer is for 512x512", cw == 512 && ch == 512);

    Image other = img;
    other.at(ADDR_LAYOUT)[0] = 0xE9; // another DLL's jump
    auto read2 = [&](uint32_t va, uint8_t *b, uint32_t n) { memcpy(b, other.at(va), n); };
    check("a jump on the layout function: refused", !codeMatches(read2, &bad));
    Image grown = img;
    uint32_t big = 2048;
    memcpy(grown.at(ADDR_CAP_W), &big, 4);
    memcpy(grown.at(ADDR_CAP_H), &big, 4);
    auto read3 = [&](uint32_t va, uint8_t *b, uint32_t n) { memcpy(b, grown.at(va), n); };
    check("immediates changed (ClassicAPI grew the buffer): still recognised", codeMatches(read3, &bad));

    if (!loadCode(img)) {
        check("client's layout code copied and relocated", false);
        return;
    }
    LayoutFn layout = (LayoutFn)(void *)reloc(ADDR_LAYOUT);
    SizeFn size = (SizeFn)(void *)reloc(ADDR_SIZE);
    MipsFn mips = (MipsFn)(void *)reloc(ADDR_MIPS);

    uint32_t cap = size(2, 512, 512);
    check("client's size for 512x512 32-bit: 10 table pointers + the mip chain",
          cap == 10 * 4 + 4 * (512 * 512 + 256 * 256 + 128 * 128 + 64 * 64 + 32 * 32 + 16 * 16 + 8 * 8 + 4 * 4 + 2 * 2 + 1));
    check("client's mip count for 1024x1024: 11", mips(1024, 1024) == 11);

    uint8_t *shared = guardedBuffer(cap);
    uint32_t S = (uint32_t)(uintptr_t)shared;
    auto csize = [&](uint32_t f, uint32_t w, uint32_t h) { return size(f, w, h); };

    // Unguarded: what the client would do with 1024x1024.
    uint32_t need = 0;
    check("1024x1024: spare", decide(2, 1024, 1024, S, S, 512, 512, csize, &need) == SPARE);
    check("  needs more than the shared buffer", need == size(2, 1024, 1024) && need > cap);
    std::vector<uint8_t> scratch(need);
    layout(2, 1024, 1024, (uint32_t)(uintptr_t)scratch.data());
    uint32_t last;
    memcpy(&last, scratch.data() + 10 * 4, 4);
    uint32_t last_unguarded = last - (uint32_t)(uintptr_t)scratch.data() + S;
    check("  unguarded, its last mip would start past the shared buffer's end", last_unguarded >= S + cap);

    // Guarded: lay out in the spare, table in the shared buffer, then write every mip through the table.
    uint8_t *spare = guardedBuffer(need);
    layoutInSpare(2, 1024, 1024, S, spare, layout, mips);
    uint32_t n = mips(1024, 1024);
    bool inside = true;
    uint32_t table[16];
    memcpy(table, shared, n * 4);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t w = 1024 >> i ? 1024 >> i : 1, bytes = w * w * 4;
        inside &= table[i] >= (uint32_t)(uintptr_t)spare && table[i] + bytes <= (uint32_t)(uintptr_t)spare + need;
    }
    check("guarded: every mip pointer in the shared table points into the spare", inside);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t w = 1024 >> i ? 1024 >> i : 1;
        memset((void *)(uintptr_t)table[i], 0xAB, w * w * 4); // a fault here ends the test
    }
    check("guarded: the whole 1024x1024 decode written, nothing past the spare", true);
    uint32_t t0;
    memcpy(&t0, shared, 4);
    check("guarded: the shared buffer holds only the table", t0 == table[0]);

    // A texture that fits: the client's own layout in the shared buffer, last mip inside.
    check("256x256: fits", decide(2, 256, 256, S, S, 512, 512, csize, &need) == PASS);
    layout(2, 256, 256, S);
    memcpy(&last, shared + 8 * 4, 4);
    check("  laid out inside the shared buffer", last > S && last + 4 <= S + cap);
    // Compressed formats (0, 1, 7: 4x4 blocks) take fewer bytes than 32-bit ones.
    check("format 0 smaller than format 2 (compared in bytes, not sides)", size(0, 1024, 1024) < size(2, 1024, 1024));
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0); // a fault in the client's code must not lose the output so far
    printf("test_texbuf\n");
    testDecide();
    const char *path = getenv("WOW_EXE") ? getenv("WOW_EXE") : "D:/OctoWoW/WoW.exe";
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("  (%s not found: real-client checks skipped)\n", path);
    } else {
        Image real;
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        real.mem.resize(n > 0x900000 ? n : 0x900000);
        fread(real.mem.data(), 1, n, f);
        fclose(f);
        testReal(real, path);
    }
    printf(g_failures ? "test_texbuf: %d FAILED\n" : "test_texbuf: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
