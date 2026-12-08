// Test for the UI draw merge (src/modules/uimerge_core.h, perf_uimerge.cpp).
//
// A fake Gx records what the GPU would rasterize: for every triangle, in
// order, the render states in force (texture 0x17, blend 7, shader 0x3F) and
// its three vertices (position, colour or none, texcoord or none), with the
// D3D strip rule (odd triangles of a strip are drawn as (2, 1, 3)). The
// client's per-entry draw (merge off, which is a port of 0x76FB00's loop) and
// the merged draw must give the same triangle list, triangle for triangle,
// on random batches built like the client's (sorted by texture, regions
// sharing textures, blend modes 0-6 and 0xB, colours absent / one / per
// vertex, shader values), with fewer draw calls. Then the byte check, against
// WoW.exe when it is found (WOW_EXE or D:/OctoWoW/WoW.exe).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <random>
#include <vector>

#include "../src/modules/uimerge_bytes.h"
#include "../src/modules/uimerge_core.h"

using namespace uimerge;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-66s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

struct Vtx {
    float p[3];
    bool has_c;
    uint32_t c;
    bool has_uv;
    float uv[2];
    bool operator==(const Vtx &o) const {
        return !memcmp(p, o.p, sizeof p) && has_c == o.has_c && (!has_c || c == o.c) && has_uv == o.has_uv &&
               (!has_uv || !memcmp(uv, o.uv, sizeof uv));
    }
};
struct Tri {
    uint32_t tex, shader;
    int32_t blend;
    Vtx v[3];
    bool operator==(const Tri &o) const {
        return tex == o.tex && shader == o.shader && blend == o.blend && v[0] == o.v[0] && v[1] == o.v[1] &&
               v[2] == o.v[2];
    }
};

struct FakeGx {
    uint32_t tex = 0xDEAD, shader = 0xBEEF;
    int32_t blend = 77; // whatever the batch found
    uint32_t draws = 0, state_calls = 0;
    std::vector<Tri> tris;

    void setPtr(uint32_t rs, uint32_t v) {
        state_calls++;
        if (rs == RS_TEXTURE) tex = v;
        else if (rs == RS_SHADER) shader = v;
        else abort();
    }
    void setInt(uint32_t rs, int32_t v) {
        state_calls++;
        if (rs != RS_BLEND) abort();
        blend = v;
    }
    // Vertex i of a lock: pos stride 12, colour with its stride, uv stride 8.
    static Vtx vtx(const float *pos, const uint32_t *color, uint32_t cstride, const float *uv, uint32_t i) {
        Vtx v{};
        memcpy(v.p, pos + i * 3, sizeof v.p);
        v.has_c = color != nullptr;
        if (color) v.c = *(const uint32_t *)((const uint8_t *)color + i * cstride);
        v.has_uv = uv != nullptr;
        if (uv) memcpy(v.uv, uv + i * 2, sizeof v.uv);
        return v;
    }
    void tri(const Vtx &a, const Vtx &b, const Vtx &c) { tris.push_back({tex, shader, blend, {a, b, c}}); }
    void drawQuad(const Entry &e) {
        draws++;
        static const uint16_t strip[4] = {0, 1, 2, 3}; // 0x878CDC
        Vtx q[4];
        for (int i = 0; i < 4; i++) q[i] = vtx(e.pos, e.color, e.colorStride, e.uv, strip[i]);
        tri(q[0], q[1], q[2]);
        tri(q[2], q[1], q[3]); // D3D strip: odd triangle reversed
    }
    void drawList(uint32_t quads, const float *pos, const uint32_t *color, const float *uv, const uint16_t *idx) {
        draws++;
        for (uint32_t t = 0; t < quads * 2; t++) {
            const uint16_t *k = idx + t * 3;
            if (k[0] >= quads * 4 || k[1] >= quads * 4 || k[2] >= quads * 4) abort();
            tri(vtx(pos, color, 4, uv, k[0]), vtx(pos, color, 4, uv, k[1]), vtx(pos, color, 4, uv, k[2]));
        }
    }
};

