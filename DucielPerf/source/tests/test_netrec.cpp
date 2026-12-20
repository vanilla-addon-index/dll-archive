// Test for the packet record / replay logic (src/modules/netrec_core.h).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <map>
#include <string>
#include <vector>

#include "../src/modules/netrec_core.h"
#include "../src/modules/replayclock_core.h"
#include "libdeflate.h"

using namespace netrec;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

struct File {
    std::vector<uint8_t> d;
    File() {
        d.resize(HEADER_BYTES);
        writeHeader(d.data());
    }
    void rec(uint8_t type, uint64_t us, const void *body, uint32_t n) {
        size_t at = d.size();
        d.resize(at + HEAD_BYTES + n);
        writeHead(&d[at], type, n, us);
        if (n) memcpy(&d[at + HEAD_BYTES], body, n);
    }
    void packet(uint64_t s10, uint16_t op, uint32_t extra = 4) { // time in 0.1 s
        std::vector<uint8_t> b(8 + 2 + extra, 0);
        put32(&b[0], 1000 + (uint32_t)(s10 * 100)); // tick
        put32(&b[4], 5000 + (uint32_t)(s10 * 100)); // OsGetAsyncTimeMs
        b[8] = (uint8_t)op, b[9] = (uint8_t)(op >> 8);
        rec(REC_PACKET, s10 * 100000, b.data(), (uint32_t)b.size());
    }
    void frame(uint64_t s10, uint8_t flags, float x = 0) {
        FrameRec f;
        memset(&f, 0, sizeof f);
        f.flags = flags, f.x = x, f.map = 409;
        f.move_flags = 0x2001; // forward + jumping
        uint8_t b[FRAME_BODY_V2];
        writeFrameBody(b, f);
        rec(REC_FRAME, s10 * 100000, b, FRAME_BODY_V2);
    }
    void mark(uint64_t s10, uint32_t id) { rec(REC_MARK, s10 * 100000, &id, 4); }
};

static bool near(uint64_t us, double s) { return fabs(us / 1e6 - s) < 1e-6; }

// --- Save state helpers: packets as the server writes them ----------------------------------
struct Buf {
    std::vector<uint8_t> b;
    Buf &u8(uint8_t v) { b.push_back(v); return *this; }
    Buf &u16(uint16_t v) { return u8((uint8_t)v).u8((uint8_t)(v >> 8)); }
    Buf &u32(uint32_t v) { for (int i = 0; i < 4; i++) u8((uint8_t)(v >> (8 * i))); return *this; }
    Buf &u64(uint64_t v) { return u32((uint32_t)v).u32((uint32_t)(v >> 32)); }
    Buf &f(float v) { uint32_t x; memcpy(&x, &v, 4); return u32(x); }
    Buf &pguid(uint64_t g) {
        size_t at = b.size();
        u8(0);
        for (int i = 0; i < 8; i++) if ((uint8_t)(g >> (8 * i))) b[at] |= (uint8_t)(1 << i), u8((uint8_t)(g >> (8 * i)));
        return *this;
    }
    Buf &bytes(const std::vector<uint8_t> &v) { b.insert(b.end(), v.begin(), v.end()); return *this; }
};
// A living unit's movement block: flags 0x70 (living, position, all), still, at (x, y).
static std::vector<uint8_t> livingMovement(float x, float y) {
    Buf m;
    m.u8(0x70).u32(0).u32(1000).f(x).f(y).f(10).f(1.5f).u32(0);
    for (int i = 0; i < 6; i++) m.f(2.5f + i);
    m.u32(1); // UPDATEFLAG_ALL
    return m.b;
}
// Values: fields (index, value), ascending.
static std::vector<uint8_t> valuesBlock(const std::vector<std::pair<int, uint32_t>> &fields) {
    int words = 0;
    for (auto &f : fields) words = std::max(words, f.first / 32 + 1);
    std::vector<uint32_t> mask(words, 0);
    for (auto &f : fields) mask[f.first / 32] |= 1u << (f.first % 32);
    Buf v;
    v.u8((uint8_t)words);
    for (uint32_t w : mask) v.u32(w);
    for (auto &f : fields) v.u32(f.second);
    return v.b;
}
static Buf updateHeader(uint32_t blocks) { Buf b; b.u16(SMSG_UPDATE_OBJECT).u32(blocks).u8(0); return b; }
// A stored-block zlib stream (no compression needed to write one).
static std::vector<uint8_t> zlibStored(const std::vector<uint8_t> &d) {
    Buf z;
    z.u8(0x78).u8(0x01).u8(0x01).u16((uint16_t)d.size()).u16((uint16_t)~d.size()).bytes(d);
    uint32_t a = 1, b = 0;
    for (uint8_t c : d) a = (a + c) % 65521, b = (b + a) % 65521;
    uint32_t adler = (b << 16) | a;
    z.u8((uint8_t)(adler >> 24)).u8((uint8_t)(adler >> 16)).u8((uint8_t)(adler >> 8)).u8((uint8_t)adler);
    return z.b;
}
static bool inflateFn(const uint8_t *in, size_t n, uint8_t *out, size_t size) {
    static libdeflate_decompressor *d = libdeflate_alloc_decompressor();
    size_t got = 0;
    return libdeflate_zlib_decompress(d, in, n, out, size, &got) == LIBDEFLATE_SUCCESS && got == size;
}
static Rec packetRec(const std::vector<uint8_t> &msg, uint64_t us) {
    Rec r;
    memset(&r, 0, sizeof r);
    r.type = REC_PACKET, r.us = us, r.tick = (uint32_t)(us / 1000), r.osms = (uint32_t)(us / 1000) + 7;
    r.msg = msg.data(), r.msg_size = (uint32_t)msg.size(), r.op = get16(msg.data());
    return r;
}

