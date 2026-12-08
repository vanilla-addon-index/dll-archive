// Read-only MPQ (v1) reader, taken from tools/mpqcat/mpqcat.cpp and made into a
// reusable class: open an archive once, then look up and extract many files.
// Compression: zlib only (0x02); single-unit or sectored; encrypted files supported.
// Anything else (PKWARE implode, bzip2, ADPCM) fails the extract, which the caller counts.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <string>
#include <vector>
#include "libdeflate.h"

namespace mpq {

inline uint32_t *table() {
    static uint32_t T[0x500];
    static bool init = false;
    if (!init) {
        uint32_t seed = 0x00100001;
        for (int i = 0; i < 0x100; i++)
            for (int j = i, k = 0; k < 5; k++, j += 0x100) {
                seed = (seed * 125 + 3) % 0x2AAAAB;
                uint32_t a = (seed & 0xFFFF) << 16;
                seed = (seed * 125 + 3) % 0x2AAAAB;
                T[j] = a | (seed & 0xFFFF);
            }
        init = true;
    }
    return T;
}
inline uint32_t hashS(const char *s, uint32_t type) {
    uint32_t *T = table();
    uint32_t s1 = 0x7FED7FED, s2 = 0xEEEEEEEE;
    for (; *s; s++) {
        uint32_t c = (uint8_t)toupper((uint8_t)*s);
        if (c == '/') c = '\\';
        s1 = T[type * 0x100 + c] ^ (s1 + s2);
        s2 = c + s1 + s2 + (s2 << 5) + 3;
    }
    return s1;
}
inline void decrypt(uint32_t *d, size_t n, uint32_t key) {
    uint32_t *T = table();
    uint32_t s = 0xEEEEEEEE;
    for (size_t i = 0; i < n; i++) {
        s += T[0x400 + (key & 0xFF)];
        uint32_t c = d[i] ^ (key + s);
        key = ((~key << 0x15) + 0x11111111) | (key >> 0x0B);
        s = c + s + (s << 5) + 3;
        d[i] = c;
    }
}

struct Archive {
    std::string path, name;
    FILE *f = nullptr;
    long long base = -1;
    uint32_t sec = 0, hcount = 0, bcount = 0;
    std::vector<uint32_t> ht, bt;
    libdeflate_decompressor *z = nullptr;

    ~Archive() { if (f) fclose(f); if (z) libdeflate_free_decompressor(z); }

    bool rd(long long off, void *buf, size_t n) { _fseeki64(f, off, SEEK_SET); return fread(buf, 1, n, f) == n; }

    bool open(const std::string &p) {
        path = p;
        size_t s = p.find_last_of("\\/");
        name = s == std::string::npos ? p : p.substr(s + 1);
        f = fopen(p.c_str(), "rb");
        if (!f) return false;
        uint8_t h[32];
        for (long long o = 0; o < (1LL << 31); o += 0x200) {
            if (!rd(o, h, 32)) break;
            if (!memcmp(h, "MPQ\x1a", 4)) { base = o; break; }
        }
        if (base < 0) return false;
        uint16_t secShift; uint32_t hpos, bpos;
        memcpy(&secShift, h + 0x0E, 2); memcpy(&hpos, h + 0x10, 4); memcpy(&bpos, h + 0x14, 4);
        memcpy(&hcount, h + 0x18, 4); memcpy(&bcount, h + 0x1C, 4);
        sec = 512u << secShift;
        ht.resize(hcount * 4); bt.resize(bcount * 4);
        if (!rd(base + hpos, ht.data(), hcount * 16)) return false;
        decrypt(ht.data(), hcount * 4, hashS("(hash table)", 3));
        if (!rd(base + bpos, bt.data(), bcount * 16)) return false;
        decrypt(bt.data(), bcount * 4, hashS("(block table)", 3));
        z = libdeflate_alloc_decompressor();
        return true;
    }

