// UI draw merge (0.9.65): one draw for consecutive UI batch entries that
// share texture, blend and shader state, in the same order as the client.
// Host-testable part (tests/test_uimerge.cpp); the detour is perf_uimerge.cpp.
// Background: docs/ui-frame-cost-analysis.md, "C. Merge draws" and
// docs/ui-batch-merge.md.
//
// The client draws a strata level's render batch (CRenderBatch, 0x76FB00)
// entry by entry. An entry is one textured region: a quad of 4 vertices whose
// positions, texcoords and colours live in the region object itself
// (0x772FD0 fills the entry). For every entry the client:
//
//   texture != previous entry's  -> render state 0x17 = texture
//   colour && blend < 2          -> render state 7 = 2 (alpha blend)
//   else blend != 0xB            -> render state 7 = blend
//                                   (0xB: leave state 7 as it is)
//   render state 0x3F = shader
//   GxPrimLockVertexPtrs(4, pos, 12, normal, 0, colour, colourStride, 0, 0, uv, 8, 0, 0)
//   GxPrimDrawElements(TRIANGLE_STRIP, 4, {0, 1, 2, 3})
//   GxPrimUnlockVertexPtrs()
//
// One draw call per region. drawEntries() keeps the client's state calls for
// the first entry of a run and draws the run as one triangle list from
// copied vertices, when every later entry of the run would set the same
// state the first one did (same texture, same resulting state 7, same
// shader) and needs the same vertex format (colour present or not, texcoords
// present or not). Triangles of one draw are rasterized and blended in
// order, so the picture is the same; a run of one entry is drawn exactly as
// the client does.
#pragma once

#include <stdint.h>
#include <string.h>

namespace uimerge {

// CRenderBatch entry, 0x1C bytes (entries at batch +0x10, count at +0x0C).
struct Entry {
    uint32_t texture;      // +0x00 texture handle (0x770700 of the region), render state 0x17
    const float *pos;      // +0x04 4 x C3Vector, stride 12 (region +0xD4)
    const float *uv;       // +0x08 4 x C2Vector, stride 8 (region +0x104)
    int32_t blend;         // +0x0C blend mode (region +0xD0), render state 7
    const uint32_t *color; // +0x10 colours (region +0xB8) or null (no colour)
    uint32_t colorStride;  // +0x14 0: one colour for the 4 vertices, 4: one per vertex
    uint32_t shader;       // +0x18 render state 0x3F (region +0x128)
};
#if UINTPTR_MAX == 0xFFFFFFFFu
static_assert(sizeof(Entry) == 0x1C, "CRenderBatch entry is 0x1C bytes");
#endif

constexpr uint32_t RS_BLEND = 7, RS_TEXTURE = 0x17, RS_SHADER = 0x3F;
constexpr uint32_t GX_TRIANGLES = 3, GX_TRIANGLE_STRIP = 4; // Gx prim types (0x80A14C: D3DPT_ + 1)
constexpr int32_t BLEND_KEEP = 0xB;                         // entry does not set state 7
constexpr int32_t BLEND_UNKNOWN = INT32_MIN;                // state 7 as the batch found it
constexpr uint32_t MAX_RUN = 2048;                          // quads per merged draw (8,192 vertices)

// State 7 after the client handles entry e, `cur` being state 7 before it.
inline int32_t blendAfter(const Entry &e, int32_t cur) {
    if (e.color && e.blend < 2) return 2;
    if (e.blend != BLEND_KEEP) return e.blend;
    return cur;
}

struct Scratch {
    float pos[MAX_RUN * 4 * 3];
    uint32_t color[MAX_RUN * 4];
    float uv[MAX_RUN * 4 * 2];
    uint16_t idx[MAX_RUN * 6]; // initIndices(): quad q -> 4q, 4q+1, 4q+2, 4q+2, 4q+1, 4q+3
};

// The triangle list of a merged run, with the strip's winding: a strip 0 1 2 3
// is drawn as triangles (0, 1, 2) and (2, 1, 3).
inline void initIndices(Scratch &s) {
    for (uint32_t q = 0; q < MAX_RUN; q++) {
        const uint16_t b = (uint16_t)(q * 4);
        uint16_t *p = s.idx + q * 6;
        p[0] = b, p[1] = b + 1, p[2] = b + 2, p[3] = b + 2, p[4] = b + 1, p[5] = b + 3;
    }
}

struct Stats {
    uint64_t batches; // batches with at least one entry
    uint64_t quads;   // entries drawn
    uint64_t draws;   // draw calls issued for them
    uint64_t merged;  // draws that covered more than one entry
};

// Can b be drawn in the same call as the run that starts with a, state 7
// being `blend` after a?
inline bool sameRun(const Entry &a, const Entry &b, int32_t blend) {
    return b.texture == a.texture && b.shader == a.shader && blendAfter(b, blend) == blend &&
           (b.color != nullptr) == (a.color != nullptr) && (b.uv != nullptr) == (a.uv != nullptr) && b.pos;
}

// Draws n entries. G provides (all as the client calls them):
//   setPtr(rs, v)  0x589E80     setInt(rs, v)  0x589E60
//   drawQuad(e)    the client's lock / strip draw / unlock of one entry
//   drawList(quads, pos, color or null, uv or null, idx)
//                  lock 4*quads vertices (pos stride 12, colour stride 4, uv stride 8),
//                  draw 6*quads indices as a triangle list, unlock
// The caller does the state push and the four state resets before, and the
// pop after, like the client (only when n > 0).
template <class G>
void drawEntries(const Entry *e, uint32_t n, G &g, bool merge, Scratch &s, Stats &st) {
    if (!n) return;
    st.batches++;
    st.quads += n;
    uint32_t tex = 0xFFFFFFFFu; // the client's "previous texture" starts at -1
    int32_t blend = BLEND_UNKNOWN;
    uint32_t i = 0;
    while (i < n) {
        const Entry &a = e[i];
        if (a.texture != tex) {
            tex = a.texture;
            g.setPtr(RS_TEXTURE, tex);
        }
        if (a.color && a.blend < 2) g.setInt(RS_BLEND, 2);
        else if (a.blend != BLEND_KEEP) g.setInt(RS_BLEND, a.blend);
        blend = blendAfter(a, blend);
        g.setPtr(RS_SHADER, a.shader);

        uint32_t j = i + 1;
        if (merge && a.pos)
            while (j < n && j - i < MAX_RUN && sameRun(a, e[j], blend)) j++;
        st.draws++;
        if (j == i + 1) {
            g.drawQuad(a);
            i = j;
            continue;
        }
        const uint32_t k = j - i;
        st.merged++;
        for (uint32_t q = 0; q < k; q++) {
            const Entry &b = e[i + q];
            memcpy(s.pos + q * 12, b.pos, 12 * sizeof(float));
            if (a.uv) memcpy(s.uv + q * 8, b.uv, 8 * sizeof(float));
            if (a.color)
                for (uint32_t v = 0; v < 4; v++)
                    s.color[q * 4 + v] = *(const uint32_t *)((const uint8_t *)b.color + v * b.colorStride);
        }
        g.drawList(k, s.pos, a.color ? s.color : nullptr, a.uv ? s.uv : nullptr, s.idx);
        i = j;
    }
}

} // namespace uimerge
