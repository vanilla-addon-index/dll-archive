// assetaudit: offline scan of a WoW 1.12 Data folder that resolves the final version of
// every M2 across the patch chain and ranks models by per-frame cost drivers.
//
//   assetaudit scan   <Data dir> <models.csv> [textures.csv] [top.md]
//   assetaudit verify <Data dir> <file.m2> [...]   header arrays sorted by file offset,
//                                                   with the element size each gap implies
//
// Patch chain (first archive that has the file wins, same as the client):
//   patch-O, patch-9..1 (whichever exist), patch.MPQ, then the base archives.
// Archives named patch-*.mpq are OctoWoW's; patch.MPQ and the base archives are stock 1.12.
#include <stdio.h>
#include <stdlib.h>
#include <algorithm>
#include <map>
#include <string>
#include <vector>
#include "mpq.h"
#include "m2.h"

struct Arc { mpq::Archive a; bool octo; };

static std::string upper(std::string s) {
    for (char &c : s) { c = (char)toupper((uint8_t)c); if (c == '/') c = '\\'; }
    return s;
}

static std::vector<Arc *> openChain(const std::string &dir) {
    std::vector<std::pair<std::string, bool>> names = {{"patch-O.mpq", true}};
    for (int i = 9; i >= 1; i--) names.push_back({"patch-" + std::to_string(i) + ".mpq", true});
    names.push_back({"patch.MPQ", false});
    for (const char *b : {"model.MPQ", "texture.MPQ", "wmo.MPQ", "terrain.MPQ", "misc.MPQ", "interface.MPQ",
                          "base.MPQ", "dbc.MPQ", "fonts.MPQ", "sound.MPQ", "speech.MPQ", "backup.MPQ"})
        names.push_back({b, false});
    std::vector<Arc *> chain;
    for (auto &n : names) {
        Arc *a = new Arc();
        a->octo = n.second;
        if (a->a.open(dir + "\\" + n.first)) chain.push_back(a);
        else delete a;
    }
    return chain;
}

// First archive in the chain holding the file (nullptr if none).
static Arc *resolve(std::vector<Arc *> &chain, const std::string &name, int *copies = nullptr, bool *inStock = nullptr) {
    Arc *first = nullptr;
    int n = 0; bool stock = false;
    for (Arc *a : chain)
        if (a->a.has(name.c_str())) {
            if (!first) first = a;
            n++;
            if (!a->octo) stock = true;
        }
    if (copies) *copies = n;
    if (inStock) *inStock = stock;
    return first;
}

static int verify(std::vector<Arc *> &chain, int argc, char **argv) {
    for (int i = 0; i < argc; i++) {
        // "archive|path" reads that archive's copy instead of the chain's final one.
        std::string arg = argv[i], path = arg;
        Arc *a = nullptr;
        size_t bar = arg.find('|');
        if (bar != std::string::npos) {
            path = arg.substr(bar + 1);
            for (Arc *c : chain) if (upper(c->a.name) == upper(arg.substr(0, bar)) && c->a.has(path.c_str())) a = c;
        } else a = resolve(chain, path);
        argv[i] = (char *)strdup(path.c_str());
        std::vector<uint8_t> d;
        if (!a || !a->a.read(argv[i], d)) { printf("%s: not found / unreadable\n", arg.c_str()); continue; }
        printf("== %s (%s, %zu bytes, magic %.4s, version %u)\n", argv[i], a->a.name.c_str(), d.size(),
               (const char *)d.data(), m2::u32(d, 4));
        struct Row { const char *name; uint32_t n, ofs, elem; };
        std::vector<Row> rows;
        for (const m2::Field &f : m2::kFields) rows.push_back({f.name, m2::u32(d, f.hdr), m2::u32(d, f.hdr + 4), f.elem});
        std::sort(rows.begin(), rows.end(), [](const Row &x, const Row &y) { return x.ofs < y.ofs; });
        printf("  %-20s %7s %9s %9s %8s\n", "array", "count", "offset", "implied", "expected");
        for (size_t r = 0; r < rows.size(); r++) {
            if (!rows[r].n) continue;
            uint32_t next = (uint32_t)d.size();
            for (size_t q = r + 1; q < rows.size(); q++) if (rows[q].n && rows[q].ofs > rows[r].ofs) { next = rows[q].ofs; break; }
            double implied = (double)(next - rows[r].ofs) / rows[r].n;
            printf("  %-20s %7u %9u %9.1f %8u%s\n", rows[r].name, rows[r].n, rows[r].ofs, implied, rows[r].elem,
                   rows[r].elem && (implied < rows[r].elem) ? "  <-- too small" : "");
        }
        m2::Stats s = m2::parse(d);
        if (!s.ok) { printf("  parse: %s\n", s.err.c_str()); continue; }
        printf("  bones %u (animated %u, billboard %u)  verts %u  tris %u  views %u  submeshes %u  batches %u\n",
               s.bones, s.animBones, s.billboards, s.vertices, s.triangles, s.views, s.submeshes, s.batches);
        printf("  textures %u (replaceable %u)  particles %u  ribbons %u  lights %u  sequences %u\n",
               s.textures, s.replaceableTex, s.particles, s.ribbons, s.lights, s.sequences);
        printf("  element checks: bad bones %u, bad submeshes %u, bad batches %u\n", s.badParents, s.badSubmeshes, s.badBatches);
        for (auto &t : s.texFiles) printf("    tex %s\n", t.c_str());
    }
    return 0;
}

