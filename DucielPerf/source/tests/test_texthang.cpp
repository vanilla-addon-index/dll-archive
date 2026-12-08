// Test for the text freeze fixes (src/modules/texthang_core.h).
//   - cursor step patch: byte checks on a fake image and on the real WoW.exe;
//     then the client's own cursor step (0x77BB30-0x77BC7F, which uses only
//     relative jumps and calls nothing) is copied out of WoW.exe and run, as
//     is and patched: the original hangs on "|cffffffff", the patched one
//     stops at the end, and both agree on thousands of random texts that do
//     not reach the end mid-skip.
//   - grammar escape loop: the replacement loop with stand-in rewrites.
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#include "../src/modules/texthang_core.h"

using namespace texthang;

static int g_failures;

static void check(const char *what, bool ok) {
    printf("  %-70s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

// Client image from 0x400000; file offset == VA - 0x400000 for .text.
struct Image {
    std::vector<uint8_t> mem;
    int writes = 0;
    uint8_t *at(uint32_t va) { return &mem[va - 0x400000]; }
};

static void testCursorPatch(Image &img, const char *label) {
    printf(" %s\n", label);
    auto read = [&](uint32_t va, uint8_t *b, uint32_t n) { memcpy(b, img.at(va), n); };
    auto write = [&](uint32_t va, const uint8_t *b, uint32_t n) {
        img.writes++;
        memcpy(img.at(va), b, n);
    };
    check("game's bytes recognised", cursorCheck(read) == ORIGINAL);
    bool to_loop = true;
    for (int i = 0; i < N_JUMPS; i++) to_loop &= target(k_jumps[i].va, k_jumps[i].orig) == 0x77BB60;
    check("game's three jumps go to 0x77BB60 (past the end test)", to_loop);
    std::vector<uint8_t> before = img.mem;
    check("applied, three writes", cursorApply(read, write) && img.writes == N_JUMPS);
    check("recognised as patched", cursorCheck(read) == PATCHED);
    bool to_test = true;
    for (int i = 0; i < N_JUMPS; i++)
        to_test &= img.at(k_jumps[i].va)[0] == k_jumps[i].op &&
                   target(k_jumps[i].va, img.at(k_jumps[i].va)[1]) == ADDR_CURSOR_END_TEST;
    check("all three now go to 0x77BB56 (the end test)", to_test);
    int changed = 0;
    for (size_t i = 0; i < img.mem.size(); i++) changed += img.mem[i] != before[i];
    check("exactly three bytes changed", changed == N_JUMPS);
    int w = img.writes;
    check("second apply refused, nothing written", !cursorApply(read, write) && img.writes == w);
}

// --- Running the client's cursor step -----------------------------------------------------

constexpr uint32_t STEP_LEN = 0x77BC80 - ADDR_CURSOR_STEP;
typedef int(__thiscall *StepFn)(void *editbox, int from, int steps, int atomic);

struct Editbox {
    uint8_t pad[0x330];
    uint32_t *map;
};

enum Cls { C_COLOR = 0, C_RESET = 1, C_LINKOPEN = 4, C_LINKCLOSE = 5, C_CHAR = 6 };

// The class map of a token list: one dword at each token start, 0 elsewhere and at the end.
struct Text {
    std::vector<uint32_t> map;
    std::vector<int> starts;
    void add(int cls, int len) {
        bool link = cls == C_LINKOPEN || in_link;
        starts.push_back((int)map.size());
        map.push_back((uint32_t)len | (uint32_t)cls << 16 | (link ? 0x80000000u : 0));
        for (int i = 1; i < len; i++) map.push_back(0);
        if (cls == C_LINKOPEN) in_link = true;
        if (cls == C_LINKCLOSE) in_link = false;
    }
    void end() { map.push_back(0); }
    bool in_link = false;
};

struct Call {
    StepFn fn;
    Editbox *eb;
    int from, steps, atomic, result;
};
static DWORD WINAPI runCall(void *p) {
    Call *c = (Call *)p;
    c->result = c->fn(c->eb, c->from, c->steps, c->atomic);
    return 0;
}
// false when the call is still running after ms (then killed).
static bool callWithTimeout(Call &c, DWORD ms) {
    HANDLE t = CreateThread(nullptr, 0, runCall, &c, 0, nullptr);
    bool done = WaitForSingleObject(t, ms) == WAIT_OBJECT_0;
    if (!done) TerminateThread(t, 0);
    CloseHandle(t);
    return done;
}

static void testCursorRun(Image &real) {
    printf(" client's cursor step, run\n");
    uint8_t *mem = (uint8_t *)VirtualAlloc(nullptr, 2 * 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    uint8_t *orig = mem, *patched = mem + 4096;
    memcpy(orig, real.at(ADDR_CURSOR_STEP), STEP_LEN);
    memcpy(patched, real.at(ADDR_CURSOR_STEP), STEP_LEN);
    for (int i = 0; i < N_JUMPS; i++) patched[k_jumps[i].va - ADDR_CURSOR_STEP + 1] = newRel(k_jumps[i].va);
    FlushInstructionCache(GetCurrentProcess(), mem, 2 * 4096);
    StepFn fo = (StepFn)(void *)orig, fp = (StepFn)(void *)patched;

    static Editbox eb;
    // SetText("|cffffffff"), cursor at 0, RIGHT.
    Text t;
    t.add(C_COLOR, 10);
    t.end();
    eb.map = t.map.data();
    Call c{fo, &eb, 0, 1, 1, -1};
    check("original: \"|cffffffff\" + RIGHT never returns", !callWithTimeout(c, 300));
    c = Call{fp, &eb, 0, 1, 1, -1};
    check("patched: \"|cffffffff\" + RIGHT stops at the end (10)", callWithTimeout(c, 1000) && c.result == 10);
    c = Call{fp, &eb, 0, 1, 0, -1};
    check("patched: same with a click/drag step (not atomic)", callWithTimeout(c, 1000) && c.result == 10);

    // "ab|Hitem:1|h" (link left open at the end) + RIGHT x3, atomic: the in-link skip reaches the end.
    Text u;
    u.add(C_CHAR, 1);
    u.add(C_CHAR, 1);
    u.add(C_LINKOPEN, 9);
    u.add(C_CHAR, 1);
    u.end();
    eb.map = u.map.data();
    c = Call{fo, &eb, 0, 3, 1, -1};
    check("original: open link at the end + RIGHT x3 never returns", !callWithTimeout(c, 300));
    c = Call{fp, &eb, 0, 3, 1, -1};
    check("patched: open link at the end stops at the end (12)", callWithTimeout(c, 1000) && c.result == 12);

    // Random texts ending with a plain letter (the original never hangs on them): same answers.
    srand(12345);
    int cases = 0, same = 0;
    for (int n = 0; n < 3000; n++) {
        Text r;
        int tokens = 1 + rand() % 12;
        for (int k = 0; k < tokens; k++) {
            switch (rand() % 6) {
            case 0: r.add(C_COLOR, 10); break;
            case 1: r.add(C_RESET, 2); break;
            case 2:
                if (!r.in_link) r.add(C_LINKOPEN, 4 + rand() % 30);
                break;
            case 3:
                if (r.in_link) r.add(C_LINKCLOSE, 2);
                break;
            default: r.add(C_CHAR, 1 + rand() % 3); break;
            }
        }
        if (r.in_link) r.add(C_LINKCLOSE, 2);
        r.add(C_CHAR, 1);
        r.end();
        eb.map = r.map.data();
        for (int from : r.starts)
            for (int steps = -3; steps <= 3; steps++)
                for (int atomic = 0; atomic <= 1; atomic++) {
                    int a = fo(&eb, from, steps, atomic), b = fp(&eb, from, steps, atomic);
                    cases++;
                    same += a == b;
                }
    }
    char what[96];
    snprintf(what, sizeof what, "random texts: patched == original (%d/%d steps)", same, cases);
    check(what, same == cases);
    VirtualFree(mem, 0, MEM_RELEASE);
}

// --- Grammar escapes ------------------------------------------------------------------------

// Stand-ins: one byte per character; SStrToInt as the client reads digits (wrapping);
// the rewrites remove each "|1" / "|2" not followed by a digit, into one static
// buffer of 0xFFF bytes + NUL, as the game's do.
static int nextChar(const char *p, int *len) {
    *len = *p ? 1 : 0;
    return *p ? (unsigned char)*p : -1;
}
static int strToInt(const char *p) {
    uint32_t n = 0;
    while (*p >= '0' && *p <= '9') n = n * 10 + (uint32_t)(*p++ - '0');
    return (int)n;
}
static char g_static[PASS_MAX];
static int g_passes;
static const char *rewrite(const char *in, char digit) {
    g_passes++;
    std::string out;
    for (const char *p = in; *p; p++) {
        if (p[0] == '|' && p[1] == digit && !(p[2] >= '0' && p[2] <= '9')) {
            p++;
            continue;
        }
        out += *p;
    }
    if (out.size() > PASS_MAX - 1) out.resize(PASS_MAX - 1);
    memcpy(g_static, out.c_str(), out.size() + 1);
    return g_static;
}
static const char *korean(const char *p) { return rewrite(p, '1'); }
static const char *french(const char *p) { return rewrite(p, '2'); }

static const char *run(const char *text, Stats *st) {
    g_passes = 0;
    return expand(text, nextChar, strToInt, korean, french, st);
}

// The game's loop (no stop), at most limit passes: the number it ran.
static int gameLoopPasses(const char *text, int limit) {
    const char *cur = text;
    int n = 0;
    for (int kind; n < limit && (kind = firstEscape(cur, nextChar, strToInt)) != 0; n++)
        cur = kind == 1 ? korean(cur) : french(cur);
    return n;
}

static void testGrammar() {
    printf(" grammar escape loop\n");
    Stats st{};
    const char *plain = "Hello world";
    check("no '|': same pointer, no pass", run(plain, &st) == plain && g_passes == 0);
    const char *colour = "|cff00ff00Hello|r";
    check("colour codes only: same pointer, no pass", run(colour, &st) == colour && g_passes == 0);
    const char *pipes = "a||1b";
    check("\"||1\": escaped pipe, no pass", run(pipes, &st) == pipes && g_passes == 0);
    check("\"a|1b\" -> \"ab\" (one pass)", !strcmp(run("a|1b", &st), "ab") && g_passes == 1);
    check("\"|1a|2b|1c\" -> \"abc\"", !strcmp(run("|1a|2b|1c", &st), "abc"));
    check("no stop counted so far", st.stopped == 0);

    check("game's loop on \"|01\" runs forever (1000 passes and counting)", gameLoopPasses("|01", 1000) == 1000);
    check("game's loop on \"x|02\" runs forever", gameLoopPasses("x|02", 1000) == 1000);
    check("\"|01\" -> \"|01\" after one pass, stop counted",
          !strcmp(run("|01", &st), "|01") && g_passes == 1 && st.stopped == 1);
    check("\"x|02\" -> \"x|02\", stop counted", !strcmp(run("x|02", &st), "x|02") && st.stopped == 2);
    check("\"|4294967297\" (wraps to 1) stops", !strcmp(run("|4294967297", &st), "|4294967297"));
    check("\"|01 |1x\" -> \"|01 x\" (the |1 is still rewritten)", !strcmp(run("|01 |1x", &st), "|01 x"));

    // Input already in the rewrites' static buffer (the game passes each result back in).
    strcpy(g_static, "|1a|01");
    check("input in the static buffer: \"|1a|01\" -> \"a|01\"", !strcmp(run(g_static, &st), "a|01"));

    // Longer than a rewrite can return: first pass shortens it, then it stops.
    std::string big(0x1800, 'x');
    big = "|01" + big;
    const char *r = run(big.c_str(), &st);
    check("text over 0xFFF bytes with \"|01\": ends, cut to 0xFFF", strlen(r) == PASS_MAX - 1 && g_passes == 2);

    // A rewrite that keeps changing the text forever is cut at MAX_PASSES.
    static int flip;
    auto flipper = [](const char *) -> const char * { return (flip ^= 1) ? "|1a" : "|1b"; };
    g_passes = 0;
    uint32_t s0 = st.stopped;
    const char *f = expand("|1a", nextChar, strToInt, flipper, french, &st);
    check("a rewrite that never settles is cut at MAX_PASSES", f && st.stopped == s0 + 1);
}

int main() {
    printf("test_texthang\n");
    check("new rel8 values: D0, CB, BE",
          newRel(0x77BB84) == 0xD0 && newRel(0x77BB89) == 0xCB && newRel(0x77BB96) == 0xBE);

    // --- Fake image: the expected bytes at each site, 0xCC elsewhere.
    Image fake;
    fake.mem.assign(0x400000, 0xCC);
    memcpy(fake.at(ADDR_CURSOR_END_TEST), k_end_test, sizeof k_end_test);
    for (int i = 0; i < N_JUMPS; i++) {
        fake.at(k_jumps[i].va)[0] = k_jumps[i].op;
        fake.at(k_jumps[i].va)[1] = k_jumps[i].orig;
    }
    Image fake2 = fake, fake3 = fake;
    testCursorPatch(fake, "fake image");

    printf(" refusals\n");
    fake2.at(0x77BB96)[1] = 0x00;
    auto read2 = [&](uint32_t va, uint8_t *b, uint32_t n) { memcpy(b, fake2.at(va), n); };
    auto write2 = [&](uint32_t, const uint8_t *, uint32_t) { fake2.writes++; };
    int bad = -2;
    check("one jump differs: refused, nothing written, that jump named",
          !cursorApply(read2, write2, &bad) && fake2.writes == 0 && bad == 2);
    fake3.at(0x77BB59)[0] = 0xE9;
    auto read3 = [&](uint32_t va, uint8_t *b, uint32_t n) { memcpy(b, fake3.at(va), n); };
    auto write3 = [&](uint32_t, const uint8_t *, uint32_t) { fake3.writes++; };
    bad = -2;
    check("end test differs: refused, nothing written",
          !cursorApply(read3, write3, &bad) && fake3.writes == 0 && bad == -1);

    testGrammar();

    // --- Real client.
    const char *path = getenv("WOW_EXE") ? getenv("WOW_EXE") : "D:/OctoWoW/WoW.exe";
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("  (%s not found: real-client checks skipped)\n", path);
    } else {
        Image real;
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        real.mem.resize(n > 0x900000 ? n : 0x900000);
        fread(real.mem.data(), 1, n, f);
        fclose(f);
        printf(" %s\n", path);
        check("grammar function prologue as expected",
              !memcmp(real.at(ADDR_GRAMMAR), k_grammar_prologue, sizeof k_grammar_prologue));
        uint32_t rel;
        memcpy(&rel, real.at(0x771700), 4);
        check("grammar scan calls 0x41AAB0", 0x771704 + rel == ADDR_NEXT_CHAR);
        memcpy(&rel, real.at(0x77172B), 4);
        check("grammar scan calls 0x64AC60", 0x77172F + rel == ADDR_STR_TO_INT);
        memcpy(&rel, real.at(0x77174F), 4);
        check("|2 rewrite is 0x7719A0", 0x771753 + rel == ADDR_PASS_FRENCH);
        memcpy(&rel, real.at(0x77175A), 4);
        check("|1 rewrite is 0x771770", 0x77175E + rel == ADDR_PASS_KOREAN);
        bool no_call = true;
        for (uint32_t va = ADDR_CURSOR_STEP; va < ADDR_CURSOR_STEP + STEP_LEN; va++)
            no_call &= *real.at(va) != 0xE8; // no call opcode byte at all
        check("cursor step has no call byte (safe to run copied)", no_call);
        Image copy = real;
        testCursorPatch(copy, "real image, patch");
        testCursorRun(real);
    }

    printf(g_failures ? "test_texthang: %d FAILED\n" : "test_texthang: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