// FakeRegion storage like the client's: each entry points into its own region.
struct FakeRegion {
    float pos[12], uv[8];
    uint32_t color[4];
};

static Scratch g_scratch;

struct Result {
    std::vector<Tri> tris;
    uint32_t draws;
    Stats st;
};
static Result run(const std::vector<Entry> &e, bool merge) {
    FakeGx g;
    Result r{};
    drawEntries(e.data(), (uint32_t)e.size(), g, merge, g_scratch, r.st);
    r.tris = std::move(g.tris);
    r.draws = g.draws;
    return r;
}

static void randomBatch(std::mt19937 &rng, std::vector<FakeRegion> &regions, std::vector<Entry> &e, int n,
                        int textures, bool sort) {
    std::uniform_real_distribution<float> f(-1000, 1000);
    regions.assign(n, FakeRegion{});
    e.assign(n, Entry{});
    // Like a pfUI plate layer: mostly the same blend, a few with colours, a few gradients.
    for (int i = 0; i < n; i++) {
        FakeRegion &r = regions[i];
        for (float &x : r.pos) x = f(rng);
        for (float &x : r.uv) x = f(rng);
        for (uint32_t &c : r.color) c = rng();
        Entry &x = e[i];
        x.texture = 0x1000 + (rng() % textures) * 0x40;
        x.pos = r.pos;
        x.uv = rng() % 50 ? r.uv : nullptr;
        const int32_t blends[] = {0, 1, 2, 2, 2, 2, 3, 4, 6, BLEND_KEEP, BLEND_KEEP};
        x.blend = blends[rng() % (sizeof blends / sizeof blends[0])];
        const uint32_t cm = rng() % 4;
        x.color = cm == 0 ? nullptr : r.color;
        x.colorStride = cm == 3 ? 4 : 0;
        x.shader = rng() % 8 ? 0 : 1 + rng() % 2;
    }
    if (sort)
        std::sort(e.begin(), e.end(), [](const Entry &a, const Entry &b) { return a.texture < b.texture; });
}