    // Block index of a live file, or -1 (absent or deleted).
    int64_t find(const char *fname) const {
        if (!hcount) return -1;
        uint32_t i0 = hashS(fname, 0) % hcount, a = hashS(fname, 1), b = hashS(fname, 2);
        for (uint32_t i = i0, n = 0; n < hcount; i = (i + 1) % hcount, n++) {
            const uint32_t *e = &ht[i * 4];
            if (e[3] == 0xFFFFFFFF) break;
            if (e[0] == a && e[1] == b && e[3] != 0xFFFFFFFE) {
                if (e[3] >= bcount) return -1;
                if (!(bt[e[3] * 4 + 3] & 0x80000000)) return -1;
                return e[3];
            }
        }
        return -1;
    }
    bool has(const char *fname) const { return find(fname) >= 0; }

    // Uncompressed size without extracting (0 when absent).
    uint32_t size(const char *fname) const {
        int64_t blk = find(fname);
        return blk < 0 ? 0 : bt[blk * 4 + 2];
    }

    bool unpack(const uint8_t *in, uint32_t inlen, uint8_t *o, uint32_t olen) {
        if (inlen == olen) { memcpy(o, in, olen); return true; }
        if (!inlen || in[0] != 0x02) return false;
        size_t got = 0;
        return libdeflate_zlib_decompress(z, in + 1, inlen - 1, o, olen, &got) == LIBDEFLATE_SUCCESS && got == olen;
    }

    // Extract a file; maxBytes > 0 stops after that many leading bytes (sectored files only
    // decode the sectors needed, used to read BLP headers cheaply).
    bool read(const char *fname, std::vector<uint8_t> &out, uint32_t maxBytes = 0) {
        int64_t blk = find(fname);
        if (blk < 0) return false;
        const uint32_t *be = &bt[blk * 4];
        uint32_t pos = be[0], csize = be[1], fsize = be[2], flags = be[3];
        if (flags & 0x100) return false;                       // PKWARE implode
        const char *bn = strrchr(fname, '\\'); bn = bn ? bn + 1 : fname;
        uint32_t key = hashS(bn, 3);
        if (flags & 0x20000) key = (key + pos) ^ fsize;
        bool enc = flags & 0x10000;
        out.assign(fsize, 0);
        if (flags & 0x01000000 || !(flags & 0x200)) {         // single unit or stored
            std::vector<uint8_t> buf(csize);
            if (!rd(base + pos, buf.data(), csize)) return false;
            if (enc) decrypt((uint32_t *)buf.data(), csize / 4, key);
            if (!(flags & 0x200)) { memcpy(out.data(), buf.data(), fsize < csize ? fsize : csize); return true; }
            return unpack(buf.data(), csize, out.data(), fsize);
        }
        uint32_t ns = (fsize + sec - 1) / sec;
        std::vector<uint32_t> off(ns + 1);
        if (!rd(base + pos, off.data(), (ns + 1) * 4)) return false;
        if (enc) decrypt(off.data(), ns + 1, key - 1);
        uint32_t want = maxBytes && maxBytes < fsize ? (maxBytes + sec - 1) / sec : ns;
        std::vector<uint8_t> buf;
        for (uint32_t s = 0; s < want; s++) {
            uint32_t olen = s + 1 < ns ? sec : fsize - s * sec;
            if (off[s + 1] < off[s] || off[s + 1] > csize) return false;
            buf.resize(off[s + 1] - off[s]);
            if (!rd(base + pos + off[s], buf.data(), buf.size())) return false;
            if (enc) decrypt((uint32_t *)buf.data(), buf.size() / 4, key + s);
            if (!unpack(buf.data(), buf.size(), &out[s * sec], olen)) return false;
        }
        if (want < ns) out.resize(want * sec);
        return true;
    }

    // Names from (listfile), one per line.
    std::vector<std::string> listfile() {
        std::vector<uint8_t> d;
        std::vector<std::string> names;
        if (!read("(listfile)", d)) return names;
        std::string cur;
        for (uint8_t c : d) {
            if (c == '\r' || c == '\n' || c == ';') { if (!cur.empty()) names.push_back(cur); cur.clear(); }
            else cur += (char)c;
        }
        if (!cur.empty()) names.push_back(cur);
        return names;
    }
};

} // namespace mpq
