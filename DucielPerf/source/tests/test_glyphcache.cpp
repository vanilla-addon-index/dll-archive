// Test for the glyph cache page patch (src/modules/glyphcache_core.h).
// Runs on a fake image built from the expected bytes, and on the real
// WoW.exe when found (WOW_EXE, else D:/OctoWoW/WoW.exe).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

#include "../src/modules/glyphcache_core.h"

using namespace glyphcache;

static int g_failures;

static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

// Client image from 0x400000; file offset == VA - 0x400000 for .text/.rdata.
struct Image {
    std::vector<uint8_t> mem;
    int writes = 0;
    uint8_t *at(uint32_t va) { return &mem[va - 0x400000]; }
};

static const uint32_t STAGING = 0x12340000, VSCALE = 0x12380010;

static uint32_t get32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static void testPatch(Image &img, const char *label) {
    printf(" %s\n", label);
    auto read = [&](uint32_t va, uint8_t *b, uint32_t n) { memcpy(b, img.at(va), n); };
    auto write = [&](uint32_t va, const uint8_t *b, uint32_t n) {
        img.writes++;
        memcpy(img.at(va), b, n);
    };
    int bad = -2;
    check("game's bytes recognised at every site", check(read, STAGING, VSCALE, &bad) == ORIGINAL);
    check("game's CreateTexture calls 0x58AA30",
          0x5CF50F + get32(img.at(0x5CF50B)) == ADDR_TEX_CREATE);

    std::vector<uint8_t> before = img.mem;
    check("applied", apply(read, write, STAGING, VSCALE, &bad) && img.writes == N_SITES);
    check("recognised as patched", check(read, STAGING, VSCALE) == PATCHED);

    // Every byte outside the sites is unchanged.
    std::vector<uint8_t> masked = img.mem;
    for (int i = 0; i < N_SITES; i++)
        memcpy(&masked[k_sites[i].va - 0x400000], &before[k_sites[i].va - 0x400000], k_sites[i].len);
    check("nothing written outside the sites", masked == before);

    check("rows: mov eax,0x400", get32(img.at(0x5CF374)) == PAGE_H);
    const uint8_t *t = img.at(0x5CF501);
    check("texture: mov edx,0x400 (height)", t[0] == 0xBA && get32(t + 1) == 0x400);
    check("texture: push 2", t[5] == 0x6A && t[6] == 2);
    check("texture: mov ecx,0x100 (width)", t[7] == 0xB9 && get32(t + 8) == 0x100);
    check("texture: call 0x58AA30", t[12] == 0xE8 && 0x5CF501 + 17 + get32(t + 13) == ADDR_TEX_CREATE);
    check("texture: pop esi; pop ebp; ret 4",
          t[17] == 0x5E && t[18] == 0x5D && t[19] == 0xC2 && t[20] == 4 && t[21] == 0);
    bool nops = true;
    for (int i = 22; i < 31; i++) nops &= t[i] == 0x90;
    check("texture: rest of the padding is nop", nops);
    check("callback returns our buffer", get32(img.at(0x5CF596)) == STAGING);
    check("RefreshNode writes into our buffer", get32(img.at(0x5CF61E)) == STAGING);
    check("FlushDirty: bottom 0x400, right 0x100",
          get32(img.at(0x5CFC63)) == 0x400 && get32(img.at(0x5CFC68)) == 0x100);
    check("tex coords: both V multiplies use our 1/1024",
          get32(img.at(0x5C7FB1)) == VSCALE && get32(img.at(0x5C7FD9)) == VSCALE);
    check("tex coords: both U multiplies keep 0x80A8AC",
          get32(img.at(0x5C7FBD)) == 0x80A8AC && get32(img.at(0x5C7FF1)) == 0x80A8AC);

    int w = img.writes;
    check("second apply refused, nothing written", !apply(read, write, STAGING, VSCALE) && img.writes == w);
}

int main() {
    printf("test_glyphcache\n");
    check("staging buffer is 256 x 1024 x 2 bytes", STAGING_SIZE == 0x80000);

    // --- Fake image: the expected bytes at each site, 0xCC elsewhere.
    Image fake;
    fake.mem.assign(0x900000, 0xCC);
    for (int i = 0; i < N_SITES; i++) memcpy(fake.at(k_sites[i].va), k_sites[i].orig, k_sites[i].len);
    // The U scales sit next to the V ones in the real code and must stay.
    const uint8_t fld[] = {0xD9, 0x05, 0xAC, 0xA8, 0x80, 0x00};  // fld dword [0x80A8AC]
    const uint8_t fmul[] = {0xD8, 0x0D, 0xAC, 0xA8, 0x80, 0x00}; // fmul dword [0x80A8AC]
    memcpy(fake.at(0x5C7FBB), fld, 6);
    memcpy(fake.at(0x5C7FEF), fmul, 6);
    Image fake2 = fake;
    testPatch(fake, "fake image");

    // One site changed by another DLL: nothing written at all.
    fake2.at(0x5CFC63)[1] = 0x02;
    auto read2 = [&](uint32_t va, uint8_t *b, uint32_t n) { memcpy(b, fake2.at(va), n); };
    auto write2 = [&](uint32_t va, const uint8_t *b, uint32_t n) { fake2.writes++; };
    int bad = -2;
    check("one site differs: refused", !apply(read2, write2, STAGING, VSCALE, &bad));
    check("one site differs: nothing written", fake2.writes == 0);
    check("one site differs: that site is named", bad == 4);

    // --- Real client.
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
        // The client's staging buffer is referenced only by the two patched sites.
        int refs = 0;
        for (long i = 0; i + 4 <= n; i++)
            if (get32(&real.mem[i]) == 0xC2BA48) refs++;
        check("0xC2BA48 referenced exactly twice in WoW.exe", refs == 2);
        testPatch(real, path);
    }

    printf(g_failures ? "test_glyphcache: %d FAILED\n" : "test_glyphcache: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