struct Tex {
    bool found = false, ok = false, octo = false;
    std::string arc;
    uint32_t w = 0, h = 0, enc = 0, alphaEnc = 0, levels = 0, gpuBytes = 0;
    bool hasMips = false;
    int usedBy = 0;
};

static Tex readBlp(std::vector<Arc *> &chain, const std::string &name) {
    Tex t;
    Arc *a = resolve(chain, name);
    if (!a) return t;
    t.found = true; t.arc = a->a.name; t.octo = a->octo;
    std::vector<uint8_t> d;
    if (!a->a.read(name.c_str(), d, 148) || d.size() < 148 || memcmp(d.data(), "BLP2", 4)) return t;
    t.enc = d[8]; t.alphaEnc = d[10]; t.hasMips = d[11] != 0;
    t.w = m2::u32(d, 12); t.h = m2::u32(d, 16);
    for (int i = 0; i < 16; i++) if (m2::u32(d, 20 + i * 4) && m2::u32(d, 84 + i * 4)) t.levels++;
    // GPU size estimate: DXT1 0.5 B/px, DXT3/5 1 B/px, palette and raw expand to 4 B/px.
    double bpp = t.enc == 2 ? (t.alphaEnc == 0 ? 0.5 : 1.0) : 4.0;
    double px = (double)t.w * t.h;
    t.gpuBytes = (uint32_t)(px * bpp * (t.levels > 1 ? 4.0 / 3.0 : 1.0));
    t.ok = true;
    return t;
}

static const char *category(const std::string &up) {
    if (!up.compare(0, 10, "CHARACTER\\")) return "player";
    if (!up.compare(0, 5, "ITEM\\")) return "armour_weapon";
    if (!up.compare(0, 7, "SPELLS\\")) return "spell";
    if (!up.compare(0, 9, "CREATURE\\")) return "creature";
    if (!up.compare(0, 6, "WORLD\\")) return "doodad";
    return "other";
}

struct Row {
    std::string path, cat, arc;
    bool octo = false, overridesStock = false;
    int copies = 0;
    uint32_t fileKb = 0;
    m2::Stats s;
    int texFound = 0, texMissing = 0, texOcto = 0, texNoMips = 0;
    uint32_t texMaxW = 0, texMaxH = 0;
    double texGpuKb = 0;
    double cost = 0;
};

// Rough per-frame cost index in "animated bone" units. Weights are expected, not measured:
// one draw call (batch) ~ 10 bone updates, an emitter ~ 20 (simulate + its own draw),
// a ribbon ~ 10, 200 vertices ~ 1 (skinning / vertex upload).
static double costIndex(const m2::Stats &s) {
    return s.animBones + 10.0 * s.batches + 20.0 * s.particles + 10.0 * s.ribbons + s.vertices / 200.0;
}