int main() {
    printf("test_netrec\n");

    {   // 1.0: benchmark variants (bench.txt third line) and their balanced order.
        Variants v;
        check("legacy key=a,b", parseVariants("uimerge=0,1", v) && v.n == 2 && v.v[0].n == 1 &&
                                    strcmp(v.v[0].key[0], "uimerge") == 0 && v.v[0].val[0] == 0 &&
                                    v.v[1].val[0] == 1);
        check("legacy with spaces", parseVariants("  pfui_ab = 27 , 31", v) && v.n == 2 && v.v[1].val[0] == 31);
        check("legacy junk refused", !parseVariants("uimerge=0", v) && v.n == 0);
        check("empty line refused", !parseVariants("", v) && v.n == 0);
        check("variant list",
              parseVariants("variants: base | uimerge=0 | chunkcull=0 m2animlod=0, fxcache=-1", v) && v.n == 3 &&
                  v.v[0].n == 0 && v.v[1].n == 1 && v.v[2].n == 3 && strcmp(v.v[2].key[1], "m2animlod") == 0 &&
                  v.v[2].val[2] == -1);
        {   // what bench-campaign.ps1 writes: 9 variants, each with all 11 keys of the experiment
            std::string line = "variants: ";
            const char *keys[11] = {"luavm", "luahget", "luastrings", "strlit", "methodcache", "allocidx",
                                    "rostercoalesce", "coalesce_aura", "coalesce_health", "coalesce_power",
                                    "hiddenunitevents"};
            for (int i = 0; i < 9; i++) {
                if (i) line += " | ";
                for (int k = 0; k < 11; k++) line += std::string(k ? " " : "") + keys[k] + "=" + (k == i ? "1" : "0");
            }
            check("9 variants x 11 keys", line.size() > 1000 && parseVariants(line.c_str(), v) && v.n == 9 &&
                                              v.v[8].n == 11 && strcmp(v.v[8].key[10], "hiddenunitevents") == 0 &&
                                              v.v[8].val[8] == 1 && v.v[8].val[7] == 0);
            char big[1024];
            formatVariant(v.v[8], big, sizeof big);
            check("long variant formatted whole",
                  strcmp(big, "luavm=0 luahget=0 luastrings=0 strlit=0 methodcache=0 allocidx=0 rostercoalesce=0 "
                              "coalesce_aura=0 coalesce_health=1 coalesce_power=0 hiddenunitevents=0") == 0);
        }
        check("one variant refused", !parseVariants("variants: base", v));
        check("bad pair refused", !parseVariants("variants: base | uimerge", v));
        char buf[160];
        parseVariants("variants: base | chunkcull=0 m2animlod=0", v);
        formatVariant(v.v[0], buf, sizeof buf);
        bool f0 = strcmp(buf, "base") == 0;
        formatVariant(v.v[1], buf, sizeof buf);
        check("format", f0 && strcmp(buf, "chunkcull=0 m2animlod=0") == 0);
        // runs left 7..0 with 2 variants, in run order: a b b a a b b a (the last run gets a)
        char seq[9] = "";
        for (int r = 7; r >= 0; r--) seq[7 - r] = (char)('a' + variantForRun(r, 2));
        check("2 variants: a b b a cycles", strcmp(seq, "abbaabba") == 0);
        // 3 variants over 2 cycles: each variant once per cycle, mirrored
        int count[3] = {0, 0, 0}, sum[3] = {0, 0, 0};
        for (int r = 0; r < 6; r++) count[variantForRun(r, 3)]++, sum[variantForRun(r, 3)] += r;
        check("3 variants: balanced over 2 cycles", count[0] == 2 && count[1] == 2 && count[2] == 2 &&
                                                         sum[0] == sum[1] && sum[1] == sum[2]);
        check("1 variant: always 0", variantForRun(5, 1) == 0 && variantForRun(-1, 3) == 0);
    }

    {   // Reader: records, a truncated tail, a wrong header.
        File f;
        f.packet(1, 0x0A9, 6);
        f.frame(2, FRAME_IN_WORLD, 12.5f);
        f.mark(3, MARK_START);
        Reader r;
        Rec x;
        check("header accepted", r.open(f.d.data(), f.d.size()));
        check("packet record", r.next(x) && x.type == REC_PACKET && x.op == 0x0A9 && x.msg_size == 8 &&
                                   x.tick == 1100 && x.osms == 5100 && x.us == 100000);
        check("frame record", r.next(x) && x.type == REC_FRAME && readFrameBody(x.body).x == 12.5f &&
                                  readFrameBody(x.body).map == 409);
        check("movement flags", readFrameBody(x.body, x.size).move_flags == 0x2001 &&
                                    readFrameBody(x.body, FRAME_BODY).move_flags == 0); // an old 40-byte body
        check("mark record", r.next(x) && x.type == REC_MARK && get32(x.body) == MARK_START);
        check("end of file", !r.next(x));
        std::vector<uint8_t> cut(f.d.begin(), f.d.end() - 2);
        r.open(cut.data(), cut.size());
        int n = 0;
        while (r.next(x)) n++;
        check("truncated last record dropped", n == 2);
        std::vector<uint8_t> bad = f.d;
        bad[4] = 9;
        check("other version refused", !r.open(bad.data(), bad.size()));
    }

    {   // Plan without marks: login entry, first in-world frame + skip, length.
        File f;
        f.packet(0, 0x03B);                   // character list etc.
        f.packet(10, SMSG_LOGIN_VERIFY_WORLD); // 1.0 s
        f.frame(11, FRAME_LOADING);
        f.frame(50, FRAME_IN_WORLD);           // 5.0 s in world
        for (int i = 51; i < 2000; i += 10) f.packet(i, 0x0A9), f.frame(i, FRAME_IN_WORLD);
        Plan p = makePlan(f.d.data(), f.d.size(), 10000000, 60000000, 5000000);
        check("plan ok", p.ok);
        check("entry is LOGIN_VERIFY_WORLD", p.entry_op == SMSG_LOGIN_VERIFY_WORLD && near(p.entry_us, 1.0));
        check("window from first world frame + skip", near(p.start_us, 15.0) && near(p.end_us, 75.0));
        check("real time from window - preroll", near(p.realtime_us, 10.0));
        Plan q = makePlan(f.d.data(), f.d.size(), 10000000, 0, 30000000);
        check("no length: to the end", q.ok && near(q.end_us, 199.1));
        check("preroll longer than the catch-up: from the entry", near(q.realtime_us, 1.0));
    }

    {   // Marks; the entry before them is the TRANSFER_PENDING of the last loading screen.
        File f;
        f.packet(10, SMSG_LOGIN_VERIFY_WORLD);
        f.frame(20, FRAME_IN_WORLD);
        f.packet(100, SMSG_TRANSFER_PENDING);
        f.packet(105, SMSG_NEW_WORLD);
        f.frame(150, FRAME_IN_WORLD);
        f.packet(200, 0x0A9);
        f.mark(300, MARK_START);
        f.packet(400, 0x0A9);
        f.mark(900, MARK_STOP);
        f.packet(1000, 0x0A9);
        Plan p = makePlan(f.d.data(), f.d.size(), 10000000, 60000000, 5000000);
        check("marked plan ok", p.ok);
        check("entry: the transfer before the new world", p.entry_op == SMSG_TRANSFER_PENDING && near(p.entry_us, 10.0));
        check("window = marks", near(p.start_us, 30.0) && near(p.end_us, 90.0));
        check("catch-up to window - preroll", near(p.realtime_us, 25.0));
    }

    {   // Named fights: a benchmark picks one; a start while one is open closes it.
        File f;
        f.packet(10, SMSG_LOGIN_VERIFY_WORLD);
        f.frame(20, FRAME_IN_WORLD);
        auto named = [&](uint64_t s10, uint32_t id, const char *name) {
            std::vector<uint8_t> b(4 + strlen(name));
            put32(&b[0], id);
            memcpy(&b[4], name, strlen(name));
            f.rec(REC_MARK, s10 * 100000, b.data(), (uint32_t)b.size());
        };
        named(300, MARK_START, "Lucifron");
        named(500, MARK_STOP, "");
        named(900, MARK_START, "Magmadar");
        named(1200, MARK_START, "Gehennas"); // no stop before: Magmadar ends here
        f.packet(1500, 0x0A9);
        Plan p0 = makePlan(f.d.data(), f.d.size(), 0, 0, 5000000, false, 0);
        Plan p1 = makePlan(f.d.data(), f.d.size(), 0, 0, 5000000, false, 1);
        Plan p2 = makePlan(f.d.data(), f.d.size(), 0, 0, 5000000, false, 2);
        Plan p3 = makePlan(f.d.data(), f.d.size(), 0, 0, 5000000, false, 3);
        check("fight 1: its marks", p0.ok && near(p0.start_us, 30.0) && near(p0.end_us, 50.0));
        check("fight 2: ends where fight 3 begins", p1.ok && near(p1.start_us, 90.0) && near(p1.end_us, 120.0));
        check("fight 3: open to the end", p2.ok && near(p2.start_us, 120.0) && near(p2.end_us, 150.0));
        check("no fight 4", !p3.ok && p3.error);
        FileInfo fi = scanFile(f.d.data(), f.d.size());
        check("mark names", fi.mark_count == 4 && strcmp(fi.mark_name[0], "Lucifron") == 0 &&
                                strcmp(fi.mark_name[2], "Magmadar") == 0 && fi.mark_name[1][0] == 0);
    }

    {   // A time window (bench.txt "@start-end"), on DucielReplay's clock (from the first
        // in-world frame after the first world entry); marks do not move it.
        File f;
        f.packet(10, SMSG_LOGIN_VERIFY_WORLD);    // 1.0 s
        f.frame(12, FRAME_LOADING);
        f.frame(20, FRAME_IN_WORLD);              // 2.0 s: DucielReplay's 0:00
        f.mark(300, MARK_START);
        f.packet(400, 0x0A9);
        f.mark(500, MARK_STOP);
        for (int i = 510; i < 3000; i += 10) f.packet(i, 0x0A9);
        Plan p = makePlan(f.d.data(), f.d.size(), 0, 0, 5000000, false, 0, 100000000, 160000000);
        check("timed: world_us is the first in-world frame", p.ok && near(p.world_us, 2.0));
        check("timed: window from world_us, marks ignored", near(p.start_us, 102.0) && near(p.end_us, 162.0));
        check("timed: catch-up to the start - preroll", near(p.realtime_us, 97.0) && near(p.entry_us, 1.0));
        Plan m = makePlan(f.d.data(), f.d.size(), 0, 0, 5000000, false, 0);
        check("marked plan has world_us too", m.ok && near(m.start_us, 30.0) && near(m.world_us, 2.0));
        Plan late = makePlan(f.d.data(), f.d.size(), 0, 0, 5000000, false, 0, 400000000, 500000000);
        check("timed: past the end refused", !late.ok && late.error);
        Plan tail = makePlan(f.d.data(), f.d.size(), 0, 0, 5000000, false, 0, 250000000, 900000000);
        check("timed: end cut at the recording's end", tail.ok && near(tail.start_us, 252.0) && near(tail.end_us, 299.0));
        Plan fight = makePlan(f.d.data(), f.d.size(), 0, 0, 5000000, false, 5, 10000000, 20000000);
        check("timed: the fight number is not used", fight.ok && near(fight.start_us, 12.0));
        File g; // a world change inside the time window ends it
        g.packet(10, SMSG_LOGIN_VERIFY_WORLD);
        g.frame(20, FRAME_IN_WORLD);
        g.packet(500, 0x0A9);
        g.packet(800, SMSG_TRANSFER_PENDING);
        g.packet(810, SMSG_NEW_WORLD);
        g.frame(850, FRAME_IN_WORLD);
        g.packet(2000, 0x0A9);
        Plan c = makePlan(g.d.data(), g.d.size(), 0, 0, 0, false, 0, 40000000, 120000000);
        check("timed: cut at the next world change", c.ok && near(c.start_us, 42.0) && near(c.end_us, 80.0));
        Plan after = makePlan(g.d.data(), g.d.size(), 0, 0, 5000000, false, 0, 90000000, 120000000);
        check("timed: after a world change, from its entry", after.ok && near(after.start_us, 92.0) &&
                                                                 after.entry_op == SMSG_TRANSFER_PENDING &&
                                                                 near(after.entry_us, 80.0));
    }

    {   // bench.txt's second line
        BenchWindow w;
        check("line 2: fight number", parseBenchWindow("3", w) && !w.timed && w.fight == 3);
        check("line 2: empty is fight 0", parseBenchWindow("", w) && !w.timed && w.fight == 0);
        check("line 2: spaces and line end", parseBenchWindow(" 2 \r\n", w) && w.fight == 2);
        check("line 2: @start-end", parseBenchWindow("@550-640", w) && w.timed && w.start_s == 550 && w.end_s == 640);
        check("line 2: @start+length, decimals", parseBenchWindow("@12.5+90", w) && w.timed && w.start_s == 12.5 &&
                                                     w.end_s == 102.5);
        check("line 2: @0-30", parseBenchWindow("@0-30", w) && w.timed && w.start_s == 0 && w.end_s == 30);
        check("line 2: end before start refused", !parseBenchWindow("@640-550", w) && !w.timed);
        check("line 2: no end refused", !parseBenchWindow("@550", w));
        check("line 2: junk refused", !parseBenchWindow("3x", w) && !parseBenchWindow("@a-b", w) &&
                                         !parseBenchWindow("-1", w) && !parseBenchWindow("@5-9 x", w));
    }

    {   // A world change inside the window ends it.
        File f;
        f.packet(10, SMSG_LOGIN_VERIFY_WORLD);
        f.frame(20, FRAME_IN_WORLD);
        f.packet(500, 0x0A9);
        f.packet(800, SMSG_TRANSFER_PENDING);
        f.packet(810, SMSG_NEW_WORLD);
        f.packet(2000, 0x0A9);
        Plan p = makePlan(f.d.data(), f.d.size(), 0, 180000000, 0);
        check("window cut at the next world change", p.ok && near(p.end_us, 80.0) && near(p.next_entry_us, 80.0));
    }

    {   // Watch plan: the whole file from the first entry; marks and world changes do not cut it.
        File f;
        f.packet(10, SMSG_LOGIN_VERIFY_WORLD);
        f.frame(12, FRAME_LOADING);
        f.frame(20, FRAME_IN_WORLD);
        f.mark(300, MARK_START);
        f.packet(500, 0x0A9);
        f.packet(800, SMSG_TRANSFER_PENDING);
        f.packet(810, SMSG_NEW_WORLD);
        f.mark(900, MARK_STOP);
        f.packet(2000, 0x0A9);
        Plan p = makePlan(f.d.data(), f.d.size(), 0, 0, 0, true);
        check("watch plan ok", p.ok);
        check("watch: from the first entry and its world frame", p.entry_op == SMSG_LOGIN_VERIFY_WORLD &&
                                                                    near(p.entry_us, 1.0) && near(p.start_us, 2.0));
        check("watch: to the end, through the world change", near(p.end_us, 200.0) && near(p.realtime_us, 2.0));
    }

    {   // What a file holds (the DucielReplay list).
        File f;
        uint8_t note[1 + 5] = {NOTE_CHARACTER, 'D', 'u', 'c', 'i', 'e'};
        f.rec(REC_NOTE, 5, note, sizeof note);
        uint8_t zone[1 + 4] = {NOTE_ZONE, 'M', 'o', 'l', 't'};
        f.packet(10, SMSG_LOGIN_VERIFY_WORLD);
        f.frame(15, FRAME_LOADING);
        f.frame(20, FRAME_IN_WORLD);
        f.rec(REC_NOTE, 2100000, zone, sizeof zone);
        f.mark(300, MARK_START);
        uint8_t cast[8];
        put32(cast, CMSG_CAST_SPELL), put32(cast + 4, 10181);
        f.rec(REC_INPUT, 31000000, cast, sizeof cast);
        f.mark(400, MARK_STOP);
        f.packet(500, 0x0A9);
        FileInfo fi = scanFile(f.d.data(), f.d.size());
        check("scan: length, entry, first world frame", fi.ok && near(fi.last_us, 50.0) && near(fi.entry_us, 1.0) &&
                                                            near(fi.world_us, 2.0));
        check("scan: counts", fi.packets == 2 && fi.inputs == 1 && fi.entries == 1 && fi.mark_count == 2 &&
                                  near(fi.mark_us[1], 40.0) && fi.mark_id[1] == MARK_STOP);
        check("scan: notes", strcmp(fi.character, "Ducie") == 0 && strcmp(fi.zone, "Molt") == 0);
        check("scan: not a recording", !scanFile(f.d.data(), 8).ok);
    }

    {   // The zone of a recording is the one it started in.
        auto zoneOf = [](std::initializer_list<std::pair<uint64_t, const char *>> notes) {
            File f;
            f.packet(0, SMSG_NEW_WORLD);
            for (const auto &n : notes) {
                std::vector<uint8_t> b(1 + strlen(n.second));
                b[0] = NOTE_ZONE;
                memcpy(b.data() + 1, n.second, b.size() - 1);
                f.rec(REC_NOTE, n.first, b.data(), (uint32_t)b.size());
            }
            return std::string(scanFile(f.d.data(), f.d.size()).zone);
        };
        check("zone: a raid recording ended outside",
              zoneOf({{100000, "Blackwing Lair"}, {4197000000ull, "Blackrock Mountain"}}) == "Blackwing Lair");
        check("zone: the zone left, noted right after the loading screen, is not it",
              zoneOf({{100000, "Blackrock Mountain"}, {210000, "Blackwing Lair"}, {3885000000ull, "Blackrock Mountain"}}) ==
                  "Blackwing Lair");
        check("zone: several notes in the first seconds, the one that stays",
              zoneOf({{100000, "Blackrock Mountain"}, {4000000, "Blackrock Spire"}, {8000000, "Blackwing Lair"},
                      {60000000, "Orgrimmar"}}) == "Blackwing Lair");
        check("zone: an empty note is skipped",
              zoneOf({{100000, ""}, {9000000, "Molten Core"}, {20000000, ""}, {30000000, "Orgrimmar"}}) == "Molten Core");
        check("zone: a single note, a very short recording", zoneOf({{100000, "Onyxia's Lair"}}) == "Onyxia's Lair");
        check("zone: no note", zoneOf({}) == "");
    }

    {   // Inputs.
        check("inputs kept: actions only", recordInput(CMSG_CAST_SPELL) && recordInput(CMSG_SET_SELECTION) &&
                                               !recordInput(0x095) /* CMSG_MESSAGECHAT */ && !recordInput(0x0EE));
        uint8_t c[8];
        put32(c, CMSG_CAST_SPELL), put32(c + 4, 25304);
        Input in = parseInput(c, sizeof c);
        check("cast", in.kind == IN_CAST && in.id == 25304);
        uint8_t t[12];
        put32(t, CMSG_SET_SELECTION), put64(t + 4, 0xF130002D2B0012AAull);
        in = parseInput(t, sizeof t);
        check("target", in.kind == IN_TARGET && in.guid == 0xF130002D2B0012AAull);
        check("target cut short: nothing", parseInput(t, 8).kind == IN_NONE);
        uint8_t u[7] = {0, 0, 0, 0, 255, 3, 0};
        put32(u, CMSG_USE_ITEM);
        in = parseInput(u, sizeof u);
        check("item", in.kind == IN_ITEM && in.bag == 255 && in.slot == 3);
        uint8_t s[4];
        put32(s, CMSG_ATTACKSTOP);
        check("stop attack", parseInput(s, 4).kind == IN_STOP_ATTACK);
    }

    {   // Errors.
        File f;
        f.packet(10, 0x0A9);
        f.frame(20, FRAME_IN_WORLD);
        Plan p = makePlan(f.d.data(), f.d.size(), 0, 0, 0);
        check("no entry: refused", !p.ok && p.error);
        File g;
        g.packet(10, SMSG_LOGIN_VERIFY_WORLD);
        g.frame(20, FRAME_IN_WORLD);
        g.packet(30, 0x0A9);
        Plan q = makePlan(g.d.data(), g.d.size(), 60000000, 0, 0);
        check("skip past the end: refused", !q.ok && q.error);
    }

    {   // Movement time shift.
        uint8_t m[2 + 3 + 4 + 4 + 16] = {0xEE, 0x00, 0x03, 0x2B, 0x1A}; // heartbeat, packed GUID 0x1A2B
        put32(m + 5, 0x1);    // flags
        put32(m + 9, 40000);  // time
        check("heartbeat is a move message", isMoveMessage(0x0EE) && isMoveMessage(0x0B5) && !isMoveMessage(0x0C7) &&
                                                 !isMoveMessage(0x0A9) && !isMoveMessage(0x0DD));
        check("packed GUID size", packedGuidSize(m + 2, 20) == 3 && packedGuidSize(m + 2, 2) == 0);
        check("time shifted", shiftMoveTime(m, sizeof m, 1234) && get32(m + 9) == 41234 && get32(m + 5) == 1);
        check("short message left alone", !shiftMoveTime(m, 10, 5));
        uint8_t big[2 + 9 + 8] = {0xEE, 0, 0xFF};
        check("8-byte GUID", packedGuidSize(big + 2, 17) == 9 && shiftMoveTime(big, sizeof big, 7) &&
                                 get32(big + 15) == 7);
    }

    {   // Seeking: what only shows something is skipped, what makes the world is fed.
        check("seek skips the combat log and chat", skipWhenSeeking(0x14A) && skipWhenSeeking(0x250) &&
                                                       skipWhenSeeking(0x096) && skipWhenSeeking(0x0EE));
        check("seek feeds updates, creates, moves that set a position",
              !skipWhenSeeking(0x0A9) && !skipWhenSeeking(SMSG_DESTROY_OBJECT) && !skipWhenSeeking(0x0B7) &&
                  !skipWhenSeeking(0x0DD) && !skipWhenSeeking(SMSG_NEW_WORLD) && !skipWhenSeeking(0x2FB));
    }

    {   // Skipped messages.
        check("account data skipped", skipInReplay(SMSG_UPDATE_ACCOUNT_DATA) && skipInReplay(SMSG_ACCOUNT_DATA_TIMES));
        check("logout skipped", skipInReplay(SMSG_LOGOUT_COMPLETE));
        check("updates fed", !skipInReplay(0x0A9) && !skipInReplay(0x1F6));
    }

    {   // Following the recorded player.
        FrameRec a, b;
        memset(&a, 0, sizeof a), memset(&b, 0, sizeof b);
        a.map = b.map = 1, a.x = 0, b.x = 10, a.facing = 6.0f, b.facing = 0.2f;
        FrameRec h = interpolate(a, 0, b, 100, 50);
        check("halfway position", fabs(h.x - 5) < 1e-4);
        float want = 6.0f + (0.2f + 6.28318531f - 6.0f) * 0.5f; // 6.24: the short way round, still below 2 pi
        check("facing across 0", fabs(h.facing - want) < 1e-3);
        b.x = 100;
        check("teleport not interpolated", interpolate(a, 0, b, 100, 50).x == 0);
        check("before / after", interpolate(a, 10, b, 20, 5).x == 0 && interpolate(a, 10, b, 20, 30).x == 100);
    }

    {   // Freecam view matrix: in every layout the client might use, writing the
        // client's own angle back leaves its matrix as it was; another angle turns it.
        const float cyaw = 0.7f, cpitch = -0.3f;
        float f[3], r[3], u[3];
        viewAxes(cyaw, cpitch, f, r, u);
        int same = 0, turned = 0, layouts = 0;
        for (int cols = 0; cols < 2; cols++)
            for (int swap = 0; swap < 2; swap++)
                for (int s1 = -1; s1 <= 1; s1 += 2)
                    for (int s2 = -1; s2 <= 1; s2 += 2) {
                        float a1[3], a2[3], m[9], orig[9];
                        for (int i = 0; i < 3; i++) {
                            a1[i] = s1 * (swap ? u[i] : r[i]);
                            a2[i] = s2 * (swap ? r[i] : u[i]);
                        }
                        for (int i = 0; i < 3; i++) {
                            if (!cols) m[i] = f[i], m[3 + i] = a1[i], m[6 + i] = a2[i];
                            else m[3 * i] = f[i], m[1 + 3 * i] = a1[i], m[2 + 3 * i] = a2[i];
                        }
                        memcpy(orig, m, sizeof m);
                        float dr, dc;
                        layouts++;
                        bool ok = setViewMatrix(m, cyaw, cpitch, cyaw, cpitch, &dr, &dc);
                        float err = 0;
                        for (int i = 0; i < 9; i++) err += fabsf(m[i] - orig[i]);
                        if (ok && err < 1e-4f) same++;
                        setViewMatrix(m, cyaw, cpitch, cyaw + 1.0f, 0.2f, &dr, &dc);
                        float fwd[3] = {cols ? m[0] : m[0], cols ? m[3] : m[1], cols ? m[6] : m[2]};
                        float want[3], wr[3], wu[3];
                        viewAxes(cyaw + 1.0f, 0.2f, want, wr, wu);
                        if (dot3(fwd, want) > 0.999f) turned++;
                    }
        check("freecam matrix: every layout kept as it was", same == layouts);
        check("freecam matrix: turned to the freecam's angle", turned == layouts);
        float bad[9] = {0, 0, 1, 1, 0, 0, 0, 1, 0}; // forward is neither row 0 nor column 0
        float dr, dc;
        check("freecam matrix: an unknown layout is left alone", !setViewMatrix(bad, cyaw, cpitch, 0, 0, &dr, &dc) &&
                                                                    bad[2] == 1);
        check("angles wrap", fabsf(wrapAngle(7.0f) - (7.0f - 6.28318531f)) < 1e-5f);
    }

    {   // Save states: the world followed from the packets, written back as messages.
        const uint64_t A = 0xF130000F2A0001A1ull, B = 0xF110000AAA000B0Bull, C = 0x0000000000000777ull,
                       D = 0xF130000F2A0002D2ull;
        WorldTracker w;
        w.inflate = inflateFn;
        std::vector<std::vector<uint8_t>> keep; // the records point into these
        auto feed = [&](const std::vector<uint8_t> &m, uint64_t us) {
            keep.push_back(m);
            w.feed(packetRec(keep.back(), us), (size_t)us);
        };
        Buf login;
        login.u16(SMSG_LOGIN_VERIFY_WORLD).u32(409).f(1).f(2).f(3).f(0);
        feed(login.b, 1000000);
        check("entry seen", w.have_entry && w.entry_pos == 1000000);
        // Create a unit A and a game object B.
        Buf u = updateHeader(2);
        u.u8(2).pguid(A).u8(3).bytes(livingMovement(5, 6)).bytes(valuesBlock({{0, (uint32_t)A}, {2, 9}, {0x16, 100}}));
        Buf go;
        go.u8(0x50).f(7).f(8).f(9).f(0).u32(1);
        u.u8(2).pguid(B).u8(5).bytes(go.b).bytes(valuesBlock({{0, (uint32_t)B}, {2, 33}, {8, 1}}));
        feed(u.b, 2000000);
        check("two objects created", w.objs.size() == 2 && w.errors == 0);
        // A's health changes; an update for an unknown object C is ignored.
        Buf v = updateHeader(2);
        v.u8(0).pguid(A).bytes(valuesBlock({{0x16, 50}}));
        v.u8(0).pguid(C).bytes(valuesBlock({{0x16, 1}}));
        feed(v.b, 3000000);
        check("values merged", w.objs[A].vals[0x16] == 50 && w.objs.size() == 2 && w.errors == 0);
        // A moves (kept: the last one per unit and opcode); B goes out of range.
        Buf mv;
        mv.u16(SMSG_MONSTER_MOVE).pguid(A).f(5).f(6).f(10).u32(1).u8(1); // stop
        feed(mv.b, 4000000);
        Buf oor = updateHeader(1);
        oor.u8(4).u32(1).pguid(B);
        feed(oor.b, 5000000);
        check("move kept, out of range removed", w.moves.size() == 1 && w.objs.count(B) == 0 && w.objs.size() == 1);
        // A compressed update creates D.
        Buf inner;
        inner.u32(1).u8(0).u8(3).pguid(D).u8(3).bytes(livingMovement(11, 12)).bytes(valuesBlock({{0, (uint32_t)D}, {0x16, 77}}));
        Buf cu;
        cu.u16(SMSG_COMPRESSED_UPDATE_OBJECT).u32((uint32_t)inner.b.size()).bytes(zlibStored(inner.b));
        feed(cu.b, 6000000);
        check("compressed update", w.objs.count(D) == 1 && w.objs[D].vals[0x16] == 77 && w.objs[D].create_type == 3 &&
                                       w.errors == 0);
        // Client state: an aura duration (by slot), a later one for the same slot replaces it.
        Buf a1, a2, a3;
        a1.u16(SMSG_UPDATE_AURA_DURATION).u8(4).u32(30000);
        a2.u16(SMSG_UPDATE_AURA_DURATION).u8(4).u32(12000);
        a3.u16(SMSG_UPDATE_AURA_DURATION).u8(5).u32(60000);
        feed(a1.b, 6100000), feed(a2.b, 6200000), feed(a3.b, 6300000);
        check("client state kept by key", w.state.size() == 2);
        {   // 1.0: the key is built in a reused buffer; the entry for slot 4 holds the later message.
            std::vector<uint8_t> k4(a2.b.begin(), a2.b.begin() + 3), k5(a3.b.begin(), a3.b.begin() + 3);
            auto e4 = w.state.find(k4), e5 = w.state.find(k5);
            check("client state: a later message for a key replaces the earlier",
                  e4 != w.state.end() && e4->second.bytes == a2.b && e4->second.us == 6200000 &&
                      e5 != w.state.end() && e5->second.bytes == a3.b);
        }

        // The save state: creates, then state, then moves; parsed back, the same world.
        std::vector<WorldMsg> s = w.snapshot();
        WorldTracker back;
        int creates = 0;
        for (auto &m : s)
            if (get16(m.bytes.data()) == SMSG_UPDATE_OBJECT) creates++, back.updateObject(m.bytes.data() + 2, m.bytes.size() - 2, m.us);
        bool same = back.objs.size() == 2;
        for (auto &kv : w.objs) {
            auto it = back.objs.find(kv.first);
            same = same && it != back.objs.end() && it->second.vals == kv.second.vals &&
                   it->second.movement == kv.second.movement && it->second.type_id == kv.second.type_id &&
                   it->second.create_type == kv.second.create_type;
        }
        check("save state: creates parse back to the same objects", creates == 1 && same);
        check("save state: creates, then state, then the move", s.size() == 4 &&
                                                                    get16(s[1].bytes.data()) == SMSG_UPDATE_AURA_DURATION &&
                                                                    get16(s[3].bytes.data()) == SMSG_MONSTER_MOVE &&
                                                                    s[3].us == 4000000);
        check("save state: A created first (creation order)", s[0].bytes[9] != 0); // packed GUID mask of the first block
        // Destroying A drops its move; a new entry empties the world.
        Buf de;
        de.u16(SMSG_DESTROY_OBJECT).u64(A);
        feed(de.b, 7000000);
        check("destroy drops the unit and its moves", w.objs.count(A) == 0 && w.moves.empty());
        Buf nw;
        nw.u16(SMSG_NEW_WORLD).u32(1).f(1).f(2).f(3).f(0);
        feed(nw.b, 8000000);
        check("a world entry empties the world", w.objs.empty() && w.state.empty() && w.entry_pos == 8000000);
        // A broken update is counted, not trusted.
        Buf bad = updateHeader(1);
        bad.u8(2).pguid(A).u8(3).u8(0x70);
        feed(bad.b, 9000000);
        check("a cut update is an error", w.errors == 1);
        // Big worlds split over several messages.
        WorldTracker big;
        for (int i = 0; i < 400; i++) {
            Buf c = updateHeader(1);
            std::vector<std::pair<int, uint32_t>> f;
            for (int k = 0; k < 150; k++) f.push_back({k, (uint32_t)k});
            c.u8(2).pguid(0xF130000000000000ull + i).u8(3).bytes(livingMovement(1, 1)).bytes(valuesBlock(f));
            keep.push_back(c.b);
            big.feed(packetRec(keep.back(), 1000 + i), 0);
        }
        std::vector<WorldMsg> bs = big.snapshot(20000);
        size_t biggest = 0;
        WorldTracker back2;
        for (auto &m : bs) biggest = std::max(biggest, m.bytes.size()), back2.updateObject(m.bytes.data() + 2, m.bytes.size() - 2, 0);
        check("big world: several messages, each under the limit", bs.size() > 10 && biggest <= 20000 &&
                                                                       back2.objs.size() == 400);
        // As the client takes them: at most UPDATE_MAX_BLOCKS blocks and UPDATE_MAX_BYTES each.
        std::vector<WorldMsg> ds = big.snapshot();
        bool within = true;
        uint32_t total = 0;
        for (auto &m : ds) {
            within = within && m.bytes.size() <= UPDATE_MAX_BYTES && get32(&m.bytes[2]) <= UPDATE_MAX_BLOCKS;
            total += get32(&m.bytes[2]);
        }
        check("save state: server-sized updates (32 blocks, 16 KB)", within && total == 400);
        // An oversized update (as the first 0.9.64 save states wrote) is split for the client.
        std::vector<WorldMsg> one = big.snapshot(1u << 20, 100000);
        std::vector<std::vector<uint8_t>> parts;
        check("one update of 400 blocks", one.size() == 1 && get32(&one[0].bytes[2]) == 400);
        bool split = splitUpdate(one[0].bytes.data(), one[0].bytes.size(), parts);
        WorldTracker back3;
        bool parts_ok = split && parts.size() > 10;
        for (auto &pm : parts) {
            parts_ok = parts_ok && pm.size() <= UPDATE_MAX_BYTES && get32(&pm[2]) <= UPDATE_MAX_BLOCKS;
            back3.updateObject(pm.data() + 2, pm.size() - 2, 0);
        }
        check("split: parts within the limits, the same world", parts_ok && back3.objs.size() == 400 && back3.errors == 0);
        check("split: a small update is left alone", !splitUpdate(ds[0].bytes.data(), ds[0].bytes.size(), parts));
    }

    {   // Another player's fields past 0x1E6 (sent by the server in one-block values updates)
        // are not written into its create: the client does not read them there, and the
        // blocks after it were then misread (the 2026-11-27 rewind crashes). The client's
        // own player (UPDATEFLAG_SELF) keeps them, up to 0x502.
        const uint64_t P = 0x000000003B9B79C4ull, ME = 0x000000003B9BC07Cull;
        WorldTracker w;
        std::vector<std::vector<uint8_t>> keep;
        auto feed = [&](const std::vector<uint8_t> &m, uint64_t us) {
            keep.push_back(m);
            w.feed(packetRec(keep.back(), us), 0);
        };
        Buf login;
        login.u16(SMSG_LOGIN_VERIFY_WORLD).u32(469).f(0).f(0).f(0).f(0);
        feed(login.b, 1);
        std::vector<uint8_t> selfMove = livingMovement(1, 1);
        selfMove[0] |= 0x01; // UPDATEFLAG_SELF
        Buf u = updateHeader(2);
        u.u8(3).pguid(ME).u8(4).bytes(selfMove).bytes(valuesBlock({{0, (uint32_t)ME}, {2, 0x19}, {0x300, 7}}));
        u.u8(2).pguid(P).u8(4).bytes(livingMovement(2, 2)).bytes(valuesBlock({{0, (uint32_t)P}, {2, 0x19}}));
        feed(u.b, 2);
        Buf v = updateHeader(1);
        v.u8(0).pguid(P).bytes(valuesBlock({{0x16, 50}, {0x2CA, 1}, {0x2CB, 2}}));
        feed(v.b, 3);
        std::vector<WorldMsg> s = w.snapshot();
        bool ok = s.size() == 1;
        // Read the creates back as the client does: values only up to its field count.
        Cursor c(s[0].bytes.data() + 2, s[0].bytes.size() - 2);
        uint32_t blocks = c.u32();
        c.u8();
        uint32_t seen_me = 0, seen_p = 0;
        for (uint32_t i = 0; i < blocks && ok; i++) {
            c.u8();
            uint64_t g = c.pguid();
            c.u8();
            bool self = *c.p & 1;
            skipMovementBlock(c);
            uint8_t n = c.u8();
            std::vector<uint32_t> m(n);
            for (auto &x : m) x = c.u32();
            size_t lim = self ? 0x502 : 0x1E6, set = 0;
            for (size_t f = 0; f < (size_t)n * 32; f++)
                if (m[f / 32] >> (f % 32) & 1) {
                    ok = ok && f < lim;
                    c.u32(), set++;
                }
            (g == ME ? seen_me : seen_p) = (uint32_t)set;
        }
        check("save state: another player's fields past 0x1E6 left out", ok && seen_p == 3);
        check("save state: the client's own player keeps its private fields", seen_me == 3);
        check("save state: the client reads it to its last byte", ok && !c.bad && c.left() == 0);
    }

    {   // A player's create: the server pads its mask to 41 words, and the client needs that
        // (a shorter one is misread: the 0.9.64 crash when watching a recording started with Record).
        WorldTracker w;
        Buf login;
        login.u16(SMSG_LOGIN_VERIFY_WORLD).u32(0).f(0).f(0).f(0).f(0);
        std::vector<uint8_t> lm = login.b;
        w.feed(packetRec(lm, 1), 0);
        Buf u = updateHeader(1);
        Buf vals;
        vals.u8(41);
        for (int i = 0; i < 41; i++) vals.u32(i == 0 ? 0x5u : 0); // fields 0 and 2 set, 39 zero words of padding
        vals.u32(0x77).u32(4);
        u.u8(3).pguid(0x42).u8(4).bytes(livingMovement(1, 1)).bytes(vals.b);
        std::vector<uint8_t> um = u.b;
        w.feed(packetRec(um, 2), 0);
        std::vector<WorldMsg> s = w.snapshot();
        size_t block = 7; // after the opcode, count and transport byte
        check("player create kept as the server wrote it (41 mask words)",
              s.size() == 1 && s[0].bytes.size() == um.size() &&
                  memcmp(s[0].bytes.data() + block, um.data() + block, um.size() - block) == 0);
    }

    {   // A recording that starts now: entry + the world, then on; it replays and rebuilds the same world.
        const uint64_t P = 0x0000000000000042ull, N = 0xF130000F2A000333ull;
        WorldTracker live;
        std::vector<std::vector<uint8_t>> keep;
        auto feedLive = [&](const std::vector<uint8_t> &m, uint64_t us) {
            keep.push_back(m);
            live.feed(packetRec(keep.back(), us), 0);
        };
        Buf login;
        login.u16(SMSG_LOGIN_VERIFY_WORLD).u32(0).f(1).f(2).f(3).f(0);
        feedLive(login.b, 1000000);
        Buf u = updateHeader(2);
        u.u8(3).pguid(P).u8(4).bytes(livingMovement(1, 2)).bytes(valuesBlock({{0, (uint32_t)P}, {0x16, 4000}}));
        u.u8(2).pguid(N).u8(3).bytes(livingMovement(30, 40)).bytes(valuesBlock({{0, (uint32_t)N}, {0x16, 900}}));
        feedLive(u.b, 2000000);
        Buf mv;
        mv.u16(SMSG_MONSTER_MOVE).pguid(N).f(30).f(40).f(10).u32(3).u8(0).u32(0).u32(8000).u32(1).f(35).f(45).f(10);
        feedLive(mv.b, 60000000); // a minute later: a path of 8 s
        std::vector<WorldMsg> start = recordingStart(live, 0, 5.5f, 6.5f, 7.5f, 1.0f, 70000, 900000);
        check("start: entry first, at the player", start.size() == 3 && get16(start[0].bytes.data()) == SMSG_NEW_WORLD &&
                                                       get32(&start[0].bytes[2]) == 0);
        float sx;
        memcpy(&sx, &start[0].bytes[6], 4);
        check("start: entry position", sx == 5.5f);
        check("start: the move keeps its tick, gets the start's clock", get16(start[2].bytes.data()) == SMSG_MONSTER_MOVE &&
                                                                         start[2].tick == 60000 && start[2].osms == 900000);
        // As a file: the start, a frame in the world, later packets.
        File f;
        for (auto &m : start) {
            std::vector<uint8_t> b(8 + m.bytes.size());
            put32(&b[0], m.tick), put32(&b[4], m.osms);
            memcpy(&b[8], m.bytes.data(), m.bytes.size());
            f.rec(REC_PACKET, 0, b.data(), (uint32_t)b.size());
        }
        f.frame(1, FRAME_IN_WORLD);
        f.packet(20, 0x0A9);
        f.frame(30, FRAME_IN_WORLD);
        Plan p = makePlan(f.d.data(), f.d.size(), 0, 0, 0, true);
        check("start: a file that replays", p.ok && p.entry_op == SMSG_NEW_WORLD && near(p.entry_us, 0) && near(p.start_us, 0.1));
        WorldTracker again;
        Reader r;
        r.open(f.d.data(), f.d.size());
        Rec x;
        size_t pos = r.pos;
        while (r.next(x)) {
            if (x.us > 0) break; // the start records are all at time 0
            again.feed(x, pos);
            pos = r.pos;
        }
        check("start: the file rebuilds the same world", again.errors == 0 && again.objs.size() == 2 &&
                                                            again.objs[N].vals[0x16] == 900 && again.moves.size() == 1);
    }

    {   // 1.2: a rewind's save state read a slice at a time gives what the one-go reading gave.
        File f;
        auto put = [&](const std::vector<uint8_t> &m, uint64_t us) {
            std::vector<uint8_t> b(8 + m.size());
            put32(&b[0], (uint32_t)(us / 1000)), put32(&b[4], (uint32_t)(us / 1000) + 7);
            memcpy(&b[8], m.data(), m.size());
            f.rec(REC_PACKET, us, b.data(), (uint32_t)b.size());
        };
        Buf login;
        login.u16(SMSG_LOGIN_VERIFY_WORLD).u32(409).f(1).f(2).f(3).f(0);
        put(login.b, 0);
        const uint64_t S = 1000000;
        // 300 units over 5 minutes: created, updated, moved, some out of range, some created
        // inside compressed updates; a frame record now and then.
        for (uint32_t i = 0; i < 300; i++) {
            uint64_t g = 0xF130000F2A000000ull + i, t = (uint64_t)i * S;
            Buf inner;
            inner.u32(1).u8(0).u8(3).pguid(g).u8(3).bytes(livingMovement((float)i, 6)).bytes(
                valuesBlock({{0, (uint32_t)g}, {0x16, 100 + i}}));
            if (i % 3 == 0) {
                Buf cu;
                cu.u16(SMSG_COMPRESSED_UPDATE_OBJECT).u32((uint32_t)inner.b.size()).bytes(zlibStored(inner.b));
                put(cu.b, t + 1000);
            } else {
                Buf u = updateHeader(1);
                u.u8(3).pguid(g).u8(3).bytes(livingMovement((float)i, 6)).bytes(valuesBlock({{0, (uint32_t)g}, {0x16, 100 + i}}));
                put(u.b, t + 1000);
            }
            Buf v = updateHeader(1);
            v.u8(0).pguid(g).bytes(valuesBlock({{0x16, 50 + i}}));
            put(v.b, t + 300000);
            Buf mv;
            mv.u16(SMSG_MONSTER_MOVE).pguid(g).f((float)i).f(6).f(10).u32(i).u8(1);
            put(mv.b, t + 500000);
            if (i % 7 == 0 && i > 10) {
                Buf oor = updateHeader(1);
                oor.u8(4).u32(1).pguid(g - 10);
                put(oor.b, t + 700000);
            }
            Buf a;
            a.u16(SMSG_UPDATE_AURA_DURATION).u8((uint8_t)(i % 5)).u32(1000 * i);
            put(a.b, t + 800000);
            if (i % 10 == 0) f.frame((t + 900000) / 100000, FRAME_IN_WORLD);
        }
        // The one-go reading (buildSnapshot before 1.2, its loop as it was).
        struct Ref {
            std::vector<WorldMsg> msgs;
            std::unordered_set<uint64_t> created;
            size_t resume = 0, entry = 0;
            uint32_t osms = 0;
            bool ok = false;
        };
        auto oneGo = [&](uint64_t at, uint64_t until) {
            Ref o;
            WorldTracker w;
            w.inflate = inflateFn;
            w.created = &o.created;
            Reader r;
            r.open(f.d.data(), f.d.size());
            Rec x;
            size_t pos = r.pos;
            bool past = false;
            while (r.next(x)) {
                if (x.us > at) {
                    past = true;
                    break;
                }
                w.feed(x, pos);
                pos = r.pos;
            }
            if (!w.have_entry) return o;
            o.ok = true;
            o.msgs = w.snapshot();
            o.osms = w.last_osms, o.resume = pos, o.entry = w.entry_pos;
            if (past && x.us <= until) {
                w.feed(x, pos);
                while (r.next(x) && x.us <= until) w.feed(x, pos);
            }
            return o;
        };
        auto same = [](const std::vector<WorldMsg> &a, const std::vector<WorldMsg> &b) {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); i++)
                if (a[i].us != b[i].us || a[i].tick != b[i].tick || a[i].osms != b[i].osms || a[i].bytes != b[i].bytes)
                    return false;
            return true;
        };
        uint64_t at = 200 * S + 400000, until = at + 3 * S;
        Ref ref = oneGo(at, until);
        check("save state reference: a world to rebuild", ref.ok && ref.msgs.size() > 3 && ref.created.size() >= 200);
        for (uint32_t slice : {UINT32_MAX, 64u, 1u}) {
            SnapshotBuild b;
            b.start(f.d.data(), f.d.size(), HEADER_BYTES, inflateFn, true, at, until);
            uint32_t frames = 0;
            while (!b.step(slice)) frames++;
            char what[96];
            snprintf(what, sizeof what, "save state in slices of %u records: the same messages", slice);
            check(what, b.done && b.ok && same(b.msgs, ref.msgs));
            snprintf(what, sizeof what, "slices of %u: same created objects, entry, resume point, clock", slice);
            check(what, b.created == ref.created && b.entry_pos == ref.entry && b.resume_pos == ref.resume &&
                            b.osms == ref.osms && b.objects > 0 && b.records > 0);
            if (slice == 1) check("slices of 1 record: one step per record", frames > 500 && b.steps == frames + 1);
            if (slice == UINT32_MAX) check("all at once: one step", frames == 0);
        }
        {   // Without a save state: only the objects created from the entry up to the target.
            std::unordered_set<uint64_t> want;
            WorldTracker w;
            w.inflate = inflateFn;
            w.created = &want;
            Reader r;
            r.open(f.d.data(), f.d.size());
            Rec x;
            size_t pos = r.pos;
            while (r.next(x) && x.us <= 15 * S) w.feed(x, pos);
            SnapshotBuild b;
            b.start(f.d.data(), f.d.size(), HEADER_BYTES, inflateFn, false, 0, 15 * S);
            while (!b.step(5)) {
            }
            check("no save state: the created objects only", b.ok && b.msgs.empty() && b.created == want &&
                                                                 want.size() == 15);
        }
        {   // A recording without a world entry before `at`: no save state (the replay plays from the entry).
            File g;
            Buf u = updateHeader(1);
            u.u8(3).pguid(5).u8(3).bytes(livingMovement(1, 2)).bytes(valuesBlock({{0, 5u}}));
            std::vector<uint8_t> b0(8 + u.b.size());
            memcpy(&b0[8], u.b.data(), u.b.size());
            g.rec(REC_PACKET, 1000, b0.data(), (uint32_t)b0.size());
            SnapshotBuild b;
            b.start(g.d.data(), g.d.size(), HEADER_BYTES, inflateFn, true, 50 * S, 53 * S);
            check("no entry: done, no save state", b.step(64) && b.done && !b.ok && b.msgs.empty());
            check("a finished build stays finished", b.step(64) && b.steps == 1);
        }
        {   // Started again (a second seek while one is read): nothing of the first stays.
            SnapshotBuild b;
            b.start(f.d.data(), f.d.size(), HEADER_BYTES, inflateFn, true, 290 * S, 293 * S);
            for (int i = 0; i < 20; i++) b.step(16);
            b.start(f.d.data(), f.d.size(), HEADER_BYTES, inflateFn, true, at, until);
            while (!b.step(100)) {
            }
            check("started again: the new target's state", b.ok && same(b.msgs, ref.msgs) && b.created == ref.created);
        }
    }

    {   // Frame time histogram.
        FrameHist h;
        memset(&h, 0, sizeof h);
        h.bucket = (uint32_t *)calloc(FrameHist::BUCKETS + 1, 4);
        for (int i = 1; i <= 100; i++) h.add(i * 0.5); // 0.5 .. 50 ms
        h.add(2500);                                    // a freeze past the last bucket
        check("frames and max", h.frames == 101 && h.max_ms == 2500);
        check("median", fabs(h.percentile(0.5) - 25.51) < 0.02);
        check("p99", fabs(h.percentile(0.99) - 50.01) < 0.02);
        check("p100 = max", h.percentile(1.0) == 2500);
        check("average", fabs(h.avg() - (2525.0 + 2500) / 101) < 1e-9);
        free(h.bucket);
    }

    {   // 0.9.65: group list members, name responses, the game clock.
        // A real name response (2026-11-26 recording): Paladinagain, human, female, paladin.
        static const uint8_t real[] = {0x51, 0x00, 0x26, 0x6e, 0xa0, 0x3b, 0, 0, 0, 0, 'P', 'a', 'l', 'a', 'd', 'i',
                                       'n', 'a', 'g', 'a', 'i', 'n', 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0};
        std::vector<uint8_t> built = nameResponse(0x3BA06E26ull, "Paladinagain", 1, 1, 2);
        check("name response: same bytes as the server's", built.size() == sizeof real &&
                                                                memcmp(built.data(), real, sizeof real) == 0);
        check("name response guid", nameResponseGuid(real, sizeof real) == 0x3BA06E26ull);
        // Group list: raid, 2 members, then leader, loot method, looter, threshold.
        std::vector<uint8_t> gl = {0x7D, 0x00, 1, 0, 2, 0, 0, 0};
        auto member = [&](const char *n, uint64_t g) {
            gl.insert(gl.end(), n, n + strlen(n) + 1);
            uint8_t b[8];
            put64(b, g);
            gl.insert(gl.end(), b, b + 8);
            gl.push_back(1), gl.push_back(0);
        };
        member("Kaskade", 0x3B9B6D86ull);
        member("It", 0x3B9DE420ull);
        for (int i = 0; i < 19; i++) gl.push_back(0);
        std::vector<std::pair<uint64_t, std::string>> ms;
        check("group list: members", groupMembers(gl.data(), gl.size(), ms) && ms.size() == 2 &&
                                         ms[0].first == 0x3B9B6D86ull && ms[0].second == "Kaskade" &&
                                         ms[1].first == 0x3B9DE420ull && ms[1].second == "It");
        check("group list: truncated", !groupMembers(gl.data(), 20, ms));
        // The recording's clock: 0x1AA664F2 = 19:50, day and month as packed.
        uint32_t t = 0x1AA664F2;
        check("game time: same with 0 s", shiftGameTime(t, 0) == t);
        check("game time: 59 s is no minute", shiftGameTime(t, 59) == t);
        uint32_t back = shiftGameTime(t, -1928);
        check("game time: 1928 s back = 32 minutes back (19:18)", (back & 63) == 18 && ((back >> 6) & 31) == 19 &&
                                                                      (back >> 11) == (t >> 11));
        uint32_t late = shiftGameTime(t, 5 * 3600); // past midnight: next day, next weekday
        unsigned wd = (t >> 11) & 7, d = ((t >> 14) & 63);
        check("game time: over midnight", ((late >> 6) & 31) == 0 && (late & 63) == 50 &&
                                              ((late >> 11) & 7) == (wd + 1) % 7 &&
                                              (((late >> 14) & 63) == d + 1 || ((late >> 14) & 63) == 0));
        check("game time: and back", shiftGameTime(late, -5 * 3600) == t);
        // 2026-12-31 23:59 + 1 minute = 2027-01-01 00:00.
        uint32_t ny = 59 | 23 << 6 | 4u << 11 | 30u << 14 | 11u << 20 | 26u << 24;
        uint32_t ny2 = shiftGameTime(ny, 60);
        check("game time: new year", ny2 == (0u | 0u << 6 | 5u << 11 | 0u << 14 | 0u << 20 | 27u << 24));
    }

    { // 0.9.68: controlled units, loot responses, leaving a replay
        Buf cu;
        cu.u16(SMSG_CLIENT_CONTROL_UPDATE).pguid(0xF130000A1B000123ull).u8(1);
        uint64_t g = 0;
        bool allow = false;
        check("control update: parsed", controlUpdate(cu.b.data(), (uint32_t)cu.b.size(), &g, &allow) &&
                                            g == 0xF130000A1B000123ull && allow);
        check("control update: truncated", !controlUpdate(cu.b.data(), (uint32_t)cu.b.size() - 1, &g, &allow));
        Buf other;
        other.u16(SMSG_LOOT_RESPONSE).pguid(5).u8(1);
        check("control update: other opcode", !controlUpdate(other.b.data(), (uint32_t)other.b.size(), &g, &allow));
        uint8_t zero[] = {0x59, 0x01, 0x00, 0x01}; // packed GUID 0 (empty mask)
        check("control update: guid 0", controlUpdate(zero, 4, &g, &allow) && g == 0 && allow);

        const uint64_t me = 0x1234, mc = 0xF130000A1B000123ull;
        ControlTracker t;
        t.update(mc, true, me), t.update(me, false, me);
        check("control: mind control starts", t.mover == mc);
        t.update(0x999, false, me);
        check("control: another unit's allow 0 changes nothing", t.mover == mc);
        t.update(mc, false, me), t.update(me, true, me);
        check("control: and ends", t.mover == 0);
        t.update(mc, true, me);
        t.update(me, true, me); // the player given back without the unit's own message
        check("control: the player again", t.mover == 0);

        MoverRec m = {mc, 1.5f, -2.25f, 30.0f, 3.0f, 0x81};
        uint8_t body[MOVER_BODY];
        writeMoverBody(body, m);
        MoverRec r = readMoverBody(body);
        check("mover body: round trip", r.guid == mc && r.x == 1.5f && r.y == -2.25f && r.z == 30.0f &&
                                            r.facing == 3.0f && r.move_flags == 0x81);
        MoverRec b = m;
        b.x = 3.5f;
        MoverRec mid = interpolateMover(m, 1000, b, 2000, 1500);
        check("mover: interpolated", fabs(mid.x - 2.5f) < 1e-4f && mid.guid == mc);
        b.guid = 0;
        check("mover: another unit next frame: the earlier one", interpolateMover(m, 1000, b, 2000, 1500).x == 1.5f);
        MoverRec none = m;
        none.guid = 0;
        check("mover: none", interpolateMover(none, 1000, m, 2000, 1500).guid == 0);

        Buf loot;
        loot.u16(SMSG_LOOT_RESPONSE).u64(0xF1300004E6012345ull).u8(1).u32(0).u8(0);
        check("loot response: guid", lootResponseGuid(loot.b.data(), (uint32_t)loot.b.size()) == 0xF1300004E6012345ull);
        check("loot response: short", lootResponseGuid(loot.b.data(), 9) == 0);

        check("leave: logout request sent", leaveSend(CMSG_LOGOUT_REQUEST) && leaveSend(CMSG_PING));
        check("leave: nothing else sent", !leaveSend(0x12E) && !leaveSend(0x095));
        check("leave: logout answers received", leaveReceive(SMSG_LOGOUT_RESPONSE) && leaveReceive(SMSG_LOGOUT_COMPLETE));
        check("leave: world messages still dropped", !leaveReceive(SMSG_UPDATE_OBJECT) && !leaveReceive(SMSG_NEW_WORLD));

        // The skipped save still marks every addon unloaded (the client's list walk).
        {
            std::map<uint32_t, uint32_t> mem;
            std::map<uint32_t, uint8_t> flags;
            const uint32_t first = 0x100, link = 0x104, base = 0x40;
            mem[link] = base;
            uint32_t entries[3] = {0x1000, 0x2000, 0x3000};
            mem[first] = entries[0];
            for (int i = 0; i < 3; i++) {
                flags[entries[i] + 0x18] = 1;
                mem[base + entries[i] + 4] = i < 2 ? entries[i + 1] : 0x3001; // odd: end of the list
            }
            auto rd = [&](uint32_t a) { return mem.count(a) ? mem[a] : 0u; };
            int n = clearAddonLoadedFlags(first, link, rd, [&](uint32_t a) { flags[a] = 0; });
            check("leave: every addon marked unloaded", n == 3 && !flags[0x1018] && !flags[0x2018] && !flags[0x3018]);
            mem[first] = 0;
            check("leave: empty addon list", clearAddonLoadedFlags(first, link, rd, [&](uint32_t) {}) == 0);
        }
    }

    { // 1.0: the own side of a trade window (TRADE records)
        const uint64_t trader = 0x3B9F06FAull, sand = 0x400000000073D37Cull, other = 0x4000000000290000ull;
        TradeRec t = {};
        t.trader = trader, t.items[0] = sand, t.items[6] = other, t.money = 12345, t.accepted = 1;
        uint8_t body[TRADE_BODY];
        writeTradeBody(body, t);
        TradeRec r = readTradeBody(body);
        check("trade body: round trip", r.trader == trader && r.items[0] == sand && r.items[6] == other &&
                                            r.items[3] == 0 && r.money == 12345 && r.accepted == 1);
        check("trade body: size", TRADE_BODY == 72);

        // Recording: what the client shows each frame (the 3 Dec raid recording: a stack
        // given, accepted, the window closed by TRADE_COMPLETE).
        TradeRecorder rec;
        TradeRec none = {};
        TradeRec open = {};
        open.trader = trader;
        check("trade rec: no window, nothing", !rec.update(none));
        check("trade rec: window opens empty, nothing", !rec.update(open));
        TradeRec item = open;
        item.items[0] = sand;
        check("trade rec: an item put in", rec.update(item));
        check("trade rec: same frame again, nothing", !rec.update(item));
        TradeRec acc = item;
        acc.accepted = 1;
        check("trade rec: accepted", rec.update(acc));
        check("trade rec: closed, nothing", !rec.update(none));
        // The client keeps the closed window's items (0xB716D0 is emptied at the next open).
        TradeRec stale = acc;
        stale.trader = 0;
        check("trade rec: closed with stale items, nothing", !rec.update(stale));
        check("trade rec: next window empty, nothing", !rec.update(open));
        TradeRec again = open;
        again.items[0] = sand; // the same item again, in a new window
        check("trade rec: same item in a new window", rec.update(again));
        TradeRec other_trader = again;
        other_trader.trader = 0x3B9DACE1ull;
        check("trade rec: another trader with the same items", rec.update(other_trader));
        TradeRec gold = {};
        gold.trader = 0x3B9DACE1ull, gold.money = 500;
        check("trade rec: money only", rec.update(gold));

        // Replay: what changes in the client.
        TradeRec cur = open; // the replayed OPEN_WINDOW: the window, empty
        TradeChanges c = tradeChanges(cur, acc);
        check("trade apply: item and accepted", c.count == 2 && c.slot[0] && !c.slot[1] && c.accepted && !c.money);
        TradeRec done = acc;
        check("trade apply: already so, nothing", tradeChanges(done, acc).count == 0);
        check("trade apply: no window (a seek into the trade), nothing", tradeChanges(none, acc).count == 0);
        TradeRec elsewhere = open;
        elsewhere.trader = 0x3B9DACE1ull;
        check("trade apply: another trader's window, nothing", tradeChanges(elsewhere, acc).count == 0);
        TradeRec back = item; // the client took the accept back (BACK_TO_TRADE): the record says so too
        TradeChanges u = tradeChanges(acc, back);
        check("trade apply: accept taken back", u.count == 1 && u.accepted);
        TradeRec removed = open;
        TradeChanges rm = tradeChanges(item, removed);
        check("trade apply: item taken out", rm.count == 1 && rm.slot[0]);
        TradeRec g2 = open;
        g2.money = 10000;
        TradeChanges gm = tradeChanges(open, g2);
        check("trade apply: money", gm.count == 1 && gm.money);
        check("trade apply: a record without a trader, nothing", tradeChanges(cur, none).count == 0);

        // Older readers, and every reader, step over the record.
        File f;
        f.packet(1, 0x120); // SMSG_TRADE_STATUS
        f.rec(REC_TRADE, 150000, body, TRADE_BODY);
        f.packet(2, 0x120);
        Reader rd;
        rd.open(f.d.data(), f.d.size());
        Rec x;
        int packets = 0, trades = 0;
        while (rd.next(x)) {
            if (x.type == REC_PACKET) packets++;
            if (x.type == REC_TRADE && x.size == TRADE_BODY) trades++;
        }
        check("trade record: read between packets", packets == 2 && trades == 1);
        FileInfo info = scanFile(f.d.data(), f.d.size());
        check("trade record: the file list skips it", info.ok && info.packets == 2 && info.last_us == 200000);
    }

    // --- 1.0.1: the camera between benchmark runs (camstate) ---------------------------------
    {
        using namespace camstate;
        static uint8_t cam[0x268];
        memset(cam, 0, sizeof cam);
        auto setv = [&](int v, float f) { wrf(cam, valueOffset(v), f); };
        setv(DIST, 12.5f), setv(YAW, 0.0f), setv(PITCH, -0.35f), setv(HEIGHT, 0.4f);
        wru(cam, FLAGS, 0x5); // bits that are not easing
        wrf(cam, POS, 100), wrf(cam, POS + 4, 200), wrf(cam, POS + 8, 30);
        State ref = capture(cam);
        check("camera: state read", ref.ok && ref.v[DIST] == 12.5f && ref.v[PITCH] == -0.35f && ref.easing == 0 &&
                                        ref.pos[1] == 200);
        check("camera: the fields as the client lays them out",
              valueOffset(DIST) == 0xEC && valueOffset(YAW) == 0xF0 && valueOffset(PITCH) == 0xF4 &&
                  valueOffset(YAW_OFS) == 0x100 && valueOffset(PITCH_OFS) == 0x108 && valueOffset(V_10C) == 0x10C);

        // One run of the client: the camera swings by a fixed angle, eases its distance and
        // pitch towards targets of its own, and sets an unrelated bit.
        auto run = [&]() {
            setv(YAW, wrapAngle(rdf(cam, valueOffset(YAW)) + 0.2618f)); // 15 degrees
            for (int i = 0; i < N_EASES; i++)
                if (EASES[i].value == DIST || EASES[i].value == PITCH) {
                    wru(cam, EASES[i].block, 123456);
                    wrf(cam, EASES[i].block + 4, 500);
                    wrf(cam, EASES[i].block + 8, EASES[i].value == DIST ? 20.0f : -0.1f);
                    wru(cam, FLAGS, rdu(cam, FLAGS) | EASES[i].flag);
                }
            setv(DIST, 15.0f), setv(PITCH, -0.2f);
            wru(cam, FLAGS, rdu(cam, FLAGS) | 0x100);
        };
        bool same = true, cycled = false;
        for (int r = 0; r < 30; r++) {
            restore(cam, ref); // the catch-up's end of every run, the first included
            State s = capture(cam);
            same = same && maxDiff(s, ref) == 0 && s.easing == 0;
            run();
            cycled = cycled || maxDiff(capture(cam), ref) > 0.2f;
        }
        check("camera: the same state at the start of 30 runs", same);
        check("camera: (each run moved it)", cycled);
        check("camera: (the last run left easing on)", (rdu(cam, FLAGS) & EASE_FLAGS) != 0);
        restore(cam, ref);
        bool settled = true;
        for (int i = 0; i < N_EASES; i++) {
            const Ease &e = EASES[i];
            if (rdu(cam, e.block) != 0 || rdf(cam, e.block + 4) != 0 || rdf(cam, e.block + 8) != ref.v[e.value] ||
                rdf(cam, e.block + 12) != ref.v[e.value])
                settled = false;
        }
        check("camera: every easing settled at the restored value", settled);
        check("camera: easing bits cleared, the other bits kept", (rdu(cam, FLAGS) & EASE_FLAGS) == 0 &&
                                                                      (rdu(cam, FLAGS) & 0x105) == 0x105);
        uint32_t flags = 0;
        for (int i = 0; i < N_EASES; i++) flags |= EASES[i].flag;
        check("camera: seven easings, one bit each", flags == EASE_FLAGS);
        check("camera: restore stays inside the object", [] {
            uint32_t end = 0;
            for (int i = 0; i < N_EASES; i++) end = std::max(end, EASES[i].block + 16);
            return end <= SPAN && valueOffset(N_VALUES) <= SPAN && SPAN <= 0x268;
        }());

        // Yaw differences wrap around: 179 and -179 degrees are 2 degrees apart.
        State a = ref, b = ref;
        a.v[YAW] = 3.124f, b.v[YAW] = -3.124f;
        check("camera: yaw difference wraps", fabsf(maxDiff(a, b) - 0.0352f) < 0.001f);
        setv(PITCH, NAN);
        check("camera: junk is not a state", !capture(cam).ok);
        char line[256];
        format(ref, line, sizeof line);
        check("camera: log line", strstr(line, "dist 12.50 yd") && strstr(line, "pitch -20.1 deg") &&
                                      strstr(line, "easing 0x00000000"));
    }

    // --- 1.0.1: the client's finished effects between benchmark runs (fxlists) -----------------
    {
        // A small model of the client's effects: refcounted, linked {+0x88 back, +0x8C next}
        // into lists whose head is a pointer in memory (0x620360 links at the front,
        // 0x6203A0 unlinks, 0x6210E0 releases and frees at zero).
        std::map<uint32_t, uint32_t> mem;
        std::map<uint32_t, int> refs;
        std::map<uint32_t, bool> stuck; // model left with the world: never "done"
        uint32_t next_addr = 0x01000000;
        const uint32_t HEAD = fxlists::FINISHED;
        auto rd = [&](uint32_t a) -> uint32_t { auto it = mem.find(a); return it == mem.end() ? 0 : it->second; };
        auto valid = [&](uint32_t a) { return a >= 0x10000; };
        auto unlink = [&](uint32_t e) {
            uint32_t back = rd(e + 0x88), next = rd(e + 0x8C);
            if (back) mem[back] = next;
            if (next) mem[next + 0x88] = back;
            mem[e + 0x88] = 0, mem[e + 0x8C] = 0;
        };
        auto link = [&](uint32_t e) {
            unlink(e);
            mem[e + 0x88] = HEAD;
            mem[e + 0x8C] = rd(HEAD);
            mem[HEAD] = e;
            if (rd(e + 0x8C)) mem[rd(e + 0x8C) + 0x88] = e + 0x8C;
        };
        auto release = [&](uint32_t e) {
            if (--refs[e] == 0) {
                unlink(e);
                refs.erase(e), stuck.erase(e);
            }
        };
        auto finish = [&](bool is_stuck, int nrefs) {
            uint32_t e = next_addr;
            next_addr += 0x100;
            refs[e] = nrefs, stuck[e] = is_stuck;
            link(e);
            return e;
        };
        // The client's frame update (0x61F6B6): unlinks and releases those whose model is done.
        auto frame = [&]() {
            for (uint32_t e = rd(HEAD); e;) {
                uint32_t next = rd(e + 0x8C);
                if (!stuck[e]) unlink(e), release(e);
                e = next;
            }
        };
        auto drop = [&](uint32_t e) { unlink(e), release(e); };
        auto count = [&]() { return fxlists::count(rd(HEAD), fxlists::EFFECT_NEXT, rd, valid); };

        // 40 runs: each leaves 6 effects whose model left with the world, and 20 ordinary ones.
        uint32_t most = 0, without = 0;
        for (int pass = 0; pass < 2; pass++) {
            mem.clear(), refs.clear(), stuck.clear();
            for (int r = 0; r < 40; r++) {
                if (pass == 1) fxlists::dropAll(HEAD, rd, valid, drop); // the run's start (benchFx)
                for (int i = 0; i < 20; i++) finish(false, 1);
                for (int i = 0; i < 6; i++) finish(true, 1);
                for (int f = 0; f < 3; f++) frame();
                if (pass == 1) most = std::max(most, count());
            }
            if (pass == 0) without = count();
        }
        check("effects: without the release the list grows by each run", without == 240);
        check("effects: with it the list stays at one run's leftovers", most == 6);
        check("effects: nothing left referenced after the last release",
              (fxlists::dropAll(HEAD, rd, valid, drop), count() == 0 && refs.empty()));

        // An effect still held elsewhere is only unlinked: its holder frees it later.
        uint32_t held = finish(true, 2);
        finish(true, 1);
        uint32_t n = fxlists::dropAll(HEAD, rd, valid, drop);
        check("effects: one held elsewhere is unlinked, not freed", n == 2 && count() == 0 && refs.count(held) &&
                                                                         refs[held] == 1);
        // A drop that does not unlink ends the walk instead of looping.
        finish(true, 1);
        uint32_t calls = 0;
        n = fxlists::dropAll(HEAD, rd, valid, [&](uint32_t) { calls++; });
        check("effects: a drop that does not unlink stops the walk", n == 1 && calls == 1);
        check("effects: the client's list addresses", fxlists::TIMED == 0xC4DEC8 && fxlists::FINISHED == 0xC4DEE4 &&
                                                          fxlists::VISUALS_B == 0xC4DE2C);
    }

    printf("The client's clock across replays (1.2)\n");
    {
        replayclock::Clock c{};
        uint32_t real = 1000000;
        int64_t rec = 0;
        auto at = [&]() { c.calls = 0; return c.now(real, [&] { return rec; }); };
        c.start(real);
        check("first replay: starts from the PC's clock", at() == real);
        rec = 50000;
        c.follow(rec);
        check("follow: no jump", at() == 1000000);
        rec += 90000; // a seek of 90 s, played in 2 s
        real += 2000;
        uint32_t seek = at();
        check("seek: the clock runs ahead", seek == 1090000 && c.aheadMs(real) == 88000);
        c.letGo(); // Leave
        real += 10000;
        uint32_t left = at();
        check("after Leave: real speed, still ahead", left == 1100000 && c.aheadMs(real) == 88000);
        // The main loop reads the clock at the frame's start and sleeps until that + 1 ms: a clock
        // put back in between is a sleep of the whole difference.
        uint32_t frame_start = at();
        c.start(real); // the second replay of the process, in the click
        uint32_t after = at();
        check("second replay: the clock does not go back", (int32_t)(after - frame_start) >= 0);
        check("second replay: the main loop's sleep stays short", (int32_t)(frame_start + 1 - after) <= 1);
        real += 5000; // the map loads
        check("second replay: real speed while loading", at() == after + 5000);
        rec = 7000; // another recording, its own times
        c.follow(rec);
        rec += 16;
        real += 16;
        check("second replay: follows its recording", at() == after + 5016);
        real += 600000; // a pause of 10 minutes: behind, or less ahead
        uint32_t paused = at();
        check("pause: stands still", paused == after + 5016 && c.aheadMs(real) < 0);
        c.letGo();
        c.start(real);
        check("third replay, after a long pause: no jump either way", at() == paused);
        // Ticks wrap around at 49.7 days.
        replayclock::Clock w{};
        real = 0xFFFFFF00u;
        w.start(real);
        real += 0x200;
        check("tick wrap-around", w.now(real, [] { return (int64_t)0; }) == 0x100);
        // A busy loop on the clock gets a moving one.
        rec = 0;
        c.follow(rec);
        c.calls = replayclock::Clock::BUSY_CALLS;
        uint32_t b0 = c.last, b1 = c.now(real, [&] { return rec; }), b2 = c.now(real, [&] { return rec; });
        check("busy wait: one ms per call", b1 == b0 + 1 && b2 == b0 + 2 && c.spins == 1);
    }

    printf("The connection's ping in a replay (1.3.1)\n");
    {
        // The client's timer (0x537FF0): a ping when the clock is 30 s past the last one. The
        // server (MaNGOS, WorldSocket::HandlePing): a ping under 27 s after the previous one
        // counts, one that is not starts the count again, more than 10 closes the connection.
        struct Link {
            replayclock::Clock c{};
            replayclock::PingThreads pt{};
            uint32_t real = 5000000, last = real, sent_real = real;
            int64_t rec = 0;
            bool fixed;
            uint32_t pings = 0, quick = 0, worst = 0, gap_min = 0xFFFFFFFF, gap_max = 0;
            explicit Link(bool f) : fixed(f) {
                c.start(real);
                c.follow(rec);
            }
            uint32_t osTime(uint32_t thread) { // netrec.cpp's osTimeDetour; 1 = the main thread
                if (pt.in(thread)) return real;
                if (thread != 1) return c.last;
                c.calls = 0;
                return c.now(real, [&] { return rec; });
            }
            void timer() { // the network thread, 2
                if (fixed) last = replayclock::lastPing(last, real), pt.tid[replayclock::PingThreads::TIMER] = 2;
                if ((int32_t)(osTime(2) - 30000 - last) >= 0) {
                    last = osTime(2);
                    uint32_t gap = real - sent_real;
                    quick = gap < 27000 ? quick + 1 : 0;
                    if (quick > worst) worst = quick;
                    if (gap < gap_min) gap_min = gap;
                    if (gap > gap_max) gap_max = gap;
                    sent_real = real, pings++;
                }
                pt.tid[replayclock::PingThreads::TIMER] = 0;
            }
            void run(uint32_t ms, double speed) {
                for (uint32_t t = 0; t < ms; t += 100) {
                    real += 100, rec += (int64_t)(100 * speed);
                    osTime(1);
                    timer();
                }
            }
            void jumps(int n) { // +30 s, less than a second apart
                for (int i = 0; i < n; i++) rec += 30000, run(900, 1);
            }
        };
        Link old(false), now(true);
        old.jumps(14), now.jumps(14);
        check("up to 1.3: +30 s jumps 0.9 s apart are a ping each, the server closes", old.worst > 10 && old.pings >= 13);
        now.run(120000, 1);
        check("now: the pings stay 30 s apart", now.pings == 4 && now.gap_min == 30000 && now.gap_max == 30000);
        Link old2(false), now2(true);
        old2.run(600000, 2), now2.run(600000, 2);
        check("up to 1.3: ten minutes at x2 close the connection too", old2.worst > 10 && old2.gap_max <= 15100);
        check("now: x2 changes nothing", now2.pings == 20 && now2.worst == 0);
        Link old3(false), now3(true);
        old3.run(300000, 0), now3.run(300000, 0);
        check("a pause: pings go on (none up to 1.3)", old3.pings == 0 && now3.pings == 10);
        // A connection made after a replay notes its time on the clock left ahead by the jumps.
        Link re(true);
        re.jumps(40);
        re.c.letGo();
        re.last = re.osTime(1);
        bool ahead = (int32_t)(re.last - re.real) > 1000000;
        re.pings = 0;
        re.run(65000, 1);
        check("a connection made after a replay: pings from the first 30 s on", ahead && re.pings == 2);
        // The marks are per thread: the main thread keeps the replay's clock meanwhile.
        re.pt.tid[replayclock::PingThreads::PONG] = 2;
        check("only the thread in the ping code gets the PC's clock",
              re.osTime(2) == re.real && re.osTime(1) != re.real && re.osTime(3) == re.c.last && !re.pt.in(0));
        check("the last ping's time across the tick wrap-around",
              replayclock::lastPing(0x10, 0xFFFFFFF0u) == 0xFFFFFFF0u && replayclock::lastPing(0xFFFFFFF0u, 0x10) == 0xFFFFFFF0u);
    }

    if (g_failures) {
        printf("test_netrec: %d FAILED\n", g_failures);
        return 1;
    }
    printf("test_netrec: all passed\n");
    return 0;
}
