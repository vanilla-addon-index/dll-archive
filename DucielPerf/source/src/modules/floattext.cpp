// Floating combat text (0.9.11-0.9.24), split out of framestats.cpp: the
// counters of the world text pass (FT_* in framestats.h) and the settings that
// change it, ft_life_ms, ft_cap, ft_projcache, ft_merge and ft_mergeheals
// (docs/floating-combat-text-analysis.md). The detours are switched on and off
// by framestats' on-demand hook table (framestats_internal.h).
#include "floattext.h"
#include "framestats_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/core.h"
#include "../core/game.h"
#include "../core/timing.h"
#include "floattext_core.h"
#include "ftmerge_core.h"
#include "ftplace_core.h"

namespace fstats {

namespace {
inline int64_t now() { return timing::now(); }
} // namespace

// Floating combat text (docs/floating-combat-text-analysis.md). PlayerName.cpp
// keeps one container per unit (pool 0xCE870C) in the list at 0xCE8730 (link
// offset [0xCE8728], next = [node + link + 4], end = 0 or low bit set); each
// has 4 number slots at +0x20..+0x2C (WORLDTEXTSTRING*, 0 = free).
ThisFn o_ftPass, o_ftRender, o_ftRebuild, o_ftScreenRect, o_ftMove;
This1Fn o_ftUpdate, o_ftScale, o_ftAlpha, o_ftViewRect;
This2aFn o_ftWorldToScreen, o_ftHasModel;
This3Fn o_ftObject, o_ftPeriodicText;
This4Fn o_ftSpawn, o_ftPeriodicDamage;

// ft_cap state (main thread only).
int g_ft_cap;             // 0: off
uint32_t g_ft_live;       // numbers alive: list walk after each pass + numbers created since
int g_ft_periodic;        // > 0 inside the periodic aura log's damage / absorb-resist text calls
uint32_t g_ft_capped_all; // numbers dropped by the cap since the game started

// ft_projcache / ft_merge state (0.9.13, main thread only).
int g_ft_projcache;       // 0 off, 1 our placer, 2 verify (both run, the client's result is used)
int g_ft_merge;           // 0 off, else the threshold
ftplace::Work g_place_work;
uint32_t g_place_done, g_place_fallback, g_place_checked, g_place_mismatch; // since the game started
ftmerge::State g_merge;
uint32_t g_merged_hits, g_merged_numbers;
struct DamageCtx {
    bool on;
    uint32_t amount, spell;
};
DamageCtx g_dmg; // set while 0x6128B0 runs (the damage number of one hit)

// 0.9.24: heal numbers. The 1.12 client shows none; SuperWoW (SuperWoWhook.dll)
// detours the client's heal log handlers and adds a number for each heal
// through 0x6C7840 -> 0x6C73F0 (type 0, or 2 for a crit), with the amount as
// plain digits and a colour object in its own image (green). That is the only
// way to tell a heal from damage at the spawn: the colour pointer lies inside
// SuperWoW's image. Direct heals, HoTs and the server's vampirism (damage done
// returned as healing) all come this way and cannot be told apart, so they
// share one group key: they merge into one total (crits separately).
int g_ft_merge_heals = 1;            // cfg ft_mergeheals: also merge heal numbers (when ft_merge is on)
constexpr uint32_t HEAL_KEY = 0xFFFFFFFEu; // the group's "spell" for heals (not a pointer)
uint32_t g_merged_heals;             // heal hits merged since the game started
namespace {
#ifdef DP_TEST
uint32_t g_test_heal_lo, g_test_heal_hi;
bool isHealColour(uint32_t color) { return color >= g_test_heal_lo && color < g_test_heal_hi; }
#else
uint32_t g_heal_lo, g_heal_hi; // SuperWoWhook.dll image, looked up once
bool g_heal_looked;
bool isHealColour(uint32_t color) {
    if (!g_heal_looked) {
        g_heal_looked = true;
        if (HMODULE m = GetModuleHandleA("SuperWoWhook.dll")) {
            const uint8_t *b = (const uint8_t *)m;
            uint32_t pe = *(const uint32_t *)(b + 0x3C);
            g_heal_lo = (uint32_t)(uintptr_t)m;
            g_heal_hi = g_heal_lo + *(const uint32_t *)(b + pe + 0x50); // SizeOfImage
        }
    }
    return color >= g_heal_lo && color < g_heal_hi;
}
#endif
// The amount of a heal number: its text is plain digits ("123"); anything
// else (empty, other characters, more than 9 digits) -> 0 = not merged.
uint32_t healAmount(const char *t) {
    if (!t) return 0;
    uint32_t v = 0;
    int n = 0;
    for (; t[n]; n++) {
        if (t[n] < '0' || t[n] > '9' || n >= 9) return 0;
        v = v * 10 + (uint32_t)(t[n] - '0');
    }
    return n ? v : 0;
}

inline int usedSlots(uint32_t c) {
    const uint32_t *s = (const uint32_t *)(uintptr_t)(c + 0x20);
    return (s[0] != 0) + (s[1] != 0) + (s[2] != 0) + (s[3] != 0);
}

// ~1 µs for ~240 units. Sets g_ft_live and, when counting, the FT_LIVE gauge.
void countLive(bool gauge) {
#ifndef DP_TEST
    uint32_t link = *(const uint32_t *)0xCE8728;
    uint32_t c = *(const uint32_t *)0xCE8730;
    uint32_t units = 0, live = 0;
    while (c && !(c & 1) && units < 20000) {
        units++;
        live += usedSlots(c);
        c = *(const uint32_t *)(uintptr_t)(c + link + 4);
    }
    g_ft_live = live;
    if (gauge) {
        Slot &s = g_cur.c[FT_LIVE];
        s.calls = live;
        s.bytes = units;
    }
#endif
}
} // namespace

// 0x6C7900: no arguments (ECX unused), plain ret through its tail jump to 0x6C8820.
// The walk runs after the pass: what is left on screen once expired numbers are gone.
uint32_t __fastcall ftPassDetour(uint32_t ecx, int edx) {
    int64_t t = begin(FT_PASS);
    uint32_t r = o_ftPass(ecx, edx);
    end(FT_PASS, t);
    if (t || g_ft_cap) countLive(t != 0); // the list only changes on this thread
    return r;
}

// 0x6C6D40: __thiscall(container, nowMs), ret 4.
uint32_t __fastcall ftUpdateDetour(uint32_t c, int edx, uint32_t nowMs) {
    int64_t t = begin(FT_UPDATE);
    uint32_t r = o_ftUpdate(c, edx, nowMs);
    end(FT_UPDATE, t);
    return r;
}

// 0x6C8820: no arguments, plain ret (reached by `jmp` from 0x6C7945).
uint32_t __fastcall ftRenderDetour(uint32_t ecx, int edx) {
    int64_t t = begin(FT_RENDER);
    uint32_t r = o_ftRender(ecx, edx);
    end(FT_RENDER, t);
    return r;
}

// --- ft_merge (0.9.13, ftmerge_core.h) ---------------------------------------------------
// Runs inside the add wrapper, i.e. during packet handling, never during the
// world text pass: containers and numbers may be read and changed.
namespace {
#ifdef DP_TEST
uint32_t clientTimeMs() { return GetTickCount(); }
uint64_t targetGuid() { return 0; }
bool containerAlive(uint32_t c) { return c != 0; }
void destroyNumber(uint32_t) {}
#else
uint32_t clientTimeMs() { return ((uint32_t(__cdecl *)())0x42C010)(); } // the clock numbers are aged with
uint64_t targetGuid() { return wow::unitGUID("target"); }
// Still in the world text list (a unit's container is freed when the unit goes away).
bool containerAlive(uint32_t c) {
    if (!c) return false;
    uint32_t link = *(const uint32_t *)0xCE8728;
    uint32_t n = *(const uint32_t *)0xCE8730;
    for (uint32_t units = 0; n && !(n & 1) && units < 20000; units++) {
        if (n == c) return true;
        n = *(const uint32_t *)(uintptr_t)(n + link + 4);
    }
    return false;
}
void destroyNumber(uint32_t n) { ((void(__fastcall *)(uint32_t))0x6C86A0)(n); } // vtable dtor + pool free
#endif

int slotOf(uint32_t c, uint32_t n) {
    const uint32_t *s = (const uint32_t *)(uintptr_t)(c + 0x20);
    for (int i = 0; i < 4; i++)
        if (n && s[i] == n) return i;
    return -1;
}

// The client's add (0x6C73F0) with our text: the new number, 0 if the unit's 4 slots are full.
uint32_t createNumber(uint32_t c, uint32_t type, const char *text, uint32_t color, uint32_t x) {
    uint32_t before[4];
    memcpy(before, (const void *)(uintptr_t)(c + 0x20), sizeof before);
    o_ftSpawn(c, 0, type, (uint32_t)(uintptr_t)text, color, x);
    const uint32_t *s = (const uint32_t *)(uintptr_t)(c + 0x20);
    for (int i = 0; i < 4; i++)
        if (!before[i] && s[i]) {
            g_ft_live++;
            return s[i];
        }
    return 0;
}

// New text for a number: the next update rebuilds its string from it (scale
// -1 forces 0x6C82C0 -> 0x6C81A0, the client's own path), and it lives on
// from now (it also restarts its rise and fade-in).
void rewriteNumber(uint32_t n, const char *text, uint32_t now) {
    char *dst = (char *)(uintptr_t)(n + 0x3C);
    size_t len = strlen(text);
    if (len > 0x3F) len = 0x3F;
    memcpy(dst, text, len);
    dst[len] = 0;
    *(float *)(uintptr_t)(n + 0x2C) = -1.0f;
    *(uint32_t *)(uintptr_t)(n + 0x24) = now;
}

// The unit's 4 slots are full: its oldest number of the same type becomes the merged one.
uint32_t reuseNumber(uint32_t c, uint32_t type) {
    const uint32_t *s = (const uint32_t *)(uintptr_t)(c + 0x20);
    uint32_t best = 0;
    for (int i = 0; i < 4; i++) {
        uint32_t n = s[i];
        if (!n || *(const uint32_t *)(uintptr_t)(n + 8) != type) continue;
        if (!best || (int32_t)(*(const uint32_t *)(uintptr_t)(n + 0x24) - *(const uint32_t *)(uintptr_t)(best + 0x24)) < 0)
            best = n;
    }
    return best;
}

// 0.9.14: the group just merged: remove the numbers it showed before, through
// the client's own destroy (0x6C86A0, what an expired number gets) and slot
// clear, as the move-to-target path does. Runs during packet handling, never
// inside the world text pass. A number is only removed if it is still the
// one we recorded: its unit is alive, the pointer is in one of its slots, and
// its type and spawn time are unchanged (else it expired, or its memory now
// holds another number, or ft_merge reused it).
uint32_t g_merge_removed; // since the game started
void removeShown(ftmerge::Group &g, uint32_t type) {
    uint32_t last_unit = 0;
    bool last_alive = false;
    for (uint32_t i = 0; i < g.nshown; i++) {
        const ftmerge::Shown &s = g.shown[i];
        if (s.unit != last_unit) {
            last_unit = s.unit;
            last_alive = containerAlive(s.unit);
        }
        if (!last_alive) continue;
        int slot = slotOf(s.unit, s.number);
        if (slot < 0 || *(const uint32_t *)(uintptr_t)(s.number + 8) != type ||
            *(const uint32_t *)(uintptr_t)(s.number + 0x24) != s.spawn)
            continue;
        destroyNumber(s.number);
        ((uint32_t *)(uintptr_t)(s.unit + 0x20))[slot] = 0;
        if (g_ft_live) g_ft_live--;
        g_merge_removed++;
    }
    g.nshown = 0;
}

// One damage hit about to be created on container c. true: not created
// (merged). false: create it normally; *show = its group, to record the number.
bool mergeHit(uint32_t c, uint32_t type, uint32_t color, uint32_t x, ftmerge::Group **show) {
    uint32_t now = clientTimeMs();
    bool periodic = g_ft_periodic > 0;
    ftmerge::Key k{g_dmg.spell, color, (uint8_t)type, (uint8_t)periodic};
    ftmerge::Group &g = ftmerge::groupFor(g_merge, k, now);
    uint64_t tg = targetGuid();
    bool is_target = tg && *(const uint64_t *)(uintptr_t)(c + 0x10) == tg;
    ftmerge::Action a = ftmerge::hit(g, g_ft_merge, c, is_target, g_dmg.amount);
    if (a == ftmerge::SHOW) {
        *show = &g;
        return false;
    }
    if (a == ftmerge::MERGE_FIRST) removeShown(g, type);
    g_merged_hits++;
    if (g_counting && timing::threadId() == g_main_tid) g_cur.c[FT_MERGED].calls++;
    char text[0x40];
    ftmerge::text(text, g);
    // The merged number may have expired, left the screen or lost its unit.
    if (g.number && !(containerAlive(g.number_unit) && slotOf(g.number_unit, g.number) >= 0)) g.number = 0;
    uint32_t anchor = ftmerge::anchorUnit(g);
    if (!containerAlive(anchor)) anchor = c;
    if (g.number && g.number_unit != anchor && g.target_unit == anchor) {
        // The target was hit after the merged number appeared elsewhere: move it there.
        int i = slotOf(g.number_unit, g.number);
        destroyNumber(g.number);
        ((uint32_t *)(uintptr_t)(g.number_unit + 0x20))[i] = 0;
        if (g_ft_live) g_ft_live--;
        g.number = 0;
    }
    if (g.number) {
        rewriteNumber(g.number, text, now);
        return true;
    }
    if (ftext::capDrops(g_ft_cap, periodic, g_ft_live)) { // ft_cap applies to the merged number too
        g_ft_capped_all++;
        if (g_counting) g_cur.c[FT_CAPPED].calls++;
        return true;
    }
    uint32_t unit = anchor, n = createNumber(anchor, type, text, color, x);
    if (!n && anchor != c) n = createNumber(unit = c, type, text, color, x);
    if (!n && (n = reuseNumber(unit = anchor, type)) != 0) rewriteNumber(n, text, now);
    if (n) {
        g.number = n;
        g.number_unit = unit;
        g_merged_numbers++;
        if (g_counting) g_cur.c[FT_MERGED].bytes++;
    }
    return true;
}
} // namespace

// 0x6C73F0: __thiscall(container, type, text, color*, unused), ret 0x10. Its
// caller (0x6C7840) ignores the result, so skipping it is what the client
// itself does when the unit's 4 slots are full.
uint32_t __fastcall ftSpawnDetour(uint32_t c, int edx, uint32_t type, uint32_t text, uint32_t color, uint32_t x) {
    ftmerge::Group *show = nullptr; // ft_merge: the group whose shown number this hit creates
    bool mergeable = g_ft_merge && c && (type == 0 || type == 2) && timing::threadId() == g_main_tid;
    if (mergeable && g_dmg.on) {
        if (mergeHit(c, type, color, x, &show)) return 0;
    } else if (mergeable && g_ft_merge_heals && isHealColour(color)) {
        // 0.9.24: a SuperWoW heal number (see isHealColour).
        if (uint32_t amount = healAmount((const char *)(uintptr_t)text)) {
            DamageCtx saved = g_dmg;
            g_dmg = DamageCtx{true, amount, HEAL_KEY};
            bool merged = mergeHit(c, type, color, x, &show);
            g_dmg = saved;
            if (merged) {
                g_merged_heals++;
                return 0;
            }
        }
    }
    if (ftext::capDrops(g_ft_cap, g_ft_periodic > 0, g_ft_live)) {
        g_ft_capped_all++;
        if (g_counting && timing::threadId() == g_main_tid) g_cur.c[FT_CAPPED].calls++;
        return 0;
    }
    int64_t t = begin(FT_SPAWN);
    bool track = (t || g_ft_cap) && c;
    int before = track ? usedSlots(c) : 0;
    uint32_t slots[4] = {};
    if (show) memcpy(slots, (const void *)(uintptr_t)(c + 0x20), sizeof slots);
    uint32_t r = o_ftSpawn(c, edx, type, text, color, x);
    if (show) { // 0.9.14: remembered, so that it is removed if the group merges
        const uint32_t *s = (const uint32_t *)(uintptr_t)(c + 0x20);
        for (int i = 0; i < 4; i++)
            if (s[i] && s[i] != slots[i])
                ftmerge::recordShown(*show, s[i], c, *(const uint32_t *)(uintptr_t)(s[i] + 0x24));
    }
    int created = track && usedSlots(c) > before ? usedSlots(c) - before : 0;
    g_ft_live += (uint32_t)created;
    end(FT_SPAWN, t, (uint64_t)created);
    return r;
}

// 0x6C81A0: __thiscall(number), plain ret.
uint32_t __fastcall ftRebuildDetour(uint32_t n, int edx) {
    int64_t t = begin(FT_REBUILD);
    uint32_t r = o_ftRebuild(n, edx);
    end(FT_REBUILD, t);
    return r;
}

// Inside one number's update 0x6C7CC0 (0.9.12), each at its call there.
// 0x6C80B0 / 0x6C82E0: __thiscall(number, ageMs), ret 4, no result used.
uint32_t __fastcall ftScaleDetour(uint32_t n, int edx, uint32_t age) {
    int64_t t = begin(FT_SCALE);
    uint32_t r = o_ftScale(n, edx, age);
    end(FT_SCALE, t);
    return r;
}
uint32_t __fastcall ftAlphaDetour(uint32_t n, int edx, uint32_t age) {
    int64_t t = begin(FT_ALPHA);
    uint32_t r = o_ftAlpha(n, edx, age);
    end(FT_ALPHA, t);
    return r;
}
// 0x768320: __thiscall(rect source, &rect), ret 4, returns a bool in EAX.
uint32_t __fastcall ftViewRectDetour(uint32_t p, int edx, uint32_t out) {
    int64_t t = begin(FT_PROJECT);
    uint32_t r = o_ftViewRect(p, edx, out);
    end(FT_PROJECT, t);
    return r;
}
// 0x483EE0: __thiscall(worldFrame, &worldPos, &screenPos), ret 8, returns a bool in AL.
uint32_t __fastcall ftWorldToScreenDetour(uint32_t wf, int edx, uint32_t pos, uint32_t out) {
    int64_t t = begin(FT_PROJECT);
    uint32_t r = o_ftWorldToScreen(wf, edx, pos, out);
    end(FT_PROJECT, t);
    return r;
}
// 0x509520: __fastcall(1, &rect), plain ret (coordinate conversion of the clamped rect).
uint32_t __fastcall ftScreenRectDetour(uint32_t a, int edx) {
    int64_t t = begin();
    uint32_t r = o_ftScreenRect(a, edx);
    if (t) {
        int64_t d = now() - t;
        Slot &p = g_cur.c[FT_PROJECT], &q = g_cur.c[FT_PLACE];
        p.calls++, p.ticks += d;
        q.calls++, q.ticks += d;
    }
    return r;
}

// --- ft_projcache (0.9.13, ftplace_core.h) --------------------------------------------------
// 0x509520 places the number's rect through 0x509720 (call at 0x50957E, the
// world text's only path there): __fastcall(&out[2], layer, &rect, &moved),
// ret 8. 0x509720 runs the search 0x5097A0 and turns its rect into a point.
This2aFn o_ftPlace;

namespace {
// The client's tables the search uses (.rdata, build 5875).
const uint32_t k_place_fns[4] = {0x5091C0, 0x509300, 0x509360, 0x5093C0}; // 0x808870: push up/left/right/down
#ifdef DP_TEST
const int32_t *placeOrder() { return nullptr; }
bool placeTablesOk() { return true; }
uint32_t placeClamp(ftplace::Rect *, uint32_t, const ftplace::Rect &) { return 0; }
uint32_t placeStart(uint32_t) { return 0; }
uint32_t placeMaxIter(const ftplace::Rect *) { return 0; }
#else
const int32_t *placeOrder() { return (const int32_t *)0x8087E0; } // 9 rows of 4 directions
bool placeTablesOk() {
    if (memcmp((const void *)0x808870, k_place_fns, sizeof k_place_fns) != 0) return false;
    for (int i = 0; i < 36; i++)
        if (placeOrder()[i] < -1 || placeOrder()[i] > 3) return false;
    return true;
}
// 0x509BF0: __fastcall(&out or null, mode, rect by value), ret 0x10: mode 0
// clamps the rect into the screen (out), both return the screen-edge flags.
uint32_t placeClamp(ftplace::Rect *out, uint32_t mode, const ftplace::Rect &r) {
    typedef uint32_t(__fastcall * F)(uint32_t, uint32_t, float, float, float, float);
    return ((F)0x509BF0)((uint32_t)(uintptr_t)out, mode, r.t, r.l, r.b, r.r);
}
uint32_t placeStart(uint32_t flags) { return ((uint32_t(__fastcall *)(uint32_t))0x509D80)(flags); } // row 0..8
uint32_t placeMaxIter(const ftplace::Rect *r) {                                                      // 0x509DD0
    return ((uint32_t(__fastcall *)(uint32_t))0x509DD0)((uint32_t)(uintptr_t)r);
}
#endif
uint32_t placeOffscreen(const ftplace::Rect &r, void *) { return placeClamp(nullptr, 1, r); }

// Our search: false when anything is unexpected (the caller then runs the client's).
bool fastPlace(uint32_t layer, const ftplace::Rect *r, float out[2], uint32_t *moved) {
    if (layer > 1 || !r) return false;
    const uint32_t *arr = (const uint32_t *)(uintptr_t)(0xBE0B8C + layer * 16); // TSGrowableArray: cap, count, data
#ifdef DP_TEST
    return false;
#endif
    uint32_t cap = arr[0], count = arr[1], data = arr[2];
    if (count > cap || count > 100000 || (count && !data)) return false;
    ftplace::Rect root = {};
    uint32_t start = placeStart(placeClamp(&root, 0, *r));
    if (start > 8) return false;
    uint32_t max_iter = placeMaxIter(r);
    ftplace::Env e{(const ftplace::Rect *)(uintptr_t)data, count, placeOrder() + start * 4, &placeOffscreen, nullptr};
    ftplace::Rect res;
    if (ftplace::placeFast(g_place_work, e, *r, root, max_iter, res) == ftplace::TOO_BIG) return false;
    ftplace::placeOutput(res, *r, out, moved);
    return true;
}
} // namespace

uint32_t __fastcall ftPlaceDetour(uint32_t out, int layer, uint32_t rect, uint32_t moved) {
    int mode = g_ft_projcache;
    if (!mode || !out || !moved || timing::threadId() != g_main_tid) return o_ftPlace(out, layer, rect, moved);
    float o[2];
    uint32_t m;
    if (!fastPlace((uint32_t)layer, (const ftplace::Rect *)(uintptr_t)rect, o, &m)) {
        g_place_fallback++;
        return o_ftPlace(out, layer, rect, moved);
    }
    if (mode == 2) { // verify: the client's result is the one used
        uint32_t r = o_ftPlace(out, layer, rect, moved);
        bool same = memcmp(o, (const void *)(uintptr_t)out, sizeof o) == 0 && m == *(uint32_t *)(uintptr_t)moved;
        g_place_checked++;
        if (g_counting) g_cur.c[FT_PLACE_CHECK].calls++;
        if (!same) {
            g_place_mismatch++;
            if (g_counting) g_cur.c[FT_PLACE_CHECK].bytes++;
            if (g_place_mismatch <= 10) {
                const float *c = (const float *)(uintptr_t)out;
                const ftplace::Rect *q = (const ftplace::Rect *)(uintptr_t)rect;
                LOG("ft_projcache verify: mismatch %u: rect %.6f %.6f %.6f %.6f -> ours %.6f %.6f (%u), client %.6f "
                    "%.6f (%u), layer %u rects, %u pops",
                    g_place_mismatch, q->t, q->l, q->b, q->r, o[0], o[1], m, c[0], c[1], *(uint32_t *)(uintptr_t)moved,
                    ((const uint32_t *)(uintptr_t)(0xBE0B8C + layer * 16))[1], g_place_work.pops);
            }
        }
        return r;
    }
    memcpy((void *)(uintptr_t)out, o, sizeof o);
    *(uint32_t *)(uintptr_t)moved = m;
    g_place_done++;
    if (g_counting) g_cur.c[FT_PLACE].bytes++;
    return out;
}

// 0x6128B0: __thiscall(unit, &attackerGuid, amount, spellRec, crit), ret 0x10:
// the damage number of one hit (all callers: periodic log, spell log, damage
// shield, melee). ft_merge reads the amount and spell while it runs.
This4Fn o_ftDamage;
uint32_t __fastcall ftDamageDetour(uint32_t u, int edx, uint32_t g, uint32_t amount, uint32_t spell, uint32_t crit) {
    DamageCtx saved = g_dmg;
    g_dmg.on = true;
    g_dmg.amount = amount;
    g_dmg.spell = spell;
    uint32_t r = o_ftDamage(u, edx, g, amount, spell, crit);
    g_dmg = saved;
    return r;
}
// 0x5C2770: __fastcall(GxString, &pos), plain ret.
uint32_t __fastcall ftMoveDetour(uint32_t s, int edx) {
    int64_t t = begin(FT_MOVE);
    uint32_t r = o_ftMove(s, edx);
    end(FT_MOVE, t);
    return r;
}
// Per unit in 0x6C6D40: 0x468460 __fastcall(typeMask, file, guidLo, guidHi, line), ret 0xC;
// 0x710450 __thiscall(model, 0, 0), ret 8. Both return EAX.
uint32_t __fastcall ftObjectDetour(uint32_t mask, int file, uint32_t lo, uint32_t hi, uint32_t line) {
    int64_t t = begin(FT_LOOKUP);
    uint32_t r = o_ftObject(mask, file, lo, hi, line);
    end(FT_LOOKUP, t);
    return r;
}
uint32_t __fastcall ftHasModelDetour(uint32_t model, int edx, uint32_t a, uint32_t b) {
    int64_t t = begin(FT_LOOKUP);
    uint32_t r = o_ftHasModel(model, edx, a, b);
    end(FT_LOOKUP, t);
    return r;
}

// SMSG_PERIODICAURALOG's damage number (0x626F47 call 0x6128B0, __thiscall(unit,
// &guid, amount, spell, crit), ret 0x10) and absorb/resist text (0x626F82 call
// 0x607140, __thiscall(unit, &guid, kind, spell), ret 0xC): what ft_cap drops.
uint32_t __fastcall ftPeriodicDamageDetour(uint32_t u, int edx, uint32_t g, uint32_t a, uint32_t s, uint32_t c) {
    g_ft_periodic++;
    uint32_t r = o_ftPeriodicDamage(u, edx, g, a, s, c);
    g_ft_periodic--;
    return r;
}
uint32_t __fastcall ftPeriodicTextDetour(uint32_t u, int edx, uint32_t g, uint32_t k, uint32_t s) {
    g_ft_periodic++;
    uint32_t r = o_ftPeriodicText(u, edx, g, k, s);
    g_ft_periodic--;
    return r;
}


// --- Floating combat text settings (0.9.12) --------------------------------------------

int g_ft_life;               // ft_life_ms as set (0 = the client's)
bool g_ft_life_pending;      // apply at the next frame end (the table is filled by the client's startup code)
ftext::LifeState g_ft_life_state;

#ifdef DP_TEST
int32_t g_test_ft_row[7] = {0x40000000, 150, 760, 1500, 0, 0, -1};
#endif
namespace {
#ifdef DP_TEST
volatile int32_t *ftRow() { return g_test_ft_row; }
#else
volatile int32_t *ftRow() { return (volatile int32_t *)0xCE8828; } // type 0 of the table (0x1C bytes per type)
#endif
} // namespace

void applyFtLife() {
    g_ft_life_pending = false;
    volatile int32_t *f = ftRow() + 1; // +4 fade-in end, +8 fade-out start, +0xC lifetime
    ftext::LifeResult r = ftext::setLife(f, g_ft_life, g_ft_life_state);
    if (r == ftext::LIFE_UNEXPECTED)
        LOG("ft_life_ms: type 0 holds %d/%d/%d ms (fade-in/fade-out/life), not the expected values; not changed",
            (int)f[0], (int)f[1], (int)f[2]);
    else
        LOG("ft_life_ms: %d (type 0: fade-in %d, fade-out %d, life %d ms)", g_ft_life, (int)f[0], (int)f[1], (int)f[2]);
}

bool setFtLifeMs(int ms) {
    g_ft_life = ftext::clampLife(ms);
    if (g_main_tid) applyFtLife(); // else at the first frame
    else g_ft_life_pending = true;
    return true;
}

bool setFtCap(int cap) {
    if (cap < 0) cap = 0;
    if (cap > 1000) cap = 1000;
    if (cap == g_ft_cap) return true;
    g_ft_cap = cap;
    g_failed[0] = 0;
    bool ok = applyFtHooks();
    LOG("ft_cap: %d%s%s%s", cap, ok ? "" : " (failed: ", ok ? "" : g_failed, ok ? "" : ")");
    return ok;
}

bool setFtProjCache(int mode) {
    if (mode < 0) mode = 0;
    if (mode > 2) mode = 2;
    if (mode == g_ft_projcache) return true;
    if (mode && !placeTablesOk()) {
        LOG("ft_projcache: the client's placer tables (0x808870, 0x8087E0) are not the expected ones; not enabled");
        return false;
    }
    if (g_ft_projcache == 2)
        LOG("ft_projcache verify: %u placements compared, %u mismatches", g_place_checked, g_place_mismatch);
    g_ft_projcache = mode;
    g_failed[0] = 0;
    bool ok = applyFtHooks();
    if (!ok && mode) g_ft_projcache = 0; // the call was not redirected: the detour never runs anyway
    LOG("ft_projcache: %d%s%s%s (so far: %u placements ours, %u by the client's code)", mode,
        ok ? "" : " (failed: ", ok ? "" : g_failed, ok ? "" : ")", g_place_done, g_place_fallback);
    return ok;
}

bool setFtMerge(int n) {
    n = ftmerge::clampThreshold(n);
    if (n == g_ft_merge) return true;
    g_ft_merge = n;
    memset(&g_merge, 0, sizeof g_merge);
    g_failed[0] = 0;
    bool ok = applyFtHooks();
    LOG("ft_merge: %d%s%s%s (so far: %u hits merged into %u numbers, %u shown numbers removed)", n, ok ? "" : " (failed: ",
        ok ? "" : g_failed, ok ? "" : ")", g_merged_hits, g_merged_numbers, g_merge_removed);
    return ok;
}


// --- Settings (framestats.h) -------------------------------------------------------------

int ftLifeMs() { return g_ft_life; }
int ftCap() { return g_ft_cap; }
int ftProjCache() { return g_ft_projcache; }
int ftMerge() { return g_ft_merge; }
int ftMergeHeals() { return g_ft_merge_heals; }
bool setFtMergeHeals(bool on) {
    if (on == (g_ft_merge_heals != 0)) return true;
    g_ft_merge_heals = on;
    LOG("ft_mergeheals: %s (so far %u heal hits merged)", on ? "on" : "off", g_merged_heals);
    return true;
}

#ifdef DP_TEST
// 0.9.14 host test of ft_merge through the add detour: fake units (slots at
// +0x20, GUID at +0x10) and a fake client add that fills a free slot.
namespace {
uint32_t g_tm_pool[64][0x80 / 4];
int g_tm_next;
uint32_t g_tm_now;
uint32_t __fastcall fakeSpawn(uint32_t c, int, uint32_t type, uint32_t text, uint32_t, uint32_t) {
    uint32_t *s = (uint32_t *)(uintptr_t)(c + 0x20);
    for (int i = 0; i < 4; i++)
        if (!s[i] && g_tm_next < 64) {
            uint32_t *n = g_tm_pool[g_tm_next++];
            memset(n, 0, 0x80);
            n[2] = type;
            n[9] = g_tm_now++; // +0x24 spawn time
            strncpy((char *)(n + 15), (const char *)(uintptr_t)text, 0x3F);
            s[i] = (uint32_t)(uintptr_t)n;
            return 1;
        }
    return 0;
}
} // namespace
void testMergeBegin(int threshold) {
    g_main_tid = timing::threadId();
    o_ftSpawn = &fakeSpawn;
    g_tm_next = 0;
    g_ft_merge = ftmerge::clampThreshold(threshold);
    memset(&g_merge, 0, sizeof g_merge);
    g_ft_cap = 0;
    g_ft_periodic = 0;
}
// One damage hit of `amount` (spell 0x1000) on the fake unit c.
void testMergeHit(uint32_t c, uint32_t amount) {
    g_dmg = DamageCtx{true, amount, 0x1000};
    char t[16];
    snprintf(t, sizeof t, "%u", amount);
    ftSpawnDetour(c, 0, 0, (uint32_t)(uintptr_t)t, 0xC4D8A0, 0);
    g_dmg.on = false;
}
// One SuperWoW-style heal number of `amount` (colour inside the fake SuperWoW range).
void testMergeHeal(uint32_t c, uint32_t amount, uint32_t colour, uint32_t type) {
    g_test_heal_lo = 0x10000000, g_test_heal_hi = 0x10100000;
    g_dmg.on = false;
    char t[16];
    snprintf(t, sizeof t, "%u", amount);
    ftSpawnDetour(c, 0, type, (uint32_t)(uintptr_t)t, colour, 0);
}
void testMergeEnd() {
    g_ft_merge = 0;
    memset(&g_merge, 0, sizeof g_merge);
    o_ftSpawn = nullptr;
}
#endif

} // namespace fstats
