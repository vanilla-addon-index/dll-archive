// Test for unit / bag event coalescing (src/modules/eventcoalesce_core.h): which
// signals are dispatched at once, which are dropped, what the end of the frame
// sends again, and what is never touched.
#include <stdio.h>
#include <string>
#include <vector>

#include "../src/modules/eventcoalesce_core.h"

using namespace eventcoalesce;

static int g_failures;

static void check(const char *what, bool ok) {
    printf("  %-66s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

// Made-up ids; the module looks the real ones up by name.
enum : uint32_t { EV_HEALTH = 16, EV_MANA = 17, EV_AURA = 41, EV_BAG = 328, EV_OTHER = 99 };
static int clsOf(uint32_t id) {
    switch (id) {
    case EV_HEALTH: return HEALTH;
    case EV_MANA: return POWER;
    case EV_AURA: return AURA;
    case EV_BAG: return BAGS;
    default: return NONE;
    }
}
static const char *nameOf(uint32_t id) {
    switch (id) {
    case EV_HEALTH: return "H";
    case EV_MANA: return "M";
    case EV_AURA: return "A";
    case EV_BAG: return "B";
    default: return "X";
    }
}

static const char FMT_S[] = "%s", FMT_D[] = "%d", FMT_SS[] = "%s%s";

struct Client {
    State *s = new State();
    std::vector<std::string> got;
    uint32_t now = 1000;
    ~Client() { delete s; }
    void sig(uint32_t id, const char *unit) { sigf(id, FMT_S, unit); }
    void sigf(uint32_t id, const char *fmt, const char *unit) {
        if (onSignal(*s, id, clsOf(id), fmt, unit, 0, now)) got.push_back(std::string(nameOf(id)) + ":" + (unit ? unit : "nil"));
    }
    void bag(int b) {
        if (onSignal(*s, EV_BAG, BAGS, FMT_D, nullptr, b, now)) got.push_back("B:" + std::to_string(b));
    }
    int endFrame() {
        return flush(
            *s, now,
            [&](const Key &k) {
                got.push_back(std::string(nameOf(k.id)) + ":" + (k.isstr ? std::string(k.str) : std::to_string(k.num)) +
                              (k.fmt == (k.isstr ? FMT_S : FMT_D) ? "" : "(fmt?)"));
            },
            clsOf);
    }
    std::string str() const {
        std::string r;
        for (const std::string &g : got) r += (r.empty() ? "" : ",") + g;
        return r;
    }
};

int main() {
    printf("test_eventcoalesce\n");

    {
        Client c;
        c.endFrame();
        c.sig(EV_HEALTH, "raid1");
        check("single signal: dispatched at once", c.str() == "H:raid1");
        check("single signal: nothing at frame end", c.endFrame() == 0 && c.str() == "H:raid1");
    }
    {
        Client c;
        c.endFrame();
        for (int i = 0; i < 20; i++) c.sig(EV_HEALTH, "raid1");
        check("20 x same key: 1 at once", c.str() == "H:raid1");
        check("20 x same key: 1 at frame end", c.endFrame() == 1 && c.str() == "H:raid1,H:raid1");
        check("counts: passed 1, dropped 19, trailing 1",
              c.s->st[HEALTH].passed == 1 && c.s->st[HEALTH].dropped == 19 && c.s->st[HEALTH].trailing == 1);
        c.sig(EV_HEALTH, "raid1");
        check("next frame: first signal at once again", c.str() == "H:raid1,H:raid1,H:raid1");
        check("next frame: nothing pending", c.endFrame() == 0);
    }
    {
        Client c;
        c.endFrame();
        c.sig(EV_HEALTH, "raid1");
        c.sig(EV_HEALTH, "raid2");
        c.sig(EV_HEALTH, "target");
        c.sig(EV_MANA, "raid1");
        c.sig(EV_AURA, "raid1");
        check("different units / events: all at once", c.str() == "H:raid1,H:raid2,H:target,M:raid1,A:raid1");
        c.sig(EV_AURA, "raid1");
        c.sig(EV_HEALTH, "raid2");
        c.sig(EV_HEALTH, "raid2");
        c.sig(EV_HEALTH, "raid1");
        c.endFrame();
        check("frame end: first-drop order, one each",
              c.str() == "H:raid1,H:raid2,H:target,M:raid1,A:raid1,A:raid1,H:raid2,H:raid1");
    }
    {
        Client c;
        c.endFrame();
        c.sig(EV_HEALTH, "Raid1");
        c.sig(EV_HEALTH, "raid1");
        check("case matters (tokens are compared as given)", c.str() == "H:Raid1,H:raid1");
    }
    {
        Client c;
        c.endFrame();
        c.sig(EV_OTHER, "raid1");
        c.sig(EV_OTHER, "raid1");
        check("other events: untouched", c.str() == "X:raid1,X:raid1" && c.endFrame() == 0);
    }
    {
        Client c;
        c.endFrame();
        c.sigf(EV_HEALTH, FMT_SS, "raid1");
        c.sigf(EV_HEALTH, FMT_SS, "raid1");
        c.sigf(EV_AURA, FMT_D, "raid1");
        c.sigf(EV_AURA, FMT_D, "raid1");
        c.sigf(EV_HEALTH, nullptr, "raid1");
        c.sigf(EV_HEALTH, nullptr, "raid1");
        check("other format: untouched", c.str() == "H:raid1,H:raid1,A:raid1,A:raid1,H:raid1,H:raid1");
        check("other format: counted as skipped", c.s->st[HEALTH].skipped == 4 && c.s->st[AURA].skipped == 2);
        c.sig(EV_HEALTH, nullptr);
        c.sig(EV_HEALTH, nullptr);
        check("null string: untouched", c.endFrame() == 0 && c.s->st[HEALTH].skipped == 6);
    }
    {
        Client c;
        c.endFrame();
        std::string longArg(ARGLEN, 'x'), fits(ARGLEN - 1, 'y');
        c.sig(EV_HEALTH, longArg.c_str());
        c.sig(EV_HEALTH, longArg.c_str());
        c.sig(EV_HEALTH, fits.c_str());
        c.sig(EV_HEALTH, fits.c_str());
        check("argument too long: untouched; ARGLEN-1 coalesced", c.got.size() == 3 && c.endFrame() == 1 &&
                                                                       c.got.back() == "H:" + fits);
    }
    {
        Client c;
        c.endFrame();
        c.bag(0);
        c.bag(0);
        c.bag(-2);
        c.bag(4);
        c.bag(0);
        c.bag(4);
        check("bags: by bag id (negative too)", c.str() == "B:0,B:-2,B:4");
        c.endFrame();
        check("bags: frame end with the bag id", c.str() == "B:0,B:-2,B:4,B:0,B:4");
        // A bag signal with "%s" (another DLL) is not coalesced.
        c.sigf(EV_BAG, FMT_S, "0");
        c.sigf(EV_BAG, FMT_S, "0");
        check("bags with a string format: untouched", c.got.size() == 7 && c.s->st[BAGS].skipped == 2);
    }
    {
        // Handlers raising the same event during the flush: they go through.
        Client c;
        c.endFrame();
        c.sig(EV_HEALTH, "raid1");
        c.sig(EV_HEALTH, "raid1");
        int n = flush(
            *c.s, c.now,
            [&](const Key &k) {
                c.got.push_back(std::string("flush:") + k.str);
                c.sig(EV_HEALTH, "raid1"); // raised by a handler
                c.sig(EV_HEALTH, "raid1");
            },
            clsOf);
        check("signals during the flush: pass", n == 1 && c.str() == "H:raid1,flush:raid1,H:raid1,H:raid1");
        c.sig(EV_HEALTH, "raid1");
        check("after the flush: new frame, nothing recorded from inside it", c.got.back() == "H:raid1" &&
                                                                             c.endFrame() == 0);
    }
    {
        // The flush hands out copies: a key's string stays valid while handlers refill the table.
        Client c;
        c.endFrame();
        c.sig(EV_AURA, "party1");
        c.sig(EV_AURA, "party1");
        c.sig(EV_AURA, "party2");
        c.sig(EV_AURA, "party2");
        std::vector<std::string> seen;
        flush(
            *c.s, c.now,
            [&](const Key &k) {
                for (int i = 0; i < 300; i++) {
                    char u[16];
                    snprintf(u, sizeof u, "raid%d", i);
                    c.sig(EV_HEALTH, u);
                }
                seen.push_back(k.str);
            },
            clsOf);
        check("flush keys are copies", seen.size() == 2 && seen[0] == "party1" && seen[1] == "party2");
    }
    {
        // Table full: never drop what could not be sent again.
        Client c;
        c.endFrame();
        for (int i = 0; i < CAP; i++) {
            char u[16];
            snprintf(u, sizeof u, "u%d", i);
            c.sig(EV_HEALTH, u);
        }
        c.sig(EV_HEALTH, "extra");
        c.sig(EV_HEALTH, "extra");
        c.sig(EV_HEALTH, "u5");
        check("table full: new keys pass, known keys still coalesced",
              (int)c.got.size() == CAP + 2 && c.s->st[HEALTH].skipped == 2 && c.s->st[HEALTH].dropped == 1);
        check("table full: frame end sends the dropped one", c.endFrame() == 1 && c.got.back() == "H:u5");
        c.sig(EV_HEALTH, "extra");
        c.sig(EV_HEALTH, "extra");
        check("table empty again after the frame", c.got.back() == "H:extra" && c.endFrame() == 1);
    }
    {
        // No frame end for STALE_MS: the next signal starts a new frame.
        Client c;
        c.endFrame();
        c.sig(EV_HEALTH, "raid1");
        c.sig(EV_HEALTH, "raid1"); // pending
        c.sig(EV_HEALTH, "raid2");
        c.sig(EV_HEALTH, "raid2"); // pending
        c.now += STALE_MS;
        c.sig(EV_HEALTH, "raid1"); // new frame: goes through, its pending copy is superseded
        check("stale frame: next signal passes", c.str() == "H:raid1,H:raid2,H:raid1");
        c.endFrame();
        check("stale frame: only the other pending key is sent", c.str() == "H:raid1,H:raid2,H:raid1,H:raid2");
    }
    {
        Client c; // before the first frame end: frame tick unknown, no stale rule
        c.sig(EV_HEALTH, "raid1");
        c.now += 5000;
        c.sig(EV_HEALTH, "raid1");
        check("before the first frame end: coalesced (one frame)", c.str() == "H:raid1" && c.endFrame() == 1);
    }
    {
        // A key passed in the previous frame and not pending: first signal of the next frame passes.
        Client c;
        c.endFrame();
        c.sig(EV_MANA, "player");
        c.endFrame();
        c.sig(EV_MANA, "player");
        c.sig(EV_MANA, "player");
        check("one per frame: each frame's first passes", c.str() == "M:player,M:player" && c.endFrame() == 1);
    }
    check("formatFits", formatFits(AURA, "%s") && !formatFits(AURA, "%s%s") && formatFits(BAGS, "%d") &&
                            !formatFits(BAGS, "%s") && !formatFits(HEALTH, "") && !formatFits(POWER, nullptr));

    printf(g_failures ? "test_eventcoalesce: %d FAILED\n" : "test_eventcoalesce: all ok\n", g_failures);
    return g_failures ? 1 : 0;
}
