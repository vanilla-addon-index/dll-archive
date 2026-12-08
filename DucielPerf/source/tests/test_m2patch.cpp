// Test for the M2 material patch (src/modules/m2patch_core.h) and shapes drawn on top.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

#include "../src/modules/ringmodel.h"

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static std::vector<uint8_t> readFile(const char *path) {
    std::vector<uint8_t> v;
    FILE *f = fopen(path, "rb");
    if (!f) return v;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    v.resize((size_t)n);
    if (fread(v.data(), 1, (size_t)n, f) != (size_t)n) v.clear();
    fclose(f);
    return v;
}

static bool allHave(const std::vector<uint8_t> &m, uint16_t flag, int *count) {
    uint32_t c, o;
    if (!m2patch::materials(m.data(), m.size(), &c, &o)) return false;
    *count = (int)c;
    for (uint32_t i = 0; i < c; i++) {
        uint16_t f;
        memcpy(&f, &m[o + 4 * i], 2);
        if (!(f & flag)) return false;
    }
    return true;
}

int main() {
    printf("test_m2patch\n");
    // The world marker model (6 materials: 0x17, 0x17, 0x13, 0x15, 0x15, 0x15).
    std::vector<uint8_t> wm = readFile("assets/files/Spells/Raid_UI_FX_Cyan.m2");
    check("marker model read", wm.size() > 1000);
    std::vector<uint8_t> top = wm;
    int changed = m2patch::orMaterialFlags(top.data(), top.size(), m2patch::NO_DEPTH_TEST);
    int n = 0;
    check("marker: every material gets no depth test", changed == 6 && allHave(top, m2patch::NO_DEPTH_TEST, &n) && n == 6);
    size_t diff = 0;
    for (size_t i = 0; i < wm.size(); i++) diff += wm[i] != top[i];
    check("marker: only the 6 flag bytes differ", top.size() == wm.size() && diff == 6);
    check("patching again changes nothing", m2patch::orMaterialFlags(top.data(), top.size(), m2patch::NO_DEPTH_TEST) == 0);

    // Not an M2, cut short, materials past the end: left alone.
    uint8_t junk[0x100] = {};
    check("not an M2: untouched", m2patch::orMaterialFlags(junk, sizeof junk, 8) == 0);
    check("cut short: untouched", m2patch::orMaterialFlags(wm.data(), 0x60, 8) == 0);
    std::vector<uint8_t> bad = wm;
    uint32_t big = 0x7FFFFFF0;
    memcpy(&bad[m2patch::HDR_MATERIALS + 4], &big, 4);
    check("materials past the end: untouched", m2patch::orMaterialFlags(bad.data(), bad.size(), 8) == 0);
    check("null: untouched", m2patch::orMaterialFlags(nullptr, 100, 8) == 0);

    // Generated shapes: `top` sets the bit, the rest of the file is the same.
    ringmodel::ShapeSpec s = {};
    s.kind = ringmodel::CONE, s.a = 20, s.b = 60, s.c = 0, s.r = 1, s.fill = 0.25f, s.edge = 0.9f;
    std::vector<uint8_t> plain = ringmodel::filledModel(s);
    s.top = true;
    std::vector<uint8_t> over = ringmodel::filledModel(s);
    int pn = 0;
    check("shape on top: no depth test", allHave(over, m2patch::NO_DEPTH_TEST, &pn) && pn == 1);
    check("shape not on top: depth test kept", !allHave(plain, m2patch::NO_DEPTH_TEST, &pn));
    diff = 0;
    for (size_t i = 0; i < plain.size() && i < over.size(); i++) diff += plain[i] != over[i];
    check("shape on top: one byte differs", plain.size() == over.size() && diff == 1);
    printf(g_failures ? "FAILED (%d)\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