int main() {
    initIndices(g_scratch);
    std::mt19937 rng(12345);

    printf("merged draws give the same triangles as the client's:\n");
    {
        bool same = true, fewer = true;
        uint64_t q = 0, d_client = 0, d_merged = 0;
        std::vector<FakeRegion> regions;
        std::vector<Entry> e;
        for (int it = 0; it < 4000 && same; it++) {
            const int n = it < 3000 ? 1 + (int)(rng() % 60) : (int)(rng() % 6000);
            randomBatch(rng, regions, e, n, 1 + (int)(rng() % 12), rng() % 4 != 0);
            Result a = run(e, false), b = run(e, true);
            same = a.tris == b.tris && a.st.quads == b.st.quads;
            fewer = fewer && b.draws <= a.draws && a.draws == (uint32_t)n && b.st.draws == b.draws;
            q += n, d_client += a.draws, d_merged += b.draws;
            if (!same) printf("    batch %d (%d entries): %zu vs %zu triangles\n", it, n, a.tris.size(), b.tris.size());
        }
        check("4,000 random batches: identical triangle lists and states", same);
        check("merged never draws more, client draws one per entry", fewer);
        printf("    %llu quads: %llu draws entry by entry, %llu merged\n", (unsigned long long)q,
               (unsigned long long)d_client, (unsigned long long)d_merged);
    }

    printf("run rules:\n");
    {
        FakeRegion r[4] = {};
        for (int i = 0; i < 4; i++)
            for (int k = 0; k < 12; k++) r[i].pos[k] = (float)(i * 100 + k);
        auto mk = [&](int i, uint32_t tex, int32_t blend, bool col, uint32_t shader) {
            return Entry{tex, r[i].pos, r[i].uv, blend, col ? r[i].color : nullptr, 0, shader};
        };
        std::vector<Entry> e = {mk(0, 1, 2, false, 0), mk(1, 1, 2, false, 0), mk(2, 1, 2, false, 0),
                                mk(3, 1, 2, false, 0)};
        check("4 same-state quads: one draw", run(e, true).draws == 1);
        e[2].blend = BLEND_KEEP;
        check("blend 0xB keeps state 7: still one draw", run(e, true).draws == 1);
        {
            std::vector<Entry> c = {mk(0, 1, 2, true, 0), mk(1, 1, 2, true, 0), mk(2, 1, 1, true, 0),
                                    mk(3, 1, 0, true, 0)}; // colour + blend < 2 -> state 7 = 2
            check("colour with blend < 2 forces blend 2: still one draw", run(c, true).draws == 1);
        }
        e[2] = mk(2, 1, 1, false, 0);
        check("other blend breaks the run: 3 draws", run(e, true).draws == 3);
        e[2] = mk(2, 2, 2, false, 0);
        check("other texture breaks the run: 3 draws", run(e, true).draws == 3);
        e[2] = mk(2, 1, 2, false, 5);
        check("other shader breaks the run: 3 draws", run(e, true).draws == 3);
        e[2] = mk(2, 1, 2, true, 0);
        check("colour present vs absent breaks the run: 3 draws", run(e, true).draws == 3);
        e = {mk(0, 1, BLEND_KEEP, false, 0), mk(1, 1, BLEND_KEEP, false, 0)};
        check("0xB at batch start (state 7 inherited): one draw", run(e, true).draws == 1);
    }

    printf("long runs are split at MAX_RUN:\n");
    {
        std::vector<FakeRegion> regions(MAX_RUN * 2 + 5);
        std::vector<Entry> e;
        for (FakeRegion &r : regions) e.push_back(Entry{7, r.pos, r.uv, 2, nullptr, 0, 0});
        Result a = run(e, false), b = run(e, true);
        check("2*MAX_RUN+5 same-state quads: 3 draws, same triangles", b.draws == 3 && a.tris == b.tris);
    }

    printf("byte check:\n");
    {
        std::vector<uint8_t> copy(k_render, k_render + sizeof k_render);
        check("client bytes match", checkRegion(k_regions[0], copy.data()) < 0);
        copy[0] = 0xE9, copy[1] = 1, copy[2] = 2, copy[3] = 3, copy[4] = 4;
        check("another DLL's jump at the start is accepted", checkRegion(k_regions[0], copy.data()) < 0);
        copy[0x40] ^= 1;
        check("a changed byte inside is refused", checkRegion(k_regions[0], copy.data()) == 0x40);
        const char *exe = getenv("WOW_EXE");
        if (!exe) exe = "D:/OctoWoW/WoW.exe";
        FILE *f = fopen(exe, "rb");
        if (!f) {
            printf("  (WoW.exe not found: real bytes not checked)\n");
        } else {
            std::vector<uint8_t> d;
            fseek(f, 0, SEEK_END);
            d.resize(ftell(f));
            fseek(f, 0, SEEK_SET);
            fread(d.data(), 1, d.size(), f);
            fclose(f);
            uint32_t pe = *(uint32_t *)&d[0x3C];
            uint16_t ns = *(uint16_t *)&d[pe + 6], osz = *(uint16_t *)&d[pe + 20];
            uint32_t base = *(uint32_t *)&d[pe + 24 + 28], st = pe + 24 + osz;
            bool all = true;
            for (const auto &r : k_regions) {
                bool found = false;
                for (int i = 0; i < ns; i++) {
                    const uint8_t *s = &d[st + 40 * i];
                    uint32_t vs = *(uint32_t *)(s + 8), va = *(uint32_t *)(s + 12), rp = *(uint32_t *)(s + 20);
                    uint32_t v = r.addr - base;
                    if (v >= va && v + r.len <= va + vs) {
                        found = true;
                        all = all && checkRegion(r, &d[v - va + rp]) < 0;
                    }
                }
                all = all && found;
            }
            check("WoW.exe 5875 matches every region", all);
        }
    }

    printf(g_failures ? "test_uimerge: %d FAILED\n" : "test_uimerge: all ok\n", g_failures);
    return g_failures ? 1 : 0;
}