static std::string csvq(const std::string &s) {
    if (s.find_first_of(",\"") == std::string::npos) return s;
    std::string o = "\"";
    for (char c : s) { if (c == '"') o += '"'; o += c; }
    return o + "\"";
}

static int scan(std::vector<Arc *> &chain, const char *csvPath, const char *texPath, const char *mdPath) {
    // Every .m2 named in any archive's listfile, keyed case-insensitively.
    std::map<std::string, std::string> names;
    for (Arc *a : chain)
        for (auto &n : a->a.listfile()) {
            std::string up = upper(n);
            if (up.size() > 3 && !up.compare(up.size() - 3, 3, ".M2") && !names.count(up)) names[up] = n;
        }
    fprintf(stderr, "%zu unique M2 names\n", names.size());

    std::map<std::string, Tex> texCache;
    std::vector<Row> rows;
    int failed = 0;
    for (auto &kv : names) {
        Row r;
        r.path = kv.second;
        r.cat = category(kv.first);
        bool inStock = false;
        Arc *a = resolve(chain, kv.second, &r.copies, &inStock);
        if (!a) continue;   // listed but absent/deleted everywhere
        r.arc = a->a.name; r.octo = a->octo; r.overridesStock = a->octo && inStock;
        std::vector<uint8_t> d;
        if (!a->a.read(kv.second.c_str(), d)) { r.s.err = "extract failed"; failed++; rows.push_back(r); continue; }
        r.fileKb = (uint32_t)(d.size() / 1024);
        r.s = m2::parse(d);
        if (!r.s.ok) failed++;
        for (auto &tn : r.s.texFiles) {
            std::string up = upper(tn);
            auto it = texCache.find(up);
            if (it == texCache.end()) it = texCache.emplace(up, readBlp(chain, tn)).first;
            Tex &t = it->second;
            t.usedBy++;
            if (!t.found || !t.ok) { r.texMissing++; continue; }
            r.texFound++;
            r.texOcto += t.octo;
            if (t.levels <= 1 && t.w * t.h > 64 * 64) r.texNoMips++;
            if ((uint64_t)t.w * t.h > (uint64_t)r.texMaxW * r.texMaxH) { r.texMaxW = t.w; r.texMaxH = t.h; }
            r.texGpuKb += t.gpuBytes / 1024.0;
        }
        r.cost = r.s.ok ? costIndex(r.s) : 0;
        rows.push_back(r);
    }
    std::sort(rows.begin(), rows.end(), [](const Row &x, const Row &y) { return x.cost > y.cost; });
    fprintf(stderr, "%zu models resolved, %d failed to parse/extract, %zu textures\n", rows.size(), failed, texCache.size());

    FILE *o = fopen(csvPath, "w");
    if (!o) { fprintf(stderr, "cannot write %s\n", csvPath); return 1; }
    fprintf(o, "rank,path,category,archive,origin,overrides_stock,copies,file_kb,cost_index,bones,anim_bones,billboards,"
               "vertices,triangles,views,submeshes,batches,particles,ribbons,lights,sequences,textures,replaceable_tex,"
               "tex_files,tex_missing,tex_from_octowow,tex_max,tex_gpu_kb,tex_no_mips,error\n");
    int rank = 0;
    for (auto &r : rows) {
        const m2::Stats &s = r.s;
        fprintf(o, "%d,%s,%s,%s,%s,%d,%d,%u,%.1f,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%d,%d,%d,%ux%u,%.0f,%d,%s\n",
                ++rank, csvq(r.path).c_str(), r.cat.c_str(), r.arc.c_str(), r.octo ? "octowow" : "stock",
                r.overridesStock, r.copies, r.fileKb, r.cost, s.bones, s.animBones, s.billboards, s.vertices,
                s.triangles, s.views, s.submeshes, s.batches, s.particles, s.ribbons, s.lights, s.sequences,
                s.textures, s.replaceableTex, r.texFound + r.texMissing, r.texMissing, r.texOcto, r.texMaxW,
                r.texMaxH, r.texGpuKb, r.texNoMips, csvq(s.err).c_str());
    }
    fclose(o);

    if (texPath) {
        // Every other BLP too: armour (Item\TextureComponents), skins and capes are set
        // from DBCs at runtime, so no M2 names them.
        std::map<std::string, std::string> blps;
        for (Arc *a : chain)
            for (auto &n : a->a.listfile()) {
                std::string up = upper(n);
                if (up.size() > 4 && !up.compare(up.size() - 4, 4, ".BLP") && !texCache.count(up) && !blps.count(up)) blps[up] = n;
            }
        for (auto &kv : blps) texCache.emplace(kv.first, readBlp(chain, kv.second));
        fprintf(stderr, "%zu textures in total\n", texCache.size());
        FILE *t = fopen(texPath, "w");
        if (t) {
            fprintf(t, "path,archive,origin,width,height,encoding,alpha_encoding,mip_levels,gpu_kb,used_by_models\n");
            for (auto &kv : texCache) {
                const Tex &x = kv.second;
                if (!x.found) { fprintf(t, "%s,,missing,,,,,,,%d\n", csvq(kv.first).c_str(), x.usedBy); continue; }
                fprintf(t, "%s,%s,%s,%u,%u,%u,%u,%u,%u,%d\n", csvq(kv.first).c_str(), x.arc.c_str(),
                        x.octo ? "octowow" : "stock", x.w, x.h, x.enc, x.alphaEnc, x.levels, x.gpuBytes / 1024, x.usedBy);
            }
            fclose(t);
        }
    }

    if (mdPath) {
        FILE *m = fopen(mdPath, "w");
        if (!m) return 1;
        // Summary per category and origin.
        struct Agg { int n = 0, octo = 0; double cost = 0; };
        std::map<std::string, Agg> agg;
        for (auto &r : rows) { Agg &g = agg[r.cat]; g.n++; g.octo += r.octo; g.cost += r.cost; }
        fprintf(m, "| category | models | from OctoWoW patches | mean cost index |\n|---|---:|---:|---:|\n");
        for (auto &kv : agg)
            fprintf(m, "| %s | %d | %d | %.0f |\n", kv.first.c_str(), kv.second.n, kv.second.octo, kv.second.cost / kv.second.n);
        for (const char *cat : {"player", "armour_weapon", "spell", "creature", "doodad"}) {
            fprintf(m, "\n#### %s\n\n| # | model | archive | cost | bones (anim) | batches | emitters P/R | verts | textures (max, no-mip) |\n"
                       "|---:|---|---|---:|---:|---:|---:|---:|---|\n", cat);
            int k = 0;
            for (auto &r : rows) {
                if (r.cat != cat || !r.s.ok) continue;
                if (++k > 10) break;
                fprintf(m, "| %d | `%s` | %s%s | %.0f | %u (%u) | %u | %u/%u | %u | %d (%ux%u, %d) |\n", k, r.path.c_str(),
                        r.arc.c_str(), r.overridesStock ? " (overrides stock)" : "", r.cost, r.s.bones, r.s.animBones,
                        r.s.batches, r.s.particles, r.s.ribbons, r.s.vertices, r.texFound, r.texMaxW, r.texMaxH, r.texNoMips);
            }
        }
        fclose(m);
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: assetaudit scan <Data dir> <models.csv> [textures.csv] [top.md]\n"
                        "       assetaudit verify <Data dir> <file.m2> [...]\n");
        return 1;
    }
    std::vector<Arc *> chain = openChain(argv[2]);
    if (chain.empty()) { fprintf(stderr, "no archives in %s\n", argv[2]); return 1; }
    for (Arc *a : chain) fprintf(stderr, "  %-14s %s\n", a->a.name.c_str(), a->octo ? "octowow" : "stock");
    std::string mode = argv[1];
    if (mode == "verify") return verify(chain, argc - 3, argv + 3);
    if (mode == "scan") return scan(chain, argv[3], argc > 4 ? argv[4] : nullptr, argc > 5 ? argv[5] : nullptr);
    return 1;
}
