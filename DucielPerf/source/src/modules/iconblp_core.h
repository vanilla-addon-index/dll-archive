// 1.2 (an icon in a ground shape, iconTint): the grey copy of an icon texture, so a shape's
// colour tints it whole (a colour multiplied on the original only darkens it). No game calls;
// tests/test_shapeicon.cpp.
//
//   greyCopy(blp, size) -> a palettized BLP2 of the same size, grey, contrast stretched, with
//                          its mipmaps, black where the original is transparent (it is
//                          added to the ground's light); empty when the file is not one it reads (BLP2
//                          palettized or DXT1/3/5, 8 to 256 a side)
#pragma once

#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <vector>

namespace iconblp {

inline uint32_t u32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

// Luminance 0..255 of each texel of the first mipmap; empty: not read.
inline std::vector<uint8_t> luminance(const uint8_t *d, size_t n, uint32_t *w, uint32_t *h) {
    std::vector<uint8_t> out;
    if (n < 148 || memcmp(d, "BLP2", 4) != 0 || u32(d + 4) != 1) return out;
    *w = u32(d + 12), *h = u32(d + 16);
    const uint32_t ofs = u32(d + 20), len = u32(d + 84);
    if (*w < 8 || *h < 8 || *w > 256 || *h > 256 || (*w & (*w - 1)) || (*h & (*h - 1)) || ofs > n || len > n - ofs) return out;
    const uint32_t texels = *w * *h;
    auto lum = [](int r, int g, int b) { return (uint8_t)((r * 77 + g * 150 + b * 29) >> 8); };
    if (d[8] == 1) {
        if (n < 1172 || len < texels) return out;
        out.resize(texels);
        const uint32_t bits = d[9] == 1 || d[9] == 4 || d[9] == 8 ? d[9] : 0; // alpha, after the indices
        if (bits && len < texels + texels * bits / 8) return std::vector<uint8_t>();
        const uint8_t *al = d + ofs + texels;
        for (uint32_t i = 0; i < texels; i++) {
            const uint8_t *c = d + 148 + 4 * d[ofs + i]; // b, g, r, a
            const int a = bits == 8 ? al[i] : bits == 4 ? (al[i / 2] >> (i % 2 * 4) & 15) * 17 : bits == 1 ? (al[i / 8] >> i % 8 & 1) * 255 : 255;
            out[i] = (uint8_t)(lum(c[2], c[1], c[0]) * a / 255);
        }
    } else if (d[8] == 2) {
        const bool dxt1 = d[10] == 0;
        const uint32_t block = dxt1 ? 8 : 16, bw = *w / 4, bh = *h / 4;
        if (len < bw * bh * block) return out;
        out.resize(texels);
        for (uint32_t b = 0; b < bw * bh; b++) {
            const uint8_t *p = d + ofs + b * block + (dxt1 ? 0 : 8);
            const uint32_t c0 = p[0] | p[1] << 8, c1 = p[2] | p[3] << 8, bits = u32(p + 4);
            int c[4][3];
            const uint32_t in[2] = {c0, c1};
            for (int k = 0; k < 2; k++) {
                c[k][0] = (int)(in[k] >> 11) * 255 / 31;
                c[k][1] = (int)((in[k] >> 5) & 63) * 255 / 63;
                c[k][2] = (int)(in[k] & 31) * 255 / 31;
            }
            for (int q = 0; q < 3; q++) {
                const bool four = !dxt1 || c0 > c1; // else the 4th is transparent: black
                c[2][q] = four ? (2 * c[0][q] + c[1][q]) / 3 : (c[0][q] + c[1][q]) / 2;
                c[3][q] = four ? (c[0][q] + 2 * c[1][q]) / 3 : 0;
            }
            int a8[8] = {}; // DXT5: the block's alphas
            const uint8_t *q = p - 8;
            uint64_t ab = 0;
            if (!dxt1) {
                memcpy(&ab, q, 8);
                a8[0] = q[0], a8[1] = q[1];
                for (int k = 2; k < 8; k++)
                    a8[k] = q[0] > q[1] ? ((8 - k) * q[0] + (k - 1) * q[1]) / 7 : k < 6 ? ((6 - k) * q[0] + (k - 1) * q[1]) / 5 : k == 6 ? 0 : 255;
            }
            for (int i = 0; i < 16; i++) {
                const int a = dxt1 ? 255 : d[10] == 7 ? a8[ab >> (16 + 3 * i) & 7] : (int)(ab >> (4 * i) & 15) * 17;
                const int *k = c[(bits >> (2 * i)) & 3];
                out[((b / bw) * 4 + (uint32_t)i / 4) * *w + (b % bw) * 4 + (uint32_t)i % 4] =
                    (uint8_t)(lum(k[0], k[1], k[2]) * a / 255);
            }
        }
    }
    return out;
}

inline std::vector<uint8_t> greyCopy(const uint8_t *d, size_t n) {
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> l = luminance(d, n, &w, &h), out;
    if (l.empty()) return out;
    // The 2nd and 98th percentiles become black and white.
    std::vector<uint8_t> s = l;
    std::sort(s.begin(), s.end());
    const int lo = s[s.size() / 50], hi = s[s.size() - 1 - s.size() / 50];
    for (uint8_t &x : l) x = (uint8_t)std::min(255, std::max(0, ((int)x - lo) * 255 / std::max(1, hi - lo)));
    out.assign(1172, 0);
    auto put = [&](size_t at, uint32_t v) { memcpy(&out[at], &v, 4); };
    memcpy(&out[0], "BLP2", 4);
    put(4, 1);
    out[8] = 1, out[9] = 8, out[10] = 8, out[11] = 1; // palettized, 8-bit alpha, mipmaps
    put(12, w), put(16, h);
    for (uint32_t i = 0; i < 256; i++) put(148 + 4 * i, 0xFF000000u | i * 0x010101u);
    for (int level = 0; level < 16; level++) {
        const size_t o = out.size(), t = l.size();
        out.insert(out.end(), l.begin(), l.end());
        out.insert(out.end(), t, 255);
        put(20 + 4 * level, (uint32_t)o), put(84 + 4 * level, (uint32_t)(2 * t));
        if (w == 1 && h == 1) break;
        const uint32_t nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
        std::vector<uint8_t> m(nw * nh);
        for (uint32_t y = 0; y < nh; y++)
            for (uint32_t x = 0; x < nw; x++) {
                const uint32_t x0 = x * w / nw, y0 = y * h / nh, x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
                m[y * nw + x] = (uint8_t)((l[y0 * w + x0] + l[y0 * w + x1] + l[y1 * w + x0] + l[y1 * w + x1] + 2) / 4);
            }
        l.swap(m), w = nw, h = nh;
    }
    return out;
}

} // namespace iconblp
