// Test for the frame method lookup memo (src/modules/methodcache_core.h).
#include <stdio.h>
#include <string.h>

#include "../src/modules/methodcache_core.h"

using namespace methodcache;

static int g_failures;

static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static uint32_t addr(const char *s) { return (uint32_t)(uintptr_t)s; }

static Memo g_memo;

int main() {
    printf("test_methodcache\n");
    Stats st = {};
    Memo &m = g_memo;
    m.clear();

    static char show[] = "Show", setValue[] = "SetValue";
    const uint32_t FRAME = 0x80A000, STATUSBAR = 0x80B000;

    check("empty memo: miss", !m.find(FRAME, addr(show), 4));
    check("stored", m.put(FRAME, addr(show), 4, 17, st));
    const Entry *e = m.find(FRAME, addr(show), 4);
    check("hit with its ref", e && e->ref == 17);
    check("other class: miss", !m.find(STATUSBAR, addr(show), 4));
    check("nil result stored (ref 0)", m.put(STATUSBAR, addr(setValue), 8, 0, st));
    e = m.find(STATUSBAR, addr(setValue), 8);
    check("nil hit", e && e->ref == 0);

    // The interned string was collected and its address reused by another name.
    static char reused[] = "Hide";
    memcpy(show, reused, 5);
    check("same address, other bytes: miss", !m.find(FRAME, addr(show), 4));
    memcpy(show, "Show", 5);
    check("same address, same bytes again: hit", m.find(FRAME, addr(show), 4) != nullptr);
    check("same address, other length: miss", !m.find(FRAME, addr(show), 3));

    // Re-storing a key overwrites it.
    check("re-stored", m.put(FRAME, addr(show), 4, 99, st) && m.find(FRAME, addr(show), 4)->ref == 99);

    // Long names are not cached.
    static char longName[80];
    memset(longName, 'a', 60);
    longName[60] = 0;
    check("name over MAX_NAME: not stored", !m.put(FRAME, addr(longName), 60, 5, st));
    check("name over MAX_NAME: miss", !m.find(FRAME, addr(longName), 60));

    // Many classes x names: every entry either found with its own ref or evicted, never another's ref.
    static char names[200][12];
    uint32_t wrong = 0, found = 0;
    for (int i = 0; i < 200; i++) snprintf(names[i], sizeof names[i], "Method%d", i);
    for (uint32_t c = 0; c < 40; c++)
        for (int i = 0; i < 200; i++) m.put(0x900000 + c * 0x40, addr(names[i]), (uint32_t)strlen(names[i]), c * 1000 + i + 1, st);
    for (uint32_t c = 0; c < 40; c++)
        for (int i = 0; i < 200; i++) {
            const Entry *x = m.find(0x900000 + c * 0x40, addr(names[i]), (uint32_t)strlen(names[i]));
            if (x) {
                found++;
                if (x->ref != c * 1000 + i + 1) wrong++;
            }
        }
    printf("    8000 keys in %d slots: %u still found, %u evictions\n", SETS * WAYS, found, st.evictions);
    check("never another key's ref", wrong == 0);
    check("evictions counted", st.evictions > 0 && found <= (uint32_t)(SETS * WAYS));

    m.clear();
    check("cleared: miss", !m.find(0x900000, addr(names[0]), (uint32_t)strlen(names[0])));

    // remove()
    m.put(FRAME, addr(show), 4, 3, st);
    m.remove(m.find(FRAME, addr(show), 4));
    check("removed: miss", !m.find(FRAME, addr(show), 4));

    // storable(): when a finished lookup may be kept.
    uint32_t ref = 123;
    Walk w = {};
    check("no 0x702000 call (another DLL answered): not stored", storable(w, true, &ref) == R_NOT_WALKED);
    w = {true, false, false, 42};
    check("method found: stored with its ref", storable(w, false, &ref) == STORE && ref == 42);
    check("method found but nil returned: not stored", storable(w, true, &ref) == R_FOUND_NIL);
    w = {true, false, false, 0};
    check("no method anywhere, nil returned: stored as nil", storable(w, true, &ref) == STORE && ref == 0);
    check("no method in our tables, value returned (other DLL): not stored", storable(w, false, &ref) == R_OTHER_VALUE);
    w = {true, true, false, 42};
    check("a table not built yet: not stored", storable(w, false, &ref) == R_UNBUILT);
    w = {true, true, false, 0};
    check("a table not built yet, nil: not stored", storable(w, true, &ref) == R_UNBUILT);
    w = {true, false, true, 0};
    check("ref not found again (or nested lookup): not stored", storable(w, false, &ref) == R_UNKNOWN);

    // Spread over the sets with addresses like the game's: 25 class vtables close
    // together in .rdata, 2000 interned names on the heap 0x28 bytes apart (the
    // session above stored ~1300 keys and had 100-350 evictions with the old mix).
    static uint8_t per[SETS];
    memset(per, 0, sizeof per);
    uint32_t keys = 0, over = 0;
    for (uint32_t c = 0; c < 25; c++)
        for (uint32_t i = 0; i < 80; i++) {
            uint32_t s = Memo::setOf(0x806C00 + c * 0x58, 0x1A2B0010 + (c * 80 + i) * 0x28);
            if (++per[s] > WAYS) over++;
            keys++;
        }
    int empty = 0;
    for (int s = 0; s < SETS; s++) empty += per[s] == 0;
    printf("    %u game-like keys in %d sets of %d: %u past a full set, %d sets empty\n", keys, SETS, WAYS, over, empty);
    check("game-like keys: under 1% land in a full set", over * 100 < keys);

    // Pushes as the client's lua_rawgeti / lua_pushnil (0x6F3C35.., 0x6F37F0).
    {
        uint32_t cur = 0x111, on = 1;
        Taint t = {&cur, &on};
        uint32_t dst[4] = {9, 9, 9, 9};
        const uint32_t fn_clean[4] = {6, 0, 0xABCD, 0x55}; // a function, no taint word
        pushCopy(dst, fn_clean, t);
        check("copy, untainted: 16 bytes, taint = current owner, owner kept",
              dst[0] == 6 && dst[1] == 0x111 && dst[2] == 0xABCD && dst[3] == 0x55 && cur == 0x111);
        const uint32_t fn_tainted[4] = {6, 0x222, 0xBEEF, 0};
        pushCopy(dst, fn_tainted, t);
        check("copy, tainted, tainting on: word copied and becomes the owner",
              dst[1] == 0x222 && dst[2] == 0xBEEF && cur == 0x222);
        cur = 0x111, on = 0;
        pushCopy(dst, fn_tainted, t);
        check("copy, tainted, tainting off: word copied, owner unchanged", dst[1] == 0x222 && cur == 0x111);
        uint32_t nil[4] = {7, 7, 0x77, 0x77};
        pushNil(nil, t);
        check("nil: tag 0, taint = owner, value words untouched", nil[0] == 0 && nil[1] == 0x111 && nil[2] == 0x77);
        on = 1;
        const uint32_t ud_clean[4] = {2, 0, 0x1000, 0}, ud_tainted[4] = {2, 0x333, 0x1000, 0};
        readTaint(ud_clean, t);
        check("t[0] read, untainted: no lasting effect", cur == 0x111);
        readTaint(ud_tainted, t);
        check("t[0] read, tainted, on: becomes the owner", cur == 0x333);
        cur = 0x111, on = 0;
        readTaint(ud_tainted, t);
        check("t[0] read, tainted, off: no lasting effect", cur == 0x111);
    }

    printf(g_failures ? "test_methodcache: %d FAILED\n" : "test_methodcache: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
