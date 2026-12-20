// Test for the per-frame counters and the freeze watchdog
// (src/modules/framestats.cpp, watchdog.cpp), outside the game.
// Built as 32-bit with stubbed core services: a fake "main thread" renders
// short frames, then one long frame spinning in a known function; the
// watchdog must report it to <exe dir>\Logs\ducielperf_freezes.log with that
// function on top and the frame's counters.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

#include "../src/core/core.h"
#include "../src/core/timing.h"
#include "../src/modules/allocstats.h"
#include "../src/modules/floattext.h"
#include "../src/modules/framestats.h"
#include "../src/modules/floattext_core.h"
#include "../src/modules/sitetimer.h"

// --- Stubs for the core ---------------------------------------------------------------
void log_write(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    printf("  [log] ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}
bool hook_create(uintptr_t, void *, void **, const char *) { return true; }
int config_int(const char *, int def) { return def; }
bool hook_set_enabled(uintptr_t, void *, void **, bool, const char *) { return true; }
void hooks_batch_begin() {}
bool hooks_batch_end() { return true; }

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-60s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static volatile uint32_t g_sink;

__attribute__((noinline)) static void spinFor(double ms_) {
    LARGE_INTEGER f, t0, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    do {
        for (int i = 0; i < 1000; i++) g_sink += i;
        QueryPerformanceCounter(&t);
    } while ((t.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart < ms_);
}

__attribute__((noinline)) static void fakeFileRead(double ms_) {
    int64_t t = fstats::begin();
    spinFor(ms_);
    fstats::end(fstats::FILE_READ, t, 65536);
}

// Fake Lua state for the collector: L+0x10 -> global_State (+0x24 threshold,
// +0x28 totalbytes), L+0x60 = GC enabled flag.
alignas(16) static uint8_t gcmem[256];
static uint32_t gcL() { return (uint32_t)(uintptr_t)gcmem; }
static void __fastcall fakeCollect(uint32_t L) {
    spinFor(700);
    *(uint32_t *)(gcmem + 0x80 + 0x28) = 3 << 20; // 5 MB -> 3 MB
}

// Fast fake collection for the GC deferral checks: counts calls, frees half.
static int g_fast_collects;
static void __fastcall fakeCollectFast(uint32_t L) {
    g_fast_collects++;
    uint32_t *mem = (uint32_t *)(gcmem + 0x80 + 0x28);
    *mem /= 2;
    *(uint32_t *)(gcmem + 0x80 + 0x24) = *mem * 2; // like Lua: threshold = 2 x live
}
// Fake copies of the two client calls redirected by the call-site hooks (0.9.7).
static uint8_t g_site_upd[8] = {0xE8, 0x2D, 0x00, 0x00, 0x00, 0xCC, 0xCC, 0xCC}; // 0x482E6E call 0x482EA0
static uint8_t g_site_pl[8] = {0xE8, 0xE0, 0xDC, 0x02, 0x00, 0xCC, 0xCC, 0xCC};  // 0x48377B call 0x4B1460
static uint8_t g_site_per[8] = {0xE8, 0x64, 0xB9, 0xFE, 0xFF, 0xCC, 0xCC, 0xCC};   // 0x626F47 call 0x6128B0
static uint8_t g_site_add[8] = {0xE8, 0x5E, 0xFB, 0xFF, 0xFF, 0xCC, 0xCC, 0xCC};   // 0x6C788D call 0x6C73F0
static uint8_t g_site_scale[8] = {0xE8, 0xB4, 0x03, 0x00, 0x00, 0xCC, 0xCC, 0xCC}; // 0x6C7CF7 call 0x6C80B0
static uint8_t g_site_place[8] = {0xE8, 0x9D, 0x01, 0x00, 0x00, 0xCC, 0xCC, 0xCC}; // 0x50957E call 0x509720
// 0.9.16 world render sites (site timer thunks): two real ones and one with unexpected bytes.
static uint8_t g_site_scene[8] = {0xE8, 0xE6, 0x05, 0x00, 0x00, 0xCC, 0xCC, 0xCC};   // 0x482E75 call 0x483460
static uint8_t g_site_animate[8] = {0xE8, 0xF1, 0x3F, 0x28, 0x00, 0xCC, 0xCC, 0xCC}; // 0x48368A call 0x707680
static uint8_t g_site_draw0[8] = {0x90, 0x90, 0x90, 0x90, 0x90, 0xCC, 0xCC, 0xCC};   // 0x4836A6: not a call here
static uint8_t *fakeSite(uintptr_t site) {
    switch (site) {
    case 0x482E75: return g_site_scene;
    case 0x48368A: return g_site_animate;
    case 0x4836A6: return g_site_draw0;
    case 0x482E6E: return g_site_upd;
    case 0x48377B: return g_site_pl;
    case 0x626F47: return g_site_per;
    case 0x6C788D: return g_site_add;
    case 0x6C7CF7: return g_site_scale;
    case 0x50957E: return g_site_place;
    }
    return nullptr;
}
static uintptr_t siteTarget(const uint8_t *p, uintptr_t site) {
    int32_t rel;
    memcpy(&rel, p + 1, 4);
    return site + 5 + rel;
}
namespace fstats {
extern uint8_t *(*g_test_site_code)(uintptr_t);
extern int32_t g_test_ft_row[7];
}
namespace fstats {
extern volatile bool g_test_in_combat, g_test_in_world;
extern volatile uint32_t g_test_grace_ms, g_test_load_timeout_ms;
extern volatile uint32_t g_test_game_L; // the client's lua_State* (0x00CEEF74)
extern gc::CollectFn g_test_collect;    // the client's luaC_collectgarbage (gcload's final collection)
const Frame &testLastFrame();
bool testWrReturn(uintptr_t site, uint32_t models);
void testMergeBegin(int threshold);
void testMergeHit(uint32_t c, uint32_t amount);
void testMergeHeal(uint32_t c, uint32_t amount, uint32_t colour, uint32_t type);
void testMergeEnd();
} // namespace fstats
// The watchdog notes its reports in the session info log (0.9.26): not part of this test.
namespace infolog {
void event(const char *, ...) {}
void openDirect() {}
static char g_direct_text[1024];
static volatile int g_direct_lines;
void direct(const char *text) {
    uint32_t i = 0;
    for (; text[i] && i < sizeof g_direct_text - 1; i++) g_direct_text[i] = text[i];
    g_direct_text[i] = 0;
    g_direct_lines = g_direct_lines + 1;
}
const char *characterName() { return "Testchar"; }
} // namespace infolog
namespace fstats {
} // namespace fstats
using fstats::g_test_in_combat;
using fstats::g_test_grace_ms;
using fstats::g_test_in_world;
using fstats::g_test_load_timeout_ms;
using fstats::g_test_game_L;
static uint32_t &gcThreshold() { return *(uint32_t *)(gcmem + 0x80 + 0x24); }
static uint32_t &gcMemory() { return *(uint32_t *)(gcmem + 0x80 + 0x28); }

// A frame whose work runs inside the UI update counter (as OnUpdate scripts do).
static void uiFrame(double work_ms) {
    int64_t t = fstats::begin();
    fakeFileRead(work_ms);
    fstats::end(fstats::UI_UPDATE, t);
    fstats::onFrameEnd();
}

static void frame(double work_ms) {
    fakeFileRead(work_ms);
    fstats::onFrameEnd();
}

// Wait in short frames, so the wait itself is not a long frame.
static void idle(int ms_) {
    for (int i = 0; i < ms_ / 10; i++) {
        Sleep(10);
        fstats::onFrameEnd();
    }
}

// --- Fake client Lua state (built with DP_TEST: the watchdog reads lua_State* from here) --
uint32_t g_test_lua_state_ptr;
// Layout as in alloctrack_core.h; a Lua function (pfQuest, line 42) that called
// a C function (spinFor).
alignas(16) static uint8_t mem[8192];
static uint32_t at(int off) { return (uint32_t)(uintptr_t)(mem + off); }
static void put32(uint32_t a, uint32_t v) { *(uint32_t *)(uintptr_t)a = v; }

static bool fakeLuaState(void *cfunc) {
    const char *src = "@Interface\\AddOns\\pfQuest\\database.lua";
    uint32_t ts = at(0);
    put32(ts + 0x0C, (uint32_t)strlen(src));
    memcpy(mem + 0x10, src, strlen(src) + 1);
    uint32_t code = at(256), lineinfo = at(512);
    for (int i = 0; i < 8; i++) put32(lineinfo + i * 4, 40 + i);
    uint32_t proto = at(1024);
    put32(proto + 0x0C, code);
    put32(proto + 0x14, lineinfo);
    put32(proto + 0x20, ts);
    put32(proto + 0x3C, 40);
    uint32_t lcl = at(1200), ccl = at(1300);
    mem[1200 + 6] = 0;
    put32(lcl + 0x0C, proto);
    mem[1300 + 6] = 1;
    put32(ccl + 0x0C, (uint32_t)(uintptr_t)cfunc);
    uint32_t stack = at(4096);
    put32(stack + 0 * 16, 6);
    put32(stack + 0 * 16 + 8, lcl);
    put32(stack + 4 * 16, 6);
    put32(stack + 4 * 16 + 8, ccl);
    uint32_t ci = at(2048);
    put32(ci + 1 * 0x18, stack + 1 * 16);
    // Running function (CI_HASFRAME): savedpc is stale (first instruction),
    // the VM's pc variable (pointed to by +0x10) is at instruction 2 -> line 42.
    uint32_t pcvar = at(3500);
    put32(pcvar, code + 3 * 4);
    put32(ci + 1 * 0x18 + 0x08, 2);
    put32(ci + 1 * 0x18 + 0x0C, code);
    put32(ci + 1 * 0x18 + 0x10, pcvar);
    put32(ci + 2 * 0x18, stack + 5 * 16);
    uint32_t L = at(3000);
    put32(L + 0x14, ci + 2 * 0x18);
    put32(L + 0x28, ci);
    put32(L + 0x24, ci + 3 * 0x18);
    put32(L + 0x1C, stack);
    put32(L + 0x18, stack + 60 * 16);
    g_test_lua_state_ptr = L;
    return true;
}

// Worker threads for the "other threads" part of the report.
static volatile int g_worker_run;
static DWORD WINAPI busyWorker(void *) {
    while (g_worker_run) spinFor(5);
    return 0;
}
static DWORD WINAPI idleWorker(void *ev) {
    WaitForSingleObject((HANDLE)ev, INFINITE);
    return 0;
}

int main() {
    char log_path[MAX_PATH];
    GetModuleFileNameA(nullptr, log_path, MAX_PATH);
    strcpy(strrchr(log_path, '\\') + 1, "Logs");
    CreateDirectoryA(log_path, nullptr);
    strcat(log_path, "\\ducielperf_freezes.log");
    DeleteFileA(log_path);

    printf("Setup:\n");
    check("fake Lua state", fakeLuaState((void *)&spinFor));
    fstats::g_test_site_code = &fakeSite;
    fstats::install();
    fstats::applyConfig(true, true, 300);
    fstats::onFrameEnd(); // first call: captures the main thread
    fstats::onFrameEnd(); // second: UI and world hooks
    check("worldUpdate: call 0x482E6E redirected, still a call rel32",
          g_site_upd[0] == 0xE8 && siteTarget(g_site_upd, 0x482E6E) != 0x482EA0 && g_site_upd[5] == 0xCC);
    check("chatBubbles: call 0x48377B redirected, still a call rel32",
          g_site_pl[0] == 0xE8 && siteTarget(g_site_pl, 0x48377B) != 0x4B1460 && g_site_pl[5] == 0xCC);

    check("wrScene: call 0x482E75 redirected to a site timer thunk",
          g_site_scene[0] == 0xE8 && siteTarget(g_site_scene, 0x482E75) == sitetimer::thunk(0) && g_site_scene[5] == 0xCC);
    check("wrM2_Animate: call 0x48368A redirected, thunk calls 0x707680",
          g_site_animate[0] == 0xE8 && siteTarget(g_site_animate, 0x48368A) != 0x707680 &&
              sitetimer::target(16) == 0x707680);
    check("wrM2_Draw0: unexpected bytes left alone", g_site_draw0[0] == 0x90 && g_site_draw0[4] == 0x90);
    fstats::setCountingOn(false);
    check("counting off: 0x482E75 and 0x48368A restored",
          siteTarget(g_site_scene, 0x482E75) == 0x483460 && siteTarget(g_site_animate, 0x48368A) == 0x707680);
    fstats::setCountingOn(true);
    fstats::onFrameEnd(); // the deferred hooks wait for a frame end
    check("counting on again: redirected again", siteTarget(g_site_scene, 0x482E75) == sitetimer::thunk(0));

    printf("Counter names:\n");
    static const char *const old_names[] = {"fileRead",    "decompress", "fileFind", "modelOpen", "modelProcess",
                                            "textureLoad", "textureDone", "packet",  "gc"};
    bool same = true;
    for (int i = 0; i < 9; i++) same &= strcmp(fstats::k_counter_names[i], old_names[i]) == 0;
    check("existing counter names unchanged, same order", same);
    static const char *const ui_names[] = {"uiUpdate", "uiOnUpdate",    "uiLayout", "uiResize",
                                           "uiLayoutQueue", "uiRender", "uiBatch"};
    bool ui = fstats::COUNTER_COUNT == 195;
    for (int i = 0; i < 7 && ui; i++) ui &= strcmp(fstats::k_counter_names[9 + i], ui_names[i]) == 0;
    check("UI counters uiUpdate .. uiBatch after gc", ui);
    check("0.9.44 counter diskCheck after gpuFrame", strcmp(fstats::k_counter_names[fstats::DISK_CHECK], "diskCheck") == 0 &&
                                                     strcmp(fstats::k_counter_names[fstats::DISK_CHECK - 1], "gpuFrame") == 0 &&
                                                     strcmp(fstats::k_counter_names[fstats::DISK_CHECK - 2], "rosterCoalesced") == 0);
    check("0.9.64 counters wuModels, groundFit, modelCreate after diskCheck",
          fstats::MODEL_CREATE == fstats::COUNTER_COUNT - 107 && fstats::DISK_CHECK == fstats::COUNTER_COUNT - 110 &&
              strcmp(fstats::k_counter_names[fstats::WU_MODELS], "wuModels") == 0 &&
              strcmp(fstats::k_counter_names[fstats::GROUND_FIT], "groundFit") == 0 &&
              strcmp(fstats::k_counter_names[fstats::MODEL_CREATE], "modelCreate") == 0);
    check("0.9.65 counter uiQuads after modelCreate", fstats::UI_QUADS == fstats::MODEL_CREATE + 1 &&
                                                       strcmp(fstats::k_counter_names[fstats::UI_QUADS], "uiQuads") == 0);
    check("0.9.65 uiUpdate parts and uiClassUpdate appended last",
          fstats::UI_UPD_LAYOUT1 == fstats::UI_QUADS + 1 && fstats::UI_CLASS == fstats::WF_4B1060 - 1 &&
              fstats::WF_4AA090 == fstats::M2_BONES - 1 &&
              strcmp(fstats::k_counter_names[fstats::UI_UPD_LAYOUT1], "uiUpdLayout1") == 0 &&
              strcmp(fstats::k_counter_names[fstats::UI_UPD_TAIL], "uiUpdTail") == 0 &&
              strcmp(fstats::k_counter_names[fstats::UI_UPD_FINAL], "uiUpdFinal") == 0 &&
              strcmp(fstats::k_counter_names[fstats::UI_UPD_LOOP], "uiUpdLoop") == 0 &&
              strcmp(fstats::k_counter_names[fstats::UI_CLASS], "uiClassUpdate") == 0);
    check("0.9.66 M2 split counters m2Bones .. m2JobWait appended last",
          fstats::M2_BONES == fstats::WF_4AA090 + 1 && fstats::M2_JOBWAIT == fstats::MD_PREP - 1 &&
              strcmp(fstats::k_counter_names[fstats::M2_BONES], "m2Bones") == 0 &&
              strcmp(fstats::k_counter_names[fstats::M2_SKIP], "m2Skip") == 0 &&
              strcmp(fstats::k_counter_names[fstats::M2_EFFECTS], "m2Effects") == 0 &&
              strcmp(fstats::k_counter_names[fstats::M2_JOBWAIT], "m2JobWait") == 0);
    static const char *const world_names[] = {"worldRender", "worldUpdate", "chatBubbles", "uiDraw", "present"};
    bool world = fstats::COUNTER_COUNT == 195;
    for (int i = 0; i < 5 && world; i++) world &= strcmp(fstats::k_counter_names[16 + i], world_names[i]) == 0;
    check("0.9.6 counters worldRender .. present after uiBatch", world);
    check("enum order matches the names",
          fstats::WORLD_RENDER == 16 && fstats::WORLD_UPDATE == 17 && fstats::CHAT_BUBBLES == 18 &&
              fstats::UI_DRAW == 19 && fstats::PRESENT == 20);
    static const char *const ft_names[] = {"ftPass", "ftUpdate", "ftRender", "ftSpawn", "ftRebuild", "ftLive"};
    bool ft = fstats::COUNTER_COUNT == 195 && fstats::FT_PASS == 21 && fstats::FT_LIVE == 26;
    for (int i = 0; i < 6 && ft; i++) ft &= strcmp(fstats::k_counter_names[21 + i], ft_names[i]) == 0;
    check("0.9.11 counters ftPass .. ftLive after present", ft);
    static const char *const ft2_names[] = {"ftScale", "ftAlpha", "ftProject", "ftMove", "ftLookup", "ftCapped"};
    bool ft2 = fstats::FT_SCALE == 27 && fstats::FT_CAPPED == 32;
    for (int i = 0; i < 6 && ft2; i++) ft2 &= strcmp(fstats::k_counter_names[27 + i], ft2_names[i]) == 0;
    check("0.9.12 counters ftScale .. ftCapped after ftLive", ft2);
    check("0.9.13 counters ftPlace, ftPlaceCheck, ftMerged after ftCapped",
          fstats::FT_PLACE == 33 && fstats::FT_MERGED == 35 && strcmp(fstats::k_counter_names[33], "ftPlace") == 0 &&
              strcmp(fstats::k_counter_names[34], "ftPlaceCheck") == 0 && strcmp(fstats::k_counter_names[35], "ftMerged") == 0);
    static const char *const wr_names[] = {"wrScene",     "wrCull",     "wrSky",          "wrTerrain",  "wrWmo",
                                           "wrLiquid",    "wrDoodads",  "wrWorld2",       "wrM2Animate", "wrModels",
                                           "wrWeather",   "wrParticulates", "wrEffects",  "wrTexCache", "wrDayNight",
                                           "wrScreenFx",  "wrOther"};
    bool wr = fstats::WR_SCENE == 36 && fstats::WR_OTHER == 52;
    for (int i = 0; i < 17 && wr; i++) wr &= fstats::k_counter_names[36 + i] && strcmp(fstats::k_counter_names[36 + i], wr_names[i]) == 0;
    check("0.9.16 counters wrScene .. wrOther after ftMerged", wr);
    static const char *const wr2_names[] = {"wrM2Lights", "wrNameplates", "wrWorldPrep",  "wrTexWait", "wuCamera",
                                            "wuUnits",    "wuWorld",      "wuModelLists", "wuMap",     "wuOther"};
    bool wr2 = fstats::WR_M2_LIGHTS == 53 && fstats::WU_OTHER == 62;
    for (int i = 0; i < 10 && wr2; i++) wr2 &= strcmp(fstats::k_counter_names[53 + i], wr2_names[i]) == 0;
    check("0.9.18 counters wrM2Lights .. wuOther after wrOther", wr2);
    static const char *const wm_names[] = {"wmCamera", "wmLight", "wmUpdate", "wmAreas", "wmAreaWait",
                                           "wmChunkCreate", "wmWmoGroups", "wmWmoLoad", "wmPass1", "wmPass2",
                                           "wmPass3", "wmPass4", "wmTail", "wrDoodadsWmo"};
    bool wm = fstats::WM_CAMERA == 63 && fstats::WR_DOODADS_WMO == 76 && fstats::COUNTER_COUNT == 195;
    for (int i = 0; i < 14 && wm; i++) wm &= strcmp(fstats::k_counter_names[63 + i], wm_names[i]) == 0;
    check("0.9.19 counters wmCamera .. wrDoodadsWmo after wuOther", wm);
    static const char *const wm2_names[] = {"wmChunks", "wmChunkSort", "wmChunkWmo", "wmChunkLiquid", "wmTailParticles",
                                            "wrDoodadShadow"};
    bool wm2 = fstats::WM_CHUNKS == 77 && fstats::WR_DOODAD_SHADOW == 82;
    for (int i = 0; i < 6 && wm2; i++) wm2 &= strcmp(fstats::k_counter_names[77 + i], wm2_names[i]) == 0;
    check("0.9.20 counters wmChunks .. wrDoodadShadow after wrDoodadsWmo", wm2);
    check("P26 counters capiWalk .. capiGroups after mwDraw, before eventCoalesced",
          fstats::CAPI_WALK == fstats::MW_DRAW + 1 && fstats::CAPI_GROUPS == fstats::COUNTER_COUNT - 4 &&
              strcmp(fstats::k_counter_names[fstats::CAPI_WALK], "capiWalk") == 0 &&
              strcmp(fstats::k_counter_names[fstats::CAPI_HITS], "capiHits") == 0 &&
              strcmp(fstats::k_counter_names[fstats::CAPI_MAP], "capiMap") == 0 &&
              strcmp(fstats::k_counter_names[fstats::CAPI_GROUPS], "capiGroups") == 0);
    check("0.9.22 counter rosterCoalesced last",
          fstats::ROSTER_COALESCED == 83 && strcmp(fstats::k_counter_names[83], "rosterCoalesced") == 0);
    check("0.9.66 M2 draw counters mdPrep .. mdGrouped appended last",
          fstats::MD_PREP == fstats::M2_JOBWAIT + 1 && fstats::MD_GROUPED == fstats::MD_CUSTOM5 - 1 && fstats::MP_DRAW == fstats::AP_ITEM - 1 && fstats::AP_G_703E50 == fstats::MW_QUERY - 1 && fstats::MW_DRAW == fstats::CAPI_WALK - 1 &&
              strcmp(fstats::k_counter_names[fstats::MD_PREP], "mdPrep") == 0 &&
              strcmp(fstats::k_counter_names[fstats::MD_GX_592C10], "mdGx592C10") == 0 &&
              strcmp(fstats::k_counter_names[fstats::D3D_DRAW], "d3dDraw") == 0 &&
              strcmp(fstats::k_counter_names[fstats::D3D_FRAME_DRAWS], "d3dFrameDraws") == 0 &&
              strcmp(fstats::k_counter_names[fstats::MD_GROUPED], "mdGrouped") == 0);
    check("P23 ground effect counters mwQuery .. mwDraw after apG703E50, before the P26 counters",
          fstats::MW_DRAW == fstats::CAPI_WALK - 1 && fstats::MW_QUERY == fstats::MW_DRAW - 5 &&
              strcmp(fstats::k_counter_names[fstats::MW_QUERY], "mwQuery") == 0 &&
              strcmp(fstats::k_counter_names[fstats::MW_DRAW], "mwDraw") == 0);
    check("0.9.69 counter eventCoalesced after the P26 counters",
          fstats::EVENT_COALESCED == fstats::COUNTER_COUNT - 3 &&
              strcmp(fstats::k_counter_names[fstats::EVENT_COALESCED], "eventCoalesced") == 0);
    check("1.2 counters npPtrCheck, npPtrFast appended last",
          fstats::NP_PTR_FAST == fstats::COUNTER_COUNT - 1 && fstats::NP_PTR_CHECK == fstats::COUNTER_COUNT - 2 &&
              strcmp(fstats::k_counter_names[fstats::NP_PTR_CHECK], "npPtrCheck") == 0 &&
              strcmp(fstats::k_counter_names[fstats::NP_PTR_FAST], "npPtrFast") == 0);
    size_t longest = 0;
    for (int i = 0; i < fstats::COUNTER_COUNT; i++)
        if (strlen(fstats::k_counter_names[i]) > longest) longest = strlen(fstats::k_counter_names[i]);
    check("\"<name>Bytes\" keys fit their 24-byte buffers", longest + 5 < 24);

    printf("Derived uiDraw, present after the frame boundary:\n");
    {
        fstats::onFrameEnd();
        // UI render 30 ms, of which the world 20 ms.
        int64_t r = fstats::begin();
        int64_t w = fstats::begin();
        spinFor(20);
        fstats::end(fstats::WORLD_RENDER, w);
        spinFor(10);
        fstats::end(fstats::UI_RENDER, r);
        // GxScenePresent: EndScene (frame boundary) inside, then 15 ms of Present.
        int64_t before = fstats::g_frame_start;
        fstats::onFrameEnd();
        spinFor(15);
        fstats::framePresented(before);
        const fstats::Frame &f1 = fstats::testLastFrame();
        double fms = (double)f1.c[fstats::UI_DRAW].ticks * 1000.0 / fstats::g_qpc_freq;
        check("uiDraw = uiRender - worldRender (~10 ms)", fms > 8.5 && fms < 13 && f1.c[fstats::UI_DRAW].calls == 1);
        check("present not counted in the frame that ended", f1.c[fstats::PRESENT].calls == 0);
        fstats::onFrameEnd();
        const fstats::Frame &f2 = fstats::testLastFrame();
        double pms = (double)f2.c[fstats::PRESENT].ticks * 1000.0 / fstats::g_qpc_freq;
        check("present counted in the next frame (~15 ms)", f2.c[fstats::PRESENT].calls == 1 && pms > 14 && pms < 20);
        check("no UI render: uiDraw 0", f2.c[fstats::UI_DRAW].ticks == 0 && f2.c[fstats::UI_DRAW].calls == 0);
        // A swap without EndScene (device lost): nothing counted.
        before = fstats::g_frame_start;
        fstats::framePresented(before);
        fstats::onFrameEnd();
        check("swap without a frame boundary: not counted", fstats::testLastFrame().c[fstats::PRESENT].calls == 0);
        // World frame bigger than the UI render (timer jitter): uiDraw clamps at 0.
        int64_t r2 = fstats::begin();
        fstats::end(fstats::UI_RENDER, r2);
        int64_t w2 = fstats::begin();
        spinFor(2);
        fstats::end(fstats::WORLD_RENDER, w2);
        fstats::onFrameEnd();
        check("uiDraw never negative", fstats::testLastFrame().c[fstats::UI_DRAW].ticks == 0);
        // 0.9.16: wrOther = wrScene - the parts (scene 20 ms, models 8, terrain 5).
        int64_t sc = fstats::begin();
        int64_t m = fstats::begin();
        spinFor(8);
        fstats::end(fstats::WR_MODELS, m);
        int64_t te = fstats::begin();
        spinFor(5);
        fstats::end(fstats::WR_TERRAIN, te);
        spinFor(7);
        fstats::end(fstats::WR_SCENE, sc);
        fstats::onFrameEnd();
        const fstats::Frame &f3 = fstats::testLastFrame();
        double oms = (double)f3.c[fstats::WR_OTHER].ticks * 1000.0 / fstats::g_qpc_freq;
        check("wrOther = wrScene - parts (~7 ms)", oms > 6 && oms < 9.5 && f3.c[fstats::WR_OTHER].calls == 1);
        fstats::onFrameEnd();
        check("no scene: wrOther 0", fstats::testLastFrame().c[fstats::WR_OTHER].ticks == 0 &&
                                         fstats::testLastFrame().c[fstats::WR_OTHER].calls == 0);
        // 0.9.18: the new scene parts and chatBubbles are taken out of wrOther too.
        int64_t sc2 = fstats::begin();
        int64_t pr = fstats::begin();
        spinFor(4);
        fstats::end(fstats::WR_WORLD_PREP, pr);
        int64_t cb = fstats::begin();
        spinFor(3);
        fstats::end(fstats::CHAT_BUBBLES, cb);
        spinFor(5);
        fstats::end(fstats::WR_SCENE, sc2);
        fstats::onFrameEnd();
        oms = (double)fstats::testLastFrame().c[fstats::WR_OTHER].ticks * 1000.0 / fstats::g_qpc_freq;
        check("wrOther without wrWorldPrep and chatBubbles (~5 ms)", oms > 4 && oms < 7.5);
        // wuOther = worldUpdate - its parts, only when a part was timed.
        int64_t u = fstats::begin();
        int64_t un = fstats::begin();
        spinFor(6);
        fstats::end(fstats::WU_UNITS, un);
        spinFor(3);
        fstats::end(fstats::WORLD_UPDATE, u);
        fstats::onFrameEnd();
        oms = (double)fstats::testLastFrame().c[fstats::WU_OTHER].ticks * 1000.0 / fstats::g_qpc_freq;
        check("wuOther = worldUpdate - wuUnits (~3 ms)",
              oms > 2 && oms < 5.5 && fstats::testLastFrame().c[fstats::WU_OTHER].calls == 1);
        int64_t u2 = fstats::begin();
        spinFor(2);
        fstats::end(fstats::WORLD_UPDATE, u2);
        fstats::onFrameEnd();
        check("no worldUpdate part timed: wuOther 0", fstats::testLastFrame().c[fstats::WU_OTHER].ticks == 0 &&
                                                         fstats::testLastFrame().c[fstats::WU_OTHER].calls == 0);
        // 0.9.18: the model count is read when advance time (0x483679) returns, not
        // after animate (0x48368A), which empties the list.
        check("advance time site known", fstats::testWrReturn(0x483679, 300));
        check("animate site known", fstats::testWrReturn(0x48368A, 0));
        fstats::onFrameEnd();
        const fstats::Slot &an = fstats::testLastFrame().c[fstats::WR_M2_ANIMATE];
        check("model count from advance time (300); animate's emptied list not used", an.bytes == 300 && an.calls == 2);
        // 0.9.19: doodad counts sampled when map objects (0x6812B6) return; the WMO
        // doodad call (0x6812C5) counts in wrDoodads and in wrDoodadsWmo; the nested
        // wm parts stay out of wuOther's parts.
        check("map objects site known", fstats::testWrReturn(0x6812B6, 40));
        check("WMO doodads site known", fstats::testWrReturn(0x6812C5, 0));
        check("wmAreas site known", fstats::testWrReturn(0x6983C2, 0));
        fstats::onFrameEnd();
        const fstats::Frame &dd = fstats::testLastFrame();
        check("doodad counts: ADT 41, WMO 42",
              dd.c[fstats::WR_DOODADS].bytes == 41 && dd.c[fstats::WR_DOODADS_WMO].bytes == 42);
        check("WMO doodad call in wrDoodads and wrDoodadsWmo",
              dd.c[fstats::WR_DOODADS].calls == 1 && dd.c[fstats::WR_DOODADS_WMO].calls == 1 &&
                  dd.c[fstats::WR_DOODADS_WMO].ticks == 1000 && dd.c[fstats::WR_WMO].calls == 1);
        check("nested wmAreas not in wuOther's parts",
              dd.c[fstats::WM_AREAS].calls == 1 && dd.c[fstats::WU_OTHER].calls == 0);
        // 0.9.20: the particle part of wmTail counts in both; the new sites are known.
        check("wmTail particles site known", fstats::testWrReturn(0x66FEFB, 0));
        check("wmTail B site known", fstats::testWrReturn(0x66FF06, 0));
        check("per-chunk site known", fstats::testWrReturn(0x6C1FDF, 0));
        check("doodad shadow site known", fstats::testWrReturn(0x683EC3, 0));
        fstats::onFrameEnd();
        const fstats::Frame &tp = fstats::testLastFrame();
        check("wmTail 2 calls, wmTailParticles 1 of them",
              tp.c[fstats::WM_TAIL].calls == 2 && tp.c[fstats::WM_TAIL_PARTICLES].calls == 1 &&
                  tp.c[fstats::WM_TAIL_PARTICLES].ticks == 1000);
        check("wmChunks and wrDoodadShadow counted",
              tp.c[fstats::WM_CHUNKS].calls == 1 && tp.c[fstats::WR_DOODAD_SHADOW].calls == 1);
    }

    printf("Reports file (0.9.20):\n");
    {
        char dir[MAX_PATH], path[MAX_PATH], old[MAX_PATH], bad[MAX_PATH];
        GetTempPathA(MAX_PATH, dir);
        snprintf(path, sizeof path, "%sdp_reports_test.log", dir);
        snprintf(old, sizeof old, "%sdp_reports_test.old.log", dir);
        snprintf(bad, sizeof bad, "%sno_such_dir_dp\\r.log", dir);
        DeleteFileA(path);
        DeleteFileA(old);
        WIN32_FILE_ATTRIBUTE_DATA a;
        check("append creates the file", fstats::appendReport(path, old, "abc\n", 4, 10));
        check("append adds", fstats::appendReport(path, old, "defgh\n", 6, 10));
        check("10 bytes", GetFileAttributesExA(path, GetFileExInfoStandard, &a) && a.nFileSizeLow == 10);
        check("at the cap: rotated, then a new file", fstats::appendReport(path, old, "x\n", 2, 10));
        check("new file 2 bytes", GetFileAttributesExA(path, GetFileExInfoStandard, &a) && a.nFileSizeLow == 2);
        check("old file kept", GetFileAttributesExA(old, GetFileExInfoStandard, &a) && a.nFileSizeLow == 10);
        check("rotation replaces the old file",
              fstats::appendReport(path, old, "0123456789", 10, 10) && fstats::appendReport(path, old, "y", 1, 10) &&
                  GetFileAttributesExA(old, GetFileExInfoStandard, &a) && a.nFileSizeLow == 12);
        check("missing folder: false, no crash", !fstats::appendReport(bad, nullptr, "z", 1, 10));
        check("null text: false", !fstats::appendReport(path, old, nullptr, 0, 10));
        DeleteFileA(path);
        DeleteFileA(old);
    }

    printf("Normal frames, then a 900 ms frame:\n");
    for (int i = 0; i < 20; i++) frame(5);
    uiFrame(900);
    for (int i = 0; i < 20; i++) frame(5);
    idle(300); // let the watchdog write its report
    check("one report written", fstats::wd::reportCount() == 1);

    printf("A 700 ms garbage collection, then a call with GC disabled:\n");
    g_test_game_L = gcL(); // the client's Lua state from here on
    *(uint32_t *)(gcmem + 0x10) = gcL() + 0x80;
    *(uint32_t *)(gcmem + 0x80 + 0x28) = 5 << 20;
    *(uint32_t *)(gcmem + 0x60) = 1;
    fstats::gc::collect(gcL(), &fakeCollect);
    fstats::onFrameEnd();
    idle(300);
    check("GC frame reported", fstats::wd::reportCount() == 2);
    *(uint32_t *)(gcmem + 0x60) = 0;
    *(uint32_t *)(gcmem + 0x80 + 0x28) = 5 << 20;
    fstats::gc::collect(gcL(), &fakeCollect); // must run the original (spins) but not count
    fstats::onFrameEnd();
    idle(300);

    printf("A 200 ms frame (under the threshold):\n");
    frame(200);
    for (int i = 0; i < 5; i++) frame(5);
    idle(300);
    check("no new report", fstats::wd::reportCount() == 3);

    printf("Main thread sleeping 800 ms while a worker thread works:\n");
    HANDLE idle_ev = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    g_worker_run = 1;
    HANDLE busy_t = CreateThread(nullptr, 0, &busyWorker, nullptr, 0, nullptr);
    HANDLE idle_t = CreateThread(nullptr, 0, &idleWorker, idle_ev, 0, nullptr);
    Sleep(50);
    // 1.0.1 allocstats: on for this frame (the core stub installs no hook), with one
    // commit made under SMemAlloc recorded as its hook would.
    check("allocstats on", allocstats::setOn(true));
    for (int i = 0; i < 5; i++) frame(5);
    allocstats::testRecord(allocstats::P_VCOMMIT, allocstats::F_UNDER_SMEM, (uint32_t)(uintptr_t)&frame + 4,
                           (uint32_t)(uintptr_t)&idle + 4, 65536, timing::freq() * 3 / 1000);
    Sleep(800);
    fstats::onFrameEnd();
    idle(300);
    g_worker_run = 0;
    SetEvent(idle_ev);
    WaitForSingleObject(busy_t, 2000);
    WaitForSingleObject(idle_t, 2000);
    check("sleeping frame reported", fstats::wd::reportCount() == 4);

    char buf[65536] = {0};
    HANDLE f = CreateFileA(log_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0,
                           nullptr);
    DWORD got = 0;
    if (f != INVALID_HANDLE_VALUE) {
        ReadFile(f, buf, sizeof buf - 1, &got, nullptr);
        CloseHandle(f);
    }
    printf("Report:\n%s", buf);
    check("report has the frame duration", strstr(buf, "frame 9") != nullptr);
    {   // 0.9.38: process id and character on the header line
        char want[64];
        snprintf(want, sizeof want, "threshold 300 ms)  pid %lu  Testchar\n", (unsigned long)GetCurrentProcessId());
        check("header line: pid and character", strstr(buf, want) != nullptr);
    }
    check("report has the frame counters", strstr(buf, "fileRead 9") != nullptr);
    check("report has the UI update counter (inclusive)", strstr(buf, "uiUpdate 9") != nullptr);
    check("GC counter: time and 2 MB freed", strstr(buf, "gc 70") && strstr(buf, "ms/1/2048 KB"));
    check("disabled GC not counted (third report has no gc)",
          strstr(buf, "gc 70") && !strstr(strstr(buf, "gc 70") + 5, "  gc "));
    check("EIP inside test_watchdog.exe", strstr(buf, "main thread at (EIP):\n") &&
                                              strstr(strstr(buf, "main thread at (EIP):\n"), "test_watchdog.exe+"));
    check("Lua source, current line and function line",
          strstr(buf, "@Interface\\AddOns\\pfQuest\\database.lua:42 (function at line 40)") != nullptr);
    check("C function called from Lua", strstr(buf, "in C function test_watchdog.exe+") != nullptr);
    const char *last = buf, *p;
    while ((p = strstr(last + 1, "=== ")) != nullptr) last = p;
    check("sleeping frame: category 'waiting / sleeping' first",
          strstr(last, "main thread time by category:  waiting / sleeping") != nullptr);
    check("sleeping frame: system function named from exports",
          strstr(last, "DelayExecution+0x") != nullptr || strstr(last, "SleepEx+0x") != nullptr);
    check("worker threads sampled: busy worker listed",
          strstr(last, "other threads") && strstr(last, "(started at test_watchdog.exe+"));
    check("idle worker counted as idle", strstr(last, " idle the whole time") && !strstr(last, " 0 idle the whole"));
    // 1.0.1 allocstats
    check("allocstats: section in the report, armed during the frame",
          strstr(last, "allocations (allocstats, main thread; virtual memory over the whole frame, heap and SMemAlloc from "));
    check("allocstats: total line", strstr(last, "alloc total: vcommit 1/64 KB/3.0 ms\n") != nullptr);
    check("allocstats: module line", strstr(last, "alloc module test_watchdog.exe: vcommit 1/64 KB/3.0 ms\n") != nullptr);
    check("allocstats: site under SMemAlloc with its caller",
          strstr(last, "alloc site vcommit+smem test_watchdog.exe+") && strstr(last, " via test_watchdog.exe+"));
    check("allocstats: session line", strstr(last, "alloc session so far: 1 freezes, ") != nullptr);
    check("allocstats: earlier reports have no section", !strstr(buf, "alloc total") || strstr(buf, "alloc total") > last);
    check("allocstats off", allocstats::setOn(false) && !allocstats::isOn());

    // 1.2: a frame that does not end is reported while it lasts, with the main thread holding
    // the heap and the loader lock (a report that took either would wait for the frame's end).
    printf("A 3 s frame holding the heap and the loader lock:\n");
    {
        typedef LONG(NTAPI * LockLoader)(ULONG, ULONG *, ULONG_PTR *);
        typedef LONG(NTAPI * UnlockLoader)(ULONG, ULONG_PTR);
        HMODULE nt = GetModuleHandleA("ntdll.dll");
        LockLoader lock = (LockLoader)(void *)GetProcAddress(nt, "LdrLockLoaderLock");
        UnlockLoader unlock = (UnlockLoader)(void *)GetProcAddress(nt, "LdrUnlockLoaderLock");
        HANDLE ev = CreateEventA(nullptr, TRUE, FALSE, nullptr);
        HANDLE t1 = CreateThread(nullptr, 0, &idleWorker, ev, 0, nullptr);
        HANDLE t2 = CreateThread(nullptr, 0, &idleWorker, ev, 0, nullptr);
        for (int i = 0; i < 5; i++) frame(5);
        fstats::wd::setNote("loading the map");
        const uint32_t reports = fstats::wd::reportCount();
        static char hb[256 * 1024];
        HANDLE hf = CreateFileA(log_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        SetFilePointer(hf, 0, nullptr, FILE_END);
        DWORD n1 = 0, n2 = 0;
        ULONG_PTR cookie = 0;
        const uint32_t t0 = GetTickCount();
        lock(0, nullptr, &cookie);
        HeapLock(GetProcessHeap());
        int during = 0;
        while (GetTickCount() - t0 < 3000) {
            Sleep(20);
            if (!during && infolog::g_direct_lines == 1) {
                during = 1; // written while this frame runs: what a killed game leaves
                ReadFile(hf, hb, sizeof hb - 1, &n1, nullptr);
                hb[n1] = 0;
            }
        }
        HeapUnlock(GetProcessHeap());
        unlock(0, cookie);
        check("report on disk while the frame lasts", during == 1 && n1 > 0);
        char want[64];
        snprintf(want, sizeof want, "pid %lu  Testchar\n", (unsigned long)GetCurrentProcessId());
        check("header: still frozen, pid", strstr(hb, "still frozen, report 1 of 3; ") && strstr(hb, want));
        check("the last replay step", strstr(hb, "last replay step: loading the map\n") != nullptr);
        check("main thread samples and its stack now", strstr(hb, "main thread at (EIP):\n") &&
                                                           strstr(hb, "main thread now, newest first") &&
                                                           strstr(hb, "  eax "));
        check("the main thread's caller is named", strstr(hb, "main thread now") &&
                                                       strstr(strstr(hb, "main thread now"), "test_watchdog.exe+"));
        const char *others = strstr(hb, "all other threads now (");
        check("every other thread's stack", others && strstr(others, "(started at test_watchdog.exe+"));
        snprintf(want, sizeof want, "  thread %lu", (unsigned long)GetThreadId(t1));
        char alt[64];
        snprintf(alt, sizeof alt, ", %lu", (unsigned long)GetThreadId(t1));
        check("a waiting thread is in it", others && (strstr(others, want) || strstr(others, alt)));
        check("not counted as a finished freeze", fstats::wd::reportCount() == reports);
        fstats::onFrameEnd();
        idle(300);
        fstats::wd::setNote("");
        check("two reports while it lasted (1.5 and 2.5 s), no more", infolog::g_direct_lines == 2);
        check("session log line", strstr(infolog::g_direct_text, "(report 2 of 3 in ducielperf_freezes.log); last replay step: loading the map"));
        check("then the usual report", fstats::wd::reportCount() == reports + 1);
        ReadFile(hf, hb, sizeof hb - 1, &n2, nullptr);
        hb[n2] = 0;
        const char *fin = nullptr;
        for (const char *q = hb; (q = strstr(q, "=== ")) != nullptr; q++) fin = q;
        check("the usual report has no 'still frozen'", fin && !strstr(fin, "still frozen") && !strstr(fin, "last replay step"));
        CloseHandle(hf);
        SetEvent(ev);
        WaitForSingleObject(t1, 2000);
        WaitForSingleObject(t2, 2000);
    }

    printf("GC deferral in combat:\n");
    {
        *(uint32_t *)(gcmem + 0x10) = gcL() + 0x80;
        *(uint32_t *)(gcmem + 0x60) = 1;
        gcMemory() = 40u << 20;
        g_fast_collects = 0;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("out of combat: collects normally", g_fast_collects == 1);
        g_test_in_combat = true;
        for (int i = 0; i < 16; i++) fstats::onFrameEnd(); // combat is read every 8th frame
        gcMemory() = 50u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("in combat: collection skipped", g_fast_collects == 1);
        check("in combat: threshold raised by 2 MB", gcThreshold() == (52u << 20));
        gcMemory() = (50u + 100u) << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("in combat, +100 MB (under the 128 MB cap): still skipped", g_fast_collects == 1);
        gcMemory() = (50u + 130u) << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("in combat, +130 MB (over the cap): collects", g_fast_collects == 2);
        gcMemory() += 10u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("after a cap hit: deferring again from the new baseline", g_fast_collects == 2);
        // Flag drops for a moment (Feign Death, Vanish): the grace delay keeps deferring.
        g_test_grace_ms = 1000000000u;
        g_test_in_combat = false;
        for (int i = 0; i < 2; i++) fstats::onFrameEnd(); // checked every frame while deferring
        check("flag off, within the grace delay: threshold not reset", gcThreshold() != 0);
        gcMemory() += 10u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("flag off, within the grace delay: collection still skipped", g_fast_collects == 2);
        g_test_in_combat = true;
        for (int i = 0; i < 2; i++) fstats::onFrameEnd();
        g_test_in_combat = false;
        for (int i = 0; i < 2; i++) fstats::onFrameEnd();
        check("flag back on then off again: still deferring", gcThreshold() != 0);
        // Grace delay over: the fight is over.
        g_test_grace_ms = 0;
        for (int i = 0; i < 2; i++) fstats::onFrameEnd();
        check("combat over: threshold set to 0 (next check collects)", gcThreshold() == 0);
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("combat over: collects", g_fast_collects == 3);
        // Out of combat with no deferral running: a flag that flickers off does not start a timer.
        g_test_grace_ms = 1000000000u;
        for (int i = 0; i < 16; i++) fstats::onFrameEnd();
        gcMemory() += 10u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("out of combat afterwards: collects normally", g_fast_collects == 4);
        // In combat without any skipped collection yet, then the flag drops: a
        // collection inside the grace delay is skipped too.
        g_test_in_combat = true;
        for (int i = 0; i < 16; i++) fstats::onFrameEnd();
        g_test_in_combat = false;
        for (int i = 0; i < 16; i++) fstats::onFrameEnd();
        gcMemory() += 10u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("flag off within the grace delay, no deferral yet: skipped", g_fast_collects == 4);
        g_test_grace_ms = 0;
        for (int i = 0; i < 2; i++) fstats::onFrameEnd();
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("grace delay over: collects", g_fast_collects == 5);
        g_test_grace_ms = 5000;
    }

    printf("GC ceiling (client's 500 MB limit) and collectSoon (replay benchmark runs):\n");
    {
        int n = g_fast_collects;
        fstats::setGcDeferMb(512);
        g_test_in_combat = true;
        for (int i = 0; i < 16; i++) fstats::onFrameEnd();
        gcMemory() = 300u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("gcdefer_mb 512, in combat at 300 MB: skipped", g_fast_collects == n);
        gcMemory() = 390u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("390 MB (under the ceiling): skipped", g_fast_collects == n);
        gcMemory() = 410u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("410 MB (ceiling, gcdefer_mb not reached): collects", g_fast_collects == n + 1);
        check("after it: threshold 2 x 205 MB held at the 400 MB ceiling", gcThreshold() == (400u << 20));
        gcMemory() += 10u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("still in combat, under the ceiling: deferring again", g_fast_collects == n + 1);
        check("collectSoon: true once a Lua state was seen", fstats::gc::collectSoon());
        check("collectSoon: threshold set to 0", gcThreshold() == 0);
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("collectSoon in combat: collects", g_fast_collects == n + 2);
        gcMemory() += 10u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("collectSoon: one collection only, then deferring again", g_fast_collects == n + 2);
        gcMemory() = 100u << 20;
        g_test_in_combat = false;
        fstats::gc::collect(gcL(), &fakeCollectFast); // out of combat, no grace yet: still in the fight
        g_test_grace_ms = 0;
        for (int i = 0; i < 2; i++) fstats::onFrameEnd();
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("fight over: collects", g_fast_collects == n + 3);
        check("small heap: stock threshold (2 x live) kept", gcThreshold() == (100u << 20));
        g_test_grace_ms = 5000;
        fstats::setGcDeferMb(128);
    }

    printf("GC deferral while loading (login, /reload):\n");
    {
        int n = g_fast_collects;
        g_test_in_world = false;
        fstats::gcLoadBegin();
        gcMemory() = 50u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("loading: collection skipped", g_fast_collects == n);
        check("loading: threshold raised by 8 MB", gcThreshold() == (58u << 20));
        check("gcload_mb default: 384", fstats::gcLoadMb() == 384);
        gcMemory() = (50u + 300u) << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("loading, +300 MB (under the 384 MB cap): still skipped", g_fast_collects == n);
        gcMemory() = (50u + 390u) << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("loading, +390 MB (over the cap): collects", g_fast_collects == n + 1);
        gcMemory() += 10u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("after a cap hit: deferring again from the new baseline", g_fast_collects == n + 1);
        for (int i = 0; i < 3; i++) fstats::onFrameEnd();
        check("frames drawn before entering the world: still loading", gcThreshold() != 0);
        g_test_in_world = true;
        fstats::g_test_collect = &fakeCollectFast;
        fstats::onFrameEnd();
        check("first in-world frame: the final collection at once (1.2, before it is presented)",
              g_fast_collects == n + 2 && gcThreshold() != 0); // threshold != 0: none pending for the next check

        // Not the safe point: the next check collects, as before 1.2.
        // a. A Lua function on the stack (ci above base_ci).
        g_test_in_world = false;
        fstats::gcLoadBegin();
        gcMemory() += 10u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        *(uint32_t *)(gcmem + 0x14) = 0x18;
        g_test_in_world = true;
        fstats::onFrameEnd();
        *(uint32_t *)(gcmem + 0x14) = 0;
        check("Lua running at the first world frame: no collection there, threshold 0",
              g_fast_collects == n + 2 && gcThreshold() == 0);
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("Lua running: the next check collects", g_fast_collects == n + 3);
        n++;
        // b. No client function to call (hook not installed).
        g_test_in_world = false;
        fstats::gcLoadBegin();
        gcMemory() += 10u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        fstats::g_test_collect = nullptr;
        g_test_in_world = true;
        fstats::onFrameEnd();
        check("no client collect function: threshold 0", g_fast_collects == n + 2 && gcThreshold() == 0);
        fstats::gc::collect(gcL(), &fakeCollectFast);
        n++;
        fstats::g_test_collect = &fakeCollectFast;
        // c. GC disabled (L+0x60 = 0): left to the client's checks.
        g_test_in_world = false;
        fstats::gcLoadBegin();
        gcMemory() += 10u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        *(uint32_t *)(gcmem + 0x60) = 0;
        g_test_in_world = true;
        fstats::onFrameEnd();
        *(uint32_t *)(gcmem + 0x60) = 1;
        check("GC disabled: no collection at the first world frame, threshold 0",
              g_fast_collects == n + 2 && gcThreshold() == 0);
        fstats::gc::collect(gcL(), &fakeCollectFast);
        n++;
        gcMemory() += 10u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("afterwards: collects normally", g_fast_collects == n + 3);

        // Safety timeout, seen at frame end.
        g_test_in_world = false;
        fstats::gcLoadBegin();
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("timeout case: skipped first", g_fast_collects == n + 3);
        g_test_load_timeout_ms = 0;
        fstats::onFrameEnd();
        check("timeout at frame end: threshold set to 0", gcThreshold() == 0);
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("timeout at frame end: collects", g_fast_collects == n + 4);
        // Safety timeout, seen by the collector itself (no frame drawn).
        g_test_load_timeout_ms = 60000;
        fstats::gcLoadBegin();
        g_test_load_timeout_ms = 0;
        gcMemory() += 10u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("timeout in the collector: collects", g_fast_collects == n + 5);
        gcMemory() += 10u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("timeout in the collector: no longer loading", g_fast_collects == n + 6);
        g_test_load_timeout_ms = 60000;

        // Switched off: while loading it ends the deferral, and a new load does not start one.
        fstats::gcLoadBegin();
        gcMemory() += 10u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("before switching off: skipped", g_fast_collects == n + 6);
        fstats::setGcLoad(false);
        check("switched off while loading: threshold set to 0", gcThreshold() == 0);
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("switched off while loading: collects", g_fast_collects == n + 7);
        fstats::gcLoadBegin();
        gcMemory() += 10u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("gcload off: a new load collects normally", g_fast_collects == n + 8);
        fstats::setGcLoad(true);

        // gcload_mb: a lower cap collects earlier; out-of-range values are clamped.
        fstats::setGcLoadMb(1);
        check("gcload_mb 1: clamped to 64", fstats::gcLoadMb() == 64);
        fstats::setGcLoadMb(5000);
        check("gcload_mb 5000: clamped to 1024", fstats::gcLoadMb() == 1024);
        fstats::setGcLoadMb(128);
        fstats::gcLoadBegin();
        gcMemory() = 50u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("gcload_mb 128: first collection skipped", g_fast_collects == n + 8);
        gcMemory() = (50u + 100u) << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("gcload_mb 128, +100 MB: still skipped", g_fast_collects == n + 8);
        gcMemory() = (50u + 130u) << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("gcload_mb 128, +130 MB: collects", g_fast_collects == n + 9);
        fstats::setGcLoad(false); // end this load
        fstats::setGcLoad(true);
        fstats::setGcLoadMb(384);
        g_test_in_world = true;
    }

    // Crash leaving a replay (4 Dec 2026): ACCESS_VIOLATION writing 0x3F800024 in updateCombat.
    // gcdefer was deferring (the replayed raid fight); leaving the replay logs out, the logout
    // lua_close()s the in-game state and the heap reuses its memory (+0x10 held 1.0f); 5 s
    // later (grace delay) updateCombat wrote GCthreshold = 0 through the freed lua_State.
    // Here the freed state's +0x10 points at a sentinel block instead of 1.0f: a write through
    // the stale pointer shows up as a failed check rather than as a crash of the test.
    printf("Lua state closed while collections are skipped (leaving a replay, /reload in combat):\n");
    {
        alignas(16) static uint8_t old_state[256];
        static uint32_t reused[16];
        const uint32_t L1 = (uint32_t)(uintptr_t)old_state;
        auto oldThreshold = [&]() -> uint32_t & { return *(uint32_t *)(old_state + 0x80 + 0x24); };
        auto closeOldState = [&]() { // lua_close: [0x00CEEF74] = 0, then the heap reuses the block
            g_test_game_L = 0;
            for (uint32_t &w : reused) w = 0xA5A5A5A5u;
            *(uint32_t *)(old_state + 0x10) = (uint32_t)(uintptr_t)reused;
        };
        auto reusedIntact = [&]() {
            for (uint32_t w : reused)
                if (w != 0xA5A5A5A5u) return false;
            return true;
        };
        auto openOldState = [&]() {
            memset(old_state, 0, sizeof old_state);
            *(uint32_t *)(old_state + 0x10) = L1 + 0x80;
            *(uint32_t *)(old_state + 0x60) = 1;
            *(uint32_t *)(old_state + 0x80 + 0x28) = 50u << 20;
            g_test_game_L = L1;
        };
        int n = g_fast_collects;

        // 1. Logout during the grace delay of a deferred fight (the crash).
        openOldState();
        g_test_in_combat = true;
        for (int i = 0; i < 16; i++) fstats::onFrameEnd();
        fstats::gc::collect(L1, &fakeCollectFast);
        check("replayed fight: collection skipped", g_fast_collects == n && oldThreshold() == (52u << 20));
        g_test_grace_ms = 1000000000u;
        g_test_in_combat = false; // the logout: out of the world, flag off, grace delay running
        for (int i = 0; i < 2; i++) fstats::onFrameEnd();
        closeOldState();
        for (int i = 0; i < 2; i++) fstats::onFrameEnd();
        g_test_grace_ms = 0; // grace delay over
        for (int i = 0; i < 2; i++) fstats::onFrameEnd();
        check("state closed: nothing written through the freed lua_State", reusedIntact());
        check("state closed: heapBytes 0", fstats::gc::heapBytes() == 0);
        check("state closed: collectSoon false", !fstats::gc::collectSoon() && reusedIntact());
        g_test_game_L = gcL(); // the next state (login screen, next login)
        gcMemory() = 40u << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("next state: collects normally", g_fast_collects == n + 1);
        check("next state: collectSoon works again", fstats::gc::collectSoon() && gcThreshold() == 0);
        fstats::gc::collect(gcL(), &fakeCollectFast); // the forced collection
        check("next state: forced collection", g_fast_collects == n + 2);

        // 2. /reload in combat: the new state's collections are skipped from a new baseline,
        //    and the end of the fight resets the new state's threshold, not the freed one's.
        g_test_grace_ms = 5000;
        openOldState();
        g_test_in_combat = true;
        for (int i = 0; i < 16; i++) fstats::onFrameEnd();
        *(uint32_t *)(old_state + 0x80 + 0x28) = 10u << 20; // the old state's heap at its first skip
        fstats::gc::collect(L1, &fakeCollectFast);
        check("/reload in combat: skipped before", g_fast_collects == n + 2);
        closeOldState();
        g_test_game_L = gcL();
        gcMemory() = 60u << 20; // the new UI's heap
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("/reload in combat: new state skipped too", g_fast_collects == n + 2);
        check("/reload in combat: new state's threshold raised by 2 MB", gcThreshold() == (62u << 20));
        // +100 MB from the new state's first skip (under the 128 MB cap), +150 MB from the old one's.
        gcMemory() = (60u + 100u) << 20;
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("/reload in combat: cap counted from the new state's heap", g_fast_collects == n + 2);
        g_test_in_combat = false;
        g_test_grace_ms = 0;
        for (int i = 0; i < 2; i++) fstats::onFrameEnd();
        check("/reload in combat, fight over: new state's threshold 0", gcThreshold() == 0);
        check("/reload in combat, fight over: freed state not written", reusedIntact());
        fstats::gc::collect(gcL(), &fakeCollectFast);
        check("/reload in combat, fight over: collects", g_fast_collects == n + 3);

        // 3. gcload: the state closed while loading (logout or disconnect on the loading screen).
        openOldState();
        g_test_in_world = false;
        fstats::gcLoadBegin();
        fstats::gc::collect(L1, &fakeCollectFast);
        check("loading: skipped", g_fast_collects == n + 3 && oldThreshold() == (58u << 20));
        closeOldState();
        g_test_load_timeout_ms = 0;
        fstats::onFrameEnd(); // loading ends by timeout
        check("loading, state closed: nothing written through the freed lua_State", reusedIntact());
        g_test_load_timeout_ms = 60000;
        g_test_in_world = true;
        g_test_game_L = gcL();
        g_test_grace_ms = 5000;
    }

    printf("Call-site hooks off:\n");
    fstats::setCountingOn(false);
    check("counting off: client's call 0x482E6E restored", siteTarget(g_site_upd, 0x482E6E) == 0x482EA0);
    check("counting off: client's call 0x48377B restored", siteTarget(g_site_pl, 0x48377B) == 0x4B1460);
    fstats::setCountingOn(true);
    for (int i = 0; i < 2; i++) fstats::onFrameEnd();
    check("counting on again: both redirected",
          siteTarget(g_site_upd, 0x482E6E) != 0x482EA0 && siteTarget(g_site_pl, 0x48377B) != 0x4B1460);

    printf("Floating combat text settings (0.9.12):\n");
    {
        check("counting on: add and scale ours, periodic the client's",
              siteTarget(g_site_add, 0x6C788D) != 0x6C73F0 && siteTarget(g_site_scale, 0x6C7CF7) != 0x6C80B0 &&
                  siteTarget(g_site_per, 0x626F47) == 0x6128B0);
        fstats::setCountingOn(false);
        check("counting off: add, scale, periodic all the client's",
              siteTarget(g_site_add, 0x6C788D) == 0x6C73F0 && siteTarget(g_site_scale, 0x6C7CF7) == 0x6C80B0 &&
                  siteTarget(g_site_per, 0x626F47) == 0x6128B0);
        check("ft_cap 30 accepted", fstats::setFtCap(30) && fstats::ftCap() == 30);
        check("ft_cap on, counting off: add and periodic ours, scale not",
              siteTarget(g_site_add, 0x6C788D) != 0x6C73F0 && siteTarget(g_site_per, 0x626F47) != 0x6128B0 &&
                  siteTarget(g_site_scale, 0x6C7CF7) == 0x6C80B0 && g_site_per[0] == 0xE8 && g_site_per[5] == 0xCC);
        fstats::setCountingOn(true);
        fstats::onFrameEnd();
        check("counting on with ft_cap: scale ours too", siteTarget(g_site_scale, 0x6C7CF7) != 0x6C80B0);
        fstats::setCountingOn(false);
        check("counting off with ft_cap: add and periodic stay ours, scale back",
              siteTarget(g_site_add, 0x6C788D) != 0x6C73F0 && siteTarget(g_site_per, 0x626F47) != 0x6128B0 &&
                  siteTarget(g_site_scale, 0x6C7CF7) == 0x6C80B0);
        fstats::setFtCap(0);
        check("ft_cap 0: client's calls restored",
              siteTarget(g_site_add, 0x6C788D) == 0x6C73F0 && siteTarget(g_site_per, 0x626F47) == 0x6128B0);
        fstats::setCountingOn(true);
        fstats::onFrameEnd();

        // 0.9.13: ft_projcache redirects the placer call; ft_merge needs the add and the periodic marks.
        check("ft_projcache 1 accepted, placer call ours",
              fstats::setFtProjCache(1) && fstats::ftProjCache() == 1 && siteTarget(g_site_place, 0x50957E) != 0x509720 &&
                  g_site_place[5] == 0xCC);
        check("ft_projcache 2 (verify): still ours", fstats::setFtProjCache(2) && siteTarget(g_site_place, 0x50957E) != 0x509720);
        check("ft_projcache 7 -> 2", fstats::setFtProjCache(7) && fstats::ftProjCache() == 2);
        fstats::setFtProjCache(0);
        check("ft_projcache 0: client's call back", siteTarget(g_site_place, 0x50957E) == 0x509720);
        fstats::setCountingOn(false);
        check("ft_merge 10 accepted: add and periodic ours (counting off)",
              fstats::setFtMerge(10) && fstats::ftMerge() == 10 && siteTarget(g_site_add, 0x6C788D) != 0x6C73F0 &&
                  siteTarget(g_site_per, 0x626F47) != 0x6128B0);
        fstats::setFtMerge(0);
        check("ft_merge 0: client's calls back",
              siteTarget(g_site_add, 0x6C788D) == 0x6C73F0 && siteTarget(g_site_per, 0x626F47) == 0x6128B0);

        // 0.9.14: when a group merges, the numbers it already showed are removed.
        {
            static uint32_t ua[0x30 / 4], ub[0x30 / 4];
            uint32_t A = (uint32_t)(uintptr_t)ua, B = (uint32_t)(uintptr_t)ub;
            uint32_t *sa = ua + 8, *sb = ub + 8; // slots at +0x20
            auto used = [](const uint32_t *s) { return (s[0] != 0) + (s[1] != 0) + (s[2] != 0) + (s[3] != 0); };
            auto textOf = [](const uint32_t *s) -> const char * {
                for (int i = 0; i < 4; i++)
                    if (s[i]) return (const char *)(uintptr_t)(s[i] + 0x3C);
                return "";
            };
            memset(ua, 0, sizeof ua);
            memset(ub, 0, sizeof ub);
            fstats::testMergeBegin(3);
            fstats::testMergeHit(A, 10);
            fstats::testMergeHit(A, 20);
            fstats::testMergeHit(B, 30);
            check("ft_merge 3: the first 3 hits shown", used(sa) == 2 && used(sb) == 1);
            fstats::testMergeHit(B, 40);
            check("ft_merge 3, 4th hit: shown numbers removed, one merged number on the first unit",
                  used(sa) == 1 && used(sb) == 0 && strcmp(textOf(sa), "100 (4 hits)") == 0);
            fstats::testMergeHit(B, 5);
            check("5th hit: the merged number updated, nothing new",
                  used(sa) == 1 && used(sb) == 0 && strcmp(textOf(sa), "105 (5 hits)") == 0);
            fstats::testMergeEnd();

            memset(ua, 0, sizeof ua);
            memset(ub, 0, sizeof ub);
            fstats::testMergeBegin(1);
            fstats::testMergeHit(A, 96);
            check("ft_merge 1: a lone hit is shown", used(sa) == 1 && strcmp(textOf(sa), "96") == 0);
            fstats::testMergeHit(B, 96);
            check("ft_merge 1: 2 hits -> one number \"192 (2 hits)\"",
                  used(sa) == 1 && used(sb) == 0 && strcmp(textOf(sa), "192 (2 hits)") == 0);
            fstats::testMergeEnd();

            memset(ua, 0, sizeof ua);
            memset(ub, 0, sizeof ub);
            fstats::testMergeBegin(2);
            fstats::testMergeHit(A, 1);
            fstats::testMergeHit(B, 2);
            uint32_t *nb = (uint32_t *)(uintptr_t)sb[0];
            nb[9] += 1000; // B's number is not the one recorded any more (memory reused)
            fstats::testMergeHit(A, 3);
            check("a number that changed since it was shown is not removed",
                  used(sb) == 1 && used(sa) == 1 && strcmp(textOf(sa), "6 (3 hits)") == 0);
            fstats::testMergeEnd();

            // 0.9.24: SuperWoW heal numbers (colour inside SuperWoW's image) merge too.
            const uint32_t HEAL_COL = 0x100F06B8;
            memset(ua, 0, sizeof ua);
            memset(ub, 0, sizeof ub);
            fstats::testMergeBegin(1);
            fstats::testMergeHeal(A, 12, HEAL_COL, 0);
            check("heal: a lone heal is shown as it is", used(sa) == 1 && strcmp(textOf(sa), "12") == 0);
            fstats::testMergeHeal(A, 30, HEAL_COL, 0); // vampirism, a HoT tick...: one key for all heals
            fstats::testMergeHeal(B, 8, HEAL_COL, 0);
            check("heal: 3 heals within 0.1 s -> one number \"50 (3 hits)\"",
                  used(sa) == 1 && used(sb) == 0 && strcmp(textOf(sa), "50 (3 hits)") == 0);
            fstats::testMergeHeal(B, 100, HEAL_COL, 2);
            check("heal crit: its own group, shown alone", used(sb) == 1 && strcmp(textOf(sb), "100") == 0);
            fstats::testMergeHit(A, 7); // damage keeps its own groups
            check("damage next to merged heals: separate", used(sa) == 2);
            fstats::testMergeEnd();

            memset(ua, 0, sizeof ua);
            fstats::testMergeBegin(1);
            fstats::testMergeHeal(A, 5, 0xC4D8A0, 0); // not SuperWoW's colour, no damage context
            fstats::testMergeHeal(A, 6, 0xC4D8A0, 0);
            check("other numbers without a damage context are never merged", used(sa) == 2);
            fstats::setFtMergeHeals(false);
            memset(ua, 0, sizeof ua);
            fstats::testMergeHeal(A, 5, HEAL_COL, 0);
            fstats::testMergeHeal(A, 6, HEAL_COL, 0);
            check("ft_mergeheals 0: heals shown one by one", used(sa) == 2);
            fstats::setFtMergeHeals(true);
            fstats::testMergeEnd();
        }
        fstats::setCountingOn(true);
        fstats::onFrameEnd();

        int32_t *row = fstats::g_test_ft_row;
        fstats::setFtLifeMs(900);
        check("ft_life_ms 900: type 0 = 150 / 456 / 900", row[1] == 150 && row[2] == 456 && row[3] == 900);
        check("ft_life_ms 900: rise and next type untouched", row[0] == 0x40000000 && row[4] == 0 && row[6] == -1);
        fstats::setFtLifeMs(100);
        check("ft_life_ms 100 -> 300: 150 / 152 / 300",
              fstats::ftLifeMs() == 300 && row[1] == 150 && row[2] == 152 && row[3] == 300);
        fstats::setFtLifeMs(0);
        check("ft_life_ms 0: client's 150 / 760 / 1500 back", row[1] == 150 && row[2] == 760 && row[3] == 1500);
        row[3] = 1400; // another DLL changed it
        fstats::setFtLifeMs(900);
        check("unexpected table: not written", row[1] == 150 && row[2] == 760 && row[3] == 1400);
        row[3] = 1500;
        fstats::setFtLifeMs(900);
        row[2] = 500; // changed on top of ours
        fstats::setFtLifeMs(0);
        check("changed on top of ours: left as it is", row[2] == 500 && row[3] == 900);
        row[1] = 150, row[2] = 760, row[3] = 1500;
        fstats::setFtLifeMs(0);
        check("cap: DoT dropped at the cap, kept below it, direct hits never, cap 0 never",
              ftext::capDrops(30, true, 30) && !ftext::capDrops(30, true, 29) && !ftext::capDrops(30, false, 500) &&
                  !ftext::capDrops(0, true, 500));
        int32_t v[3];
        ftext::lifeValues(3000, v);
        check("life 3000: 150 / 1520 / 3000", v[0] == 150 && v[1] == 1520 && v[2] == 3000);
    }

    printf("Cost:\n");
    const int N = 1000000;
    LARGE_INTEGER fq, t0, t1;
    QueryPerformanceFrequency(&fq);
    QueryPerformanceCounter(&t0);
    for (int i = 0; i < N; i++) fstats::end(fstats::PACKET, fstats::begin());
    QueryPerformanceCounter(&t1);
    printf("  counted call (begin+end), counting on:  %.1f ns\n", (t1.QuadPart - t0.QuadPart) * 1e9 / fq.QuadPart / N);
    fstats::wd::setEnabled(false, 300);
    QueryPerformanceCounter(&t0);
    for (int i = 0; i < N; i++) fstats::onFrameEnd();
    QueryPerformanceCounter(&t1);
    printf("  onFrameEnd:                              %.1f ns\n", (t1.QuadPart - t0.QuadPart) * 1e9 / fq.QuadPart / N);

    printf("%s\n", g_failures ? "FAIL" : "PASS");
    return g_failures ? 1 : 0;
}
