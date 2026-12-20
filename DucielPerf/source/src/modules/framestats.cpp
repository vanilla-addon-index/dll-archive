// Per-frame counters: how much of each frame went to file reads,
// decompression, file lookups, model and texture loading and network packets.
//
// Feeds:
//   existing detours  ReadFileFromMultipleSources (files.cpp),
//                     loadModelFromFileAsync (files.cpp),
//                     DecompressData_WithOptions (perf_inflate.cpp),
//                     File_FindInArchive (perf_filecache.cpp)
//   on-demand hooks   processLoadedModelData 0x71D640  __thiscall(model)
//                     LoadTextureFromPath    0x44A310  ECX, EDX + 2 stack args, ret 8
//                     TextureLoadCallback    0x44A500  __thiscall(texture)
//                     NetClient::ProcessMessage 0x537AA0 __thiscall(client, a, msg), ret 8
//                     UI (0x765650 ...) and world/swap (0.9.6): CGWorldFrame draw
//                     callback 0x482D70, world update 0x482EA0 and chat bubble pass
//                     0x4B1460 (both at their only call, 0x482E6E / 0x48377B, 0.9.7:
//                     callsite_core.h), GxScenePresent 0x58A960
//                     (docs/ui-frame-cost-analysis.md)
//                     floating combat text (0.9.11): world text pass 0x6C7900,
//                     per-unit update 0x6C6D40, add 0x6C73F0 and string rebuild
//                     0x6C81A0 at their only calls, draw 0x6C8820 (prologue)
//                     (docs/floating-combat-text-analysis.md); their detours and the
//                     ft_* settings are in floattext.cpp
//   frame boundary    SceneEnd (scripts.cpp) calls onFrameEnd()
//   always-on hook    luaC_collectgarbage 0x6F7340  __fastcall(L): one full GC
//                     (runs a few times per hour: costs nothing in between)
// The on-demand hooks exist only while counting is on.
//
// Lua API:
//   DucielPerf_FrameStats([on]) -> on          query, or switch counting on/off
//   DucielPerf_GetFrameStats([lastT [, worstT [, totalT]]]) -> frames
//       fills the given tables (reuse them: no garbage) with frameMs and, per
//       counter, <name>Ms / <name>Calls / <name>Bytes; lastT = last frame,
//       worstT = slowest frame since reset, totalT = sums since reset
//   DucielPerf_ResetFrameStats()
//   DucielPerf_Watchdog([on [, thresholdMs]]) -> on, thresholdMs, reports
//   DucielPerf_GetGCStats([t]) -> cycles, totalMs
//       fills t with cycles, totalMs, lastMs, maxMs, lastFreed, totalFreed,
//       allocatedSinceLastCall, memory, threshold (bytes); always on
//
// Startup config (optional) <WoW>\ducielperf.cfg, one "key=value" per line:
//   framestats=1   watchdog=1   watchdog_ms=1000
#include "framestats_internal.h"

#include "allocstats.h"
#include "capianim.h"
#include "floattext.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/core.h"
#include "../core/game.h"
#include "../core/lua.h"
#include "callsite_core.h"
#include "floattext_core.h"
#include "ftmerge_core.h"
#include "gputimer.h"
#include "packetstats_core.h"
#include "crashsafe_text.h"
#include "slowperiod.h"
#include "slowperiod_core.h"
#include "ftplace_core.h"
#include "modules.h"
#include "sitetimer.h"
#include "../core/timing.h"

namespace fstats {

volatile bool g_counting;
volatile bool g_m2pass; // 0.9.66: perf_m2draw.cpp, while an M2 draw pass list runs
volatile DWORD g_main_tid;
bool g_queue_hooked;
volatile int64_t g_frame_start;
int64_t g_qpc_freq = 1;
#ifdef DP_TEST
uint8_t *(*g_test_site_code)(uintptr_t site); // tests: fake call-site bytes (nullptr: site hooks just succeed)
#endif
Frame g_slow_frame;
volatile uint32_t g_slow_frame_seq;
volatile int64_t g_slow_frame_start;
packetstats::FrameOps g_slow_ops; // 0.9.48: opcodes of g_slow_frame
FrameObserver g_frame_observer;   // 0.9.65: the benchmark's slow frames (netrec.cpp)
char g_frame_note[128];           // 0.9.65: a line for this frame's watchdog report (set by the observer)
char g_slow_note[128];            //         ... copied with g_slow_frame
const char *const k_ui_class_names[UI_CLASSES] = {
    "WorldFrame 0x481790", "Minimap 0x4EB040", "0x530B20", "Model 0x76D7F0", "0x77A790", "0x7833C0",
    "0x786200",            "0x787140",         "0x788460", "0x789AA0",       "0x78A2F0", "0x7CB950"};

const char *const k_counter_names[COUNTER_COUNT] = {"fileRead",    "decompress",  "fileFind",
                                                    "modelOpen",   "modelProcess", "textureLoad",
                                                    "textureDone", "packet",       "gc",
                                                    "uiUpdate",    "uiOnUpdate",   "uiLayout",
                                                    "uiResize",    "uiLayoutQueue", "uiRender",
                                                    "uiBatch",     "worldRender",  "worldUpdate",
                                                    "chatBubbles", "uiDraw",       "present",
                                                    "ftPass",      "ftUpdate",     "ftRender",
                                                    "ftSpawn",     "ftRebuild",    "ftLive",
                                                    "ftScale",     "ftAlpha",      "ftProject",
                                                    "ftMove",      "ftLookup",     "ftCapped",
                                                    "ftPlace",     "ftPlaceCheck", "ftMerged",
                                                    "wrScene",     "wrCull",       "wrSky",
                                                    "wrTerrain",   "wrWmo",        "wrLiquid",
                                                    "wrDoodads",   "wrWorld2",     "wrM2Animate",
                                                    "wrModels",    "wrWeather",    "wrParticulates",
                                                    "wrEffects",   "wrTexCache",   "wrDayNight",
                                                    "wrScreenFx",  "wrOther",
                                                    "wrM2Lights",  "wrNameplates",
                                                    "wrWorldPrep", "wrTexWait",
                                                    "wuCamera",    "wuUnits",      "wuWorld",
                                                    "wuModelLists", "wuMap",       "wuOther",
                                                    "wmCamera",    "wmLight",      "wmUpdate",
                                                    "wmAreas",     "wmAreaWait",   "wmChunkCreate",
                                                    "wmWmoGroups", "wmWmoLoad",    "wmPass1",
                                                    "wmPass2",     "wmPass3",      "wmPass4",
                                                    "wmTail",      "wrDoodadsWmo",
                                                    "wmChunks",    "wmChunkSort",  "wmChunkWmo",
                                                    "wmChunkLiquid", "wmTailParticles", "wrDoodadShadow",
                                                    "rosterCoalesced", "gpuFrame",    "diskCheck",
                                                    "wuModels",    "groundFit",    "modelCreate",
                                                    "uiQuads",
                                                    "uiUpdLayout1", "uiUpdTail",  "uiUpdFinal",
                                                    "uiUpdLoop",   "uiClassUpdate",
                                                    "wf4B1060",    "wfPick",       "wf5143E0",
                                                    "wf493230",    "wf492130",     "wf4923B0",
                                                    "wf4ADE60",    "wf4AA090",
                                                    "m2Bones",     "m2Skip",       "m2Effects",
                                                    "m2JobWait",
                                                    "mdPrep",      "mdBatch",      "mdGroup",
                                                    "mdCustom",    "mdRibbons",    "mdParticles",
                                                    "mdStateA",    "mdStateB",     "mdStateC",
                                                    "mdBuffers",   "mdCpuSkin",    "mdBoneConsts",
                                                    "mdGxDraw",    "mdGxStreams",  "mdGxFlush",
                                                    "mdGx592C10",
                                                    "d3dDraw",     "d3dState",     "d3dTexture",
                                                    "d3dVsConst",  "d3dVsRegs",    "d3dPsConst",
                                                    "d3dShader",   "d3dStream",    "d3dXform",
                                                    "d3dFrameDraws", "mdEntries",  "mdGrouped",
                                                    "mdCustom5",   "mdCbLight",    "mdCbMath",
                                                    "mdCbWorld",   "mpEmitter",    "mpState",
                                                    "mpLock",      "mpFill",       "mpUnlock",
                                                    "mpDraw",
                                                    "apItem",      "apItemUi",     "apItemComp",
                                                    "apItemWeapon", "apItem47A310", "apItemAttach",
                                                    "apItemRanged", "apItemEvent",
                                                    "apCreateObj", "apCreateRefresh", "apCreatePlayer",
                                                    "apCreateUnit", "apCreateOther", "apPlayerInit",
                                                    "apInit60AFB0", "apInit613AF0", "apInit607800",
                                                    "apInit5FC310", "apInit623800", "apInit60B270",
                                                    "apInit614120", "apInit6005D0", "apInit5FD9E0",
                                                    "apInit607380", "apInitTail",
                                                    "apGroupEvents", "apGroup4E8", "apGroup4BA",
                                                    "apGroupOther", "apItemUiSkipped",
                                                    "apGEvents",   "apG55F",       "apG4B5390",
                                                    "apG60C4F0",   "apG608A90",    "apGLookup",
                                                    "apG703E50",
                                                    "mwQuery",     "mwQObjects",   "mwQOther",
                                                    "mwFill",      "mwIndex",      "mwDraw",
                                                    "capiWalk",    "capiHits",     "capiMap",
                                                    "capiGroups",  "eventCoalesced", "npPtrCheck",
                                                    "npPtrFast"};

Frame g_cur;

namespace {

Frame g_last, g_worst, g_total;
uint32_t g_frames;
// 0.9.48: server messages by opcode (packetstats_core.h), main thread only.
packetstats::FrameOps g_cur_ops;
packetstats::Totals g_ptot;
int g_pkt_depth;

// Key strings "<name>Ms" etc., built once.
char g_keys[COUNTER_COUNT][3][24];

inline int64_t now() { return timing::now(); }

// --- On-demand hooks -----------------------------------------------------------------

typedef uint32_t(__fastcall *This2Fn)(uint32_t, int, uint32_t, uint32_t);
ThisFn o_processModel, o_textureDone;
This2Fn o_loadTexture, o_packet;

uint32_t __fastcall processModelDetour(uint32_t model, int edx) {
    int64_t t = begin(MODEL_PROCESS);
    uint32_t r = o_processModel(model, edx);
    end(MODEL_PROCESS, t);
    return r;
}

// ECX and EDX are both arguments here.
uint32_t __fastcall loadTextureDetour(uint32_t ecx, int edx, uint32_t a, uint32_t b) {
    int64_t t = begin(TEXTURE_LOAD);
    uint32_t r = o_loadTexture(ecx, edx, a, b);
    end(TEXTURE_LOAD, t);
    return r;
}

uint32_t __fastcall textureDoneDetour(uint32_t tex, int edx) {
    int64_t t = begin(TEXTURE_DONE);
    uint32_t r = o_textureDone(tex, edx);
    end(TEXTURE_DONE, t);
    return r;
}

uint32_t timedPacketImpl(This2Fn orig, uint32_t client, int edx, uint32_t a, uint32_t msg) {
    int64_t t = begin(PACKET);
    if (!t) return orig(client, edx, a, msg);
    int op = g_pkt_depth == 0 && msg ? packetstats::peekOpcode((const uint8_t *)msg) : -1;
    g_pkt_depth++;
    uint32_t r = orig(client, edx, a, msg);
    g_pkt_depth--;
    if (op >= 0) {
        int64_t d = now() - t;
        g_cur_ops.add((uint32_t)op, d);
        if (g_ptot.op) g_ptot.add((uint32_t)op, d);
    }
    end(PACKET, t);
    return r;
}

uint32_t __fastcall packetDetour(uint32_t client, int edx, uint32_t a, uint32_t msg) {
    return timedPacketImpl(o_packet, client, edx, a, msg);
}

// UI (CSimpleTop). Float arguments pass through as their bits.
ThisFn o_uiRender, o_uiBatch, o_uiResize, o_uiQueue, o_uiLayout;
This1Fn o_uiUpdate, o_uiOnUpdate;

uint32_t __fastcall uiUpdateDetour(uint32_t top, int edx, uint32_t elapsed) {
    int64_t t = begin(UI_UPDATE);
    uint32_t r = o_uiUpdate(top, edx, elapsed);
    end(UI_UPDATE, t);
    return r;
}

// 0.9.65: the frame classes with their own OnLayerUpdate (UI_CLASS); the script part of each.
int g_cls_cur = -1; // the class whose update is running (outermost), -1 none
int64_t g_cls_ticks[UI_CLASSES], g_cls_script[UI_CLASSES];
uint32_t g_cls_calls[UI_CLASSES];

uint32_t __fastcall uiOnUpdateDetour(uint32_t frame, int edx, uint32_t elapsed) {
    int64_t t = begin(UI_ONUPDATE);
    uint32_t r = o_uiOnUpdate(frame, edx, elapsed);
    if (t && g_cls_cur >= 0) g_cls_script[g_cls_cur] += now() - t;
    end(UI_ONUPDATE, t);
    if (capianim::on()) capianim::onFrame(frame); // after ClassicAPI's walk, outside the timing
    return r;
}

This1Fn o_uiClass[UI_CLASSES];
template <int I> uint32_t __fastcall uiClassDetour(uint32_t frame, int edx, uint32_t elapsed) {
    int64_t t = g_cls_cur < 0 ? begin(UI_CLASS) : 0;
    if (!t) return o_uiClass[I](frame, edx, elapsed);
    g_cls_cur = I;
    uint32_t r = o_uiClass[I](frame, edx, elapsed);
    g_cls_cur = -1;
    g_cls_ticks[I] += now() - t;
    g_cls_calls[I]++;
    end(UI_CLASS, t);
    return r;
}

// No arguments (ECX unused): ECX/EDX pass through unchanged.
uint32_t __fastcall uiLayoutDetour(uint32_t ecx, int edx) {
    int64_t t = begin(UI_LAYOUT);
    uint32_t r = o_uiLayout(ecx, edx);
    end(UI_LAYOUT, t);
    return r;
}

uint32_t __fastcall uiResizeDetour(uint32_t layout, int edx) {
    int64_t t = begin(UI_RESIZE);
    uint32_t r = o_uiResize(layout, edx);
    end(UI_RESIZE, t);
    return r;
}

uint32_t __fastcall uiQueueDetour(uint32_t layout, int edx) {
    int64_t t = begin(UI_LAYOUT_QUEUE);
    uint32_t r = o_uiQueue(layout, edx);
    end(UI_LAYOUT_QUEUE, t);
    return r;
}

uint32_t __fastcall uiRenderDetour(uint32_t top, int edx) {
    int64_t t = begin(UI_RENDER);
    uint32_t r = o_uiRender(top, edx);
    end(UI_RENDER, t);
    return r;
}

uint32_t __fastcall uiBatchDetour(uint32_t level, int edx) {
    int64_t t = begin(UI_BATCH);
    uint32_t r = o_uiBatch(level, edx);
    end(UI_BATCH, t);
    return r;
}

// World (CGWorldFrame) and swap. The draw callback and the world update are
// __thiscall(worldFrame), no stack arguments; the chat bubble pass is
// __thiscall(worldFrame?) and tail-jumps to 0x768ED0.
ThisFn o_worldRender, o_worldUpdate, o_chatBubbles, o_present;

uint32_t __fastcall worldRenderDetour(uint32_t wf, int edx) {
    int64_t t = begin(WORLD_RENDER);
    uint32_t r = o_worldRender(wf, edx);
    end(WORLD_RENDER, t);
    return r;
}

uint32_t __fastcall worldUpdateDetour(uint32_t wf, int edx) {
    int64_t t = begin(WORLD_UPDATE);
    uint32_t r = o_worldUpdate(wf, edx);
    end(WORLD_UPDATE, t);
    return r;
}

uint32_t __fastcall chatBubblesDetour(uint32_t wf, int edx) {
    int64_t t = begin(CHAT_BUBBLES);
    uint32_t r = o_chatBubbles(wf, edx);
    end(CHAT_BUBBLES, t);
    return r;
}

// GxScenePresent(mask), ECX = mask: g_theGxDevicePtr->vtbl[0x68](mask). For
// D3D that is 0x5A1910: EndScene (SceneEnd 0x5A17A0, where onFrameEnd runs),
// the optional GPU sync, Present (0x5A1A0E). Only the part after the frame
// boundary is counted (see framePresented).
uint32_t __fastcall presentDetour(uint32_t mask, int edx) {
    int64_t before = g_frame_start;
#ifndef DP_TEST
    // 0.9.38: GPU time per frame while counting (gputimer.cpp, never waits).
    bool gpu = g_counting && timing::threadId() == g_main_tid;
    if (gpu) gputimer::beforePresent();
#endif
    // Tracy zone (tracy=1): the whole call, with the frame mark (SceneEnd) inside it.
    const bool tz = dptracy::on() && g_main_tid && timing::threadId() == g_main_tid;
    if (tz) dptracy::counterBegin(PRESENT, k_counter_names[PRESENT], -1);
    uint32_t r = o_present(mask, edx);
    if (tz) dptracy::counterEnd(PRESENT, -1);
    framePresented(before);
#ifndef DP_TEST
    if (gpu) {
        double ms[8];
        int n = gputimer::afterPresent(ms, 8);
        for (int i = 0; i < n; i++) {
            Slot &s = g_cur.c[GPU_FRAME];
            s.calls++;
            s.ticks += (int64_t)(ms[i] * (double)g_qpc_freq / 1000.0);
        }
    }
#endif
    return r;
}

struct OnDemand {
    uintptr_t target;
    void *detour;
    void **original;
    const char *name;
    const uint8_t *code; // UI hooks: first 8 code bytes of build 5875 (checked before hooking), else nullptr
    uintptr_t site;      // call-site hooks (0.9.7): the only `call target`, redirected instead of the prologue
    uint8_t need;        // when it is on: NEED_* below (ft_cap 0.9.12, ft_projcache and ft_merge 0.9.13)
};
// NEED_COUNTING_OR_CAP: counting, ft_cap or ft_merge (the pass and the add); NEED_CAP: ft_cap or ft_merge
// (periodic marks); NEED_PROJ: ft_projcache; NEED_MERGE: ft_merge.
enum { NEED_COUNTING, NEED_COUNTING_OR_CAP, NEED_CAP, NEED_PROJ, NEED_MERGE };

// UI hooks are enabled from the second rendered frame on (every DLL has
// installed its own detours by then).
const uint8_t k_code_765650[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x18, 0x53, 0x56};
const uint8_t k_code_76B2C0[] = {0x55, 0x8B, 0xEC, 0x8B, 0x91, 0x28, 0x01, 0x00};
const uint8_t k_code_768ED0[] = {0x55, 0x8B, 0xEC, 0x51, 0x53, 0x56, 0x33, 0xDB};
const uint8_t k_code_768D20[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x20, 0x56, 0x8D};
const uint8_t k_code_7681B0[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x85, 0xC9};
const uint8_t k_code_7657D0[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x53, 0x56};
const uint8_t k_code_765920[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x57, 0x8B};
// 0.9.65: the OnLayerUpdate overrides (UI_CLASS).
const uint8_t k_code_481790[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x38, 0x53, 0x8B};
const uint8_t k_code_4EB040[] = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x56, 0x50};
const uint8_t k_code_530B20[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x8B, 0x45};
const uint8_t k_code_76D7F0[] = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x56, 0x50};
const uint8_t k_code_77A790[] = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x56, 0x50};
const uint8_t k_code_7833C0[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x8B, 0x45};
const uint8_t k_code_786200[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x18, 0x8B, 0x45};
const uint8_t k_code_787140[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x8B, 0x45};
const uint8_t k_code_788460[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x8B, 0x45};
const uint8_t k_code_789AA0[] = {0x55, 0x8B, 0xEC, 0x51, 0x8B, 0x45, 0x08, 0x56};
const uint8_t k_code_78A2F0[] = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x56, 0x50};
const uint8_t k_code_7CB950[] = {0x55, 0x8B, 0xEC, 0x51, 0x56, 0x8B, 0xF1, 0x57};
const uint8_t k_code_482D70[] = {0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x80, 0x00, 0x00};
const uint8_t k_code_482EA0[] = {0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x8C, 0x00, 0x00};
const uint8_t k_code_4B1460[] = {0x57, 0x8B, 0xF9, 0x8B, 0x0D, 0x38, 0xF0, 0xB6};
const uint8_t k_code_58A960[] = {0x8B, 0xC1, 0x8B, 0x0D, 0x38, 0xED, 0xC0, 0x00};
const uint8_t k_code_6C7900[] = {0x53, 0x56, 0xE8, 0x09, 0x47, 0xD6, 0xFF, 0x8B};
const uint8_t k_code_6C6D40[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x57, 0x8B};
const uint8_t k_code_6C8820[] = {0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x14, 0x01, 0x00};
const uint8_t k_code_6C73F0[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x56, 0x57};
const uint8_t k_code_6C81A0[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x24, 0x53, 0x56};
const uint8_t k_code_6128B0[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x24, 0x8B, 0x45};
// 0.9.12: inner calls of the number update; call sites only (byte-checked as calls).
const uint8_t k_code_none[] = {0};
const OnDemand k_hooks[] = {
    {0x71D640, (void *)&processModelDetour, (void **)&o_processModel, "processLoadedModelData", nullptr},
    {0x44A310, (void *)&loadTextureDetour, (void **)&o_loadTexture, "LoadTextureFromPath", nullptr},
    {0x44A500, (void *)&textureDoneDetour, (void **)&o_textureDone, "TextureLoadCallback", nullptr},
    {0x537AA0, (void *)&packetDetour, (void **)&o_packet, "NetClient_ProcessMessage", nullptr},
    // UI. ClassicAPI already detours 0x76B2C0 (MinHook chains through its jump).
    {0x765650, (void *)&uiUpdateDetour, (void **)&o_uiUpdate, "CSimpleTop_OnLayerUpdate", k_code_765650},
    {0x76B2C0, (void *)&uiOnUpdateDetour, (void **)&o_uiOnUpdate, "CSimpleFrame_OnLayerUpdate", k_code_76B2C0},
    {0x768ED0, (void *)&uiLayoutDetour, (void **)&o_uiLayout, "CLayoutFrame_ResizePending", k_code_768ED0},
    {0x768D20, (void *)&uiResizeDetour, (void **)&o_uiResize, "CLayoutFrame_Resize", k_code_768D20},
    {0x7681B0, (void *)&uiQueueDetour, (void **)&o_uiQueue, "CLayoutFrame_QueueResize", k_code_7681B0},
    {0x7657D0, (void *)&uiRenderDetour, (void **)&o_uiRender, "CSimpleTop_OnLayerRender", k_code_7657D0},
    {0x765920, (void *)&uiBatchDetour, (void **)&o_uiBatch, "CFrameStrataLevel_BuildBatches", k_code_765920},
    // 0.9.65: frame classes overriding OnLayerUpdate (vtable slot 0x38; each calls 0x76B2C0 first).
    {0x481790, (void *)&uiClassDetour<0>, (void **)&o_uiClass[0], "CGWorldFrame_OnLayerUpdate", k_code_481790},
    {0x4EB040, (void *)&uiClassDetour<1>, (void **)&o_uiClass[1], "CGMinimapFrame_OnLayerUpdate", k_code_4EB040},
    {0x530B20, (void *)&uiClassDetour<2>, (void **)&o_uiClass[2], "OnLayerUpdate_530B20", k_code_530B20},
    {0x76D7F0, (void *)&uiClassDetour<3>, (void **)&o_uiClass[3], "CSimpleModel_OnLayerUpdate", k_code_76D7F0},
    {0x77A790, (void *)&uiClassDetour<4>, (void **)&o_uiClass[4], "OnLayerUpdate_77A790", k_code_77A790},
    {0x7833C0, (void *)&uiClassDetour<5>, (void **)&o_uiClass[5], "OnLayerUpdate_7833C0", k_code_7833C0},
    {0x786200, (void *)&uiClassDetour<6>, (void **)&o_uiClass[6], "OnLayerUpdate_786200", k_code_786200},
    {0x787140, (void *)&uiClassDetour<7>, (void **)&o_uiClass[7], "OnLayerUpdate_787140", k_code_787140},
    {0x788460, (void *)&uiClassDetour<8>, (void **)&o_uiClass[8], "OnLayerUpdate_788460", k_code_788460},
    {0x789AA0, (void *)&uiClassDetour<9>, (void **)&o_uiClass[9], "OnLayerUpdate_789AA0", k_code_789AA0},
    {0x78A2F0, (void *)&uiClassDetour<10>, (void **)&o_uiClass[10], "OnLayerUpdate_78A2F0", k_code_78A2F0},
    {0x7CB950, (void *)&uiClassDetour<11>, (void **)&o_uiClass[11], "OnLayerUpdate_7CB950", k_code_7CB950},
    // World and swap (same deferred enabling and byte checks as the UI hooks).
    {0x482D70, (void *)&worldRenderDetour, (void **)&o_worldRender, "CGWorldFrame_Render", k_code_482D70},
    // 0x482EA0 and 0x4B1460 are timed at their only call (0x482E6E, 0x48377B):
    // worldmarkers already detours 0x482EA0 with this DLL's MinHook (one hook
    // per address, so 0.9.6's prologue hook failed), and the prologue of
    // either may carry another DLL's detour, which then stays untouched.
    {0x482EA0, (void *)&worldUpdateDetour, (void **)&o_worldUpdate, "CGWorldFrame_OnWorldUpdate", k_code_482EA0,
     0x482E6E},
    {0x4B1460, (void *)&chatBubblesDetour, (void **)&o_chatBubbles, "ChatBubbles_UpdatePositions", k_code_4B1460,
     0x48377B},
    {0x58A960, (void *)&presentDetour, (void **)&o_present, "GxScenePresent", k_code_58A960},
    // Floating combat text (0.9.11): each function has one caller; the
    // render pass is reached by a tail jump (no call to redirect): prologue.
    // The pass (live count) and the add are also needed by ft_cap.
    {0x6C7900, (void *)&ftPassDetour, (void **)&o_ftPass, "WorldText_Pass", k_code_6C7900, 0x482E7A,
     NEED_COUNTING_OR_CAP},
    {0x6C6D40, (void *)&ftUpdateDetour, (void **)&o_ftUpdate, "WorldText_UpdateUnit", k_code_6C6D40, 0x6C792C},
    {0x6C8820, (void *)&ftRenderDetour, (void **)&o_ftRender, "WorldText_Render", k_code_6C8820},
    {0x6C73F0, (void *)&ftSpawnDetour, (void **)&o_ftSpawn, "WorldText_AddNumber", k_code_6C73F0, 0x6C788D,
     NEED_COUNTING_OR_CAP},
    {0x6C81A0, (void *)&ftRebuildDetour, (void **)&o_ftRebuild, "WorldText_RebuildString", k_code_6C81A0, 0x6C82D6},
    // Inside one number's update (0.9.12).
    {0x6C80B0, (void *)&ftScaleDetour, (void **)&o_ftScale, "WorldText_Scale", k_code_none, 0x6C7CF7},
    {0x6C82E0, (void *)&ftAlphaDetour, (void **)&o_ftAlpha, "WorldText_Alpha", k_code_none, 0x6C7D0A},
    {0x768320, (void *)&ftViewRectDetour, (void **)&o_ftViewRect, "WorldText_ViewRect", k_code_none, 0x6C7D58},
    {0x483EE0, (void *)&ftWorldToScreenDetour, (void **)&o_ftWorldToScreen, "WorldText_WorldToScreen", k_code_none,
     0x6C7D96},
    {0x509520, (void *)&ftScreenRectDetour, (void **)&o_ftScreenRect, "WorldText_ScreenRect", k_code_none, 0x6C7EA3},
    {0x5C2770, (void *)&ftMoveDetour, (void **)&o_ftMove, "WorldText_MoveString", k_code_none, 0x6C7EFF},
    {0x468460, (void *)&ftObjectDetour, (void **)&o_ftObject, "WorldText_UnitObject", k_code_none, 0x6C6D60},
    {0x710450, (void *)&ftHasModelDetour, (void **)&o_ftHasModel, "WorldText_UnitModel", k_code_none, 0x6C6D79},
    // ft_cap only: mark the periodic aura log's numbers.
    {0x6128B0, (void *)&ftPeriodicDamageDetour, (void **)&o_ftPeriodicDamage, "PeriodicLog_DamageNumber", k_code_none,
     0x626F47, NEED_CAP},
    {0x607140, (void *)&ftPeriodicTextDetour, (void **)&o_ftPeriodicText, "PeriodicLog_TextNumber", k_code_none,
     0x626F82, NEED_CAP},
    // 0.9.13: ft_projcache (the placer, at its call inside 0x509520) and ft_merge (the damage number's amount and spell).
    {0x509720, (void *)&ftPlaceDetour, (void **)&o_ftPlace, "WorldText_PlaceRect", k_code_none, 0x50957E, NEED_PROJ},
    {0x6128B0, (void *)&ftDamageDetour, (void **)&o_ftDamage, "DamageNumber", k_code_6128B0, 0, NEED_MERGE},
};
constexpr int HOOK_COUNT = sizeof k_hooks / sizeof k_hooks[0];
bool g_hook_on[HOOK_COUNT];
bool g_batching; // applyHooks is queuing hooks (0.9.46)
[[maybe_unused]] uint8_t g_hook_bytes[HOOK_COUNT][5]; // the target's first bytes right after we enabled it
bool g_ui_pending;                   // counting on, UI hooks waiting for the second rendered frame

#ifdef DP_TEST
bool codeMatches(const OnDemand &) { return true; }
bool sameBytes(int) { return true; }
void saveBytes(int) {}
uint8_t *siteCode(uintptr_t site) { return g_test_site_code ? g_test_site_code(site) : nullptr; }
void writeSite(uint8_t *p, const void *b, size_t n) { memcpy(p, b, n); }
#else
// The client's code, or another DLL's 5-byte jump followed by the rest of it.
bool codeMatches(const OnDemand &h) {
    if (!h.code) return true;
    const uint8_t *p = (const uint8_t *)h.target;
    if (memcmp(p, h.code, 8) == 0) return true;
    return p[0] == 0xE9 && memcmp(p + 5, h.code + 5, 3) == 0;
}
bool sameBytes(int i) { return memcmp((const void *)k_hooks[i].target, g_hook_bytes[i], 5) == 0; }
void saveBytes(int i) { memcpy(g_hook_bytes[i], (const void *)k_hooks[i].target, 5); }
uint8_t *siteCode(uintptr_t site) { return (uint8_t *)site; }
void writeSite(uint8_t *p, const void *b, size_t n) { patch_bytes((uintptr_t)p, b, n); }
#endif

// Names of the hooks that failed in the current enable pass, for the summary line.
} // namespace
char g_failed[256];
namespace {
void noteFailure(const char *name) {
    size_t n = strlen(g_failed);
    if (n + strlen(name) + 3 < sizeof g_failed) snprintf(g_failed + n, sizeof g_failed - n, "%s%s", n ? ", " : "", name);
}

void hexBytes(char *out, const uint8_t *p, int n) {
    for (int i = 0; i < n; i++) snprintf(out + 3 * i, 4, i + 1 < n ? "%02X " : "%02X", p[i]);
}

// 1.2: " in X.dll+0x..." for an address in a loaded DLL (else ""), for a log line.
const char *dllOf(uintptr_t a) {
    static char out[MAX_PATH + 32];
    HMODULE m = nullptr;
    char path[MAX_PATH];
    out[0] = 0;
    if (a && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                (LPCSTR)a, &m) &&
        GetModuleFileNameA(m, path, sizeof path)) {
        const char *b = strrchr(path, '\\');
        snprintf(out, sizeof out, " in %s+0x%X", b ? b + 1 : path, (unsigned)(a - (uintptr_t)m));
    }
    return out;
}

// Call-site hooks (callsite_core.h): redirect the one call to the function.
bool setSiteHook(int i, bool on) {
    const OnDemand &h = k_hooks[i];
    uint8_t *code = siteCode(h.site);
    if (!code) { // DP_TEST without fake bytes
        g_hook_on[i] = on;
        return true;
    }
    uintptr_t orig = (uintptr_t)*h.original;
    char bytes[16];
    hexBytes(bytes, code, 5);
    callsite::Result r = callsite::set(code, h.site, on, h.target, (uintptr_t)h.detour, &orig,
                                       [](uint8_t *p, const void *b, size_t n) { writeSite(p, b, n); });
    if (r == callsite::NOT_A_CALL) {
        LOG("framestats: %s: call site 0x%08X has %s, expected E8 call 0x%08X; not hooked", h.name,
            (unsigned)h.site, bytes, (unsigned)h.target);
        noteFailure(h.name);
        return false;
    }
    *h.original = (void *)orig;
    if (r == callsite::CHAINED)
        LOG("framestats: %s: call at 0x%08X already pointed to 0x%08X (another DLL), timed through it", h.name,
            (unsigned)h.site, (unsigned)orig);
    if (r == callsite::LEFT) {
        LOG("framestats: %s: call at 0x%08X left redirected (%s: changed on top of ours)", h.name, (unsigned)h.site,
            bytes);
        return true; // stays on: our detour must stay callable
    }
    g_hook_on[i] = on;
    return true;
}

// Another MinHook copy (ClassicAPI has one) may detour the same function on
// top of ours; disabling ours would then write back the bytes we saw before
// and silently remove that detour. Ours then stays enabled (while counting is
// off it only costs a flag test per call).
bool setHook(int i, bool on) {
    const OnDemand &h = k_hooks[i];
    if (on == g_hook_on[i]) return true;
    if (h.site) return setSiteHook(i, on);
    // 0.9.64: netrec owns the detour of 0x537AA0 and times packets through timedPacket.
    if (h.target == 0x537AA0 && g_packet_hooked) return true;
    // layoutqueue's detour on 0x7681B0 already counts (both are detours of
    // this DLL's MinHook: one hook per address).
    if (h.target == 0x7681B0 && g_queue_hooked) return true;
    if (!on && !sameBytes(i)) {
        LOG("framestats: %s left hooked (another detour was installed on top of ours)", h.name);
        return true;
    }
    if (on && !codeMatches(h)) {
        char bytes[32];
        hexBytes(bytes, (const uint8_t *)h.target, 8);
        LOG("framestats: %s @0x%08X: unexpected code %s, not hooked", h.name, (unsigned)h.target, bytes);
        noteFailure(h.name);
        return false;
    }
    if (!hook_set_enabled(h.target, h.detour, h.original, on, h.name)) { // logs the reason
        noteFailure(h.name);
        return false;
    }
    g_hook_on[i] = on;
    if (on && !g_batching) saveBytes(i); // in a batch: by applyHooks once applied
    return true;
}

bool wanted(int i, bool counting) {
    switch (k_hooks[i].need) {
    case NEED_COUNTING: return counting;
    case NEED_COUNTING_OR_CAP: return counting || g_ft_cap > 0 || g_ft_merge > 0;
    case NEED_CAP: return g_ft_cap > 0 || g_ft_merge > 0;
    case NEED_PROJ: return g_ft_projcache > 0;
    default: return g_ft_merge > 0;
    }
}

// --- World render parts (0.9.16, docs/world-render-analysis.md) --------------------------
// Each part is timed at its call(s) inside the scene 0x483460 or CWorldScene's
// render 0x681070 (only caller: 0x6701B0, from 0x48361D) through a site timer
// thunk: no signatures needed, the prologues (perf_boost's detour of 0x483460,
// worldmarkers' of 0x482EA0) are never touched. Every function holding these
// calls has one caller, so nothing outside the scene is counted. Parts are
// disjoint (0x681070 itself is not timed), so wrOther = wrScene - parts.
struct WrSite {
    uintptr_t site, target;
    Counter counter;
    const char *name;
    bool deep; // 0.9.20: only with wr_deep on (called once per map chunk)
    bool chain; // 0.9.65: another DLL's redirect of the call is timed through (not left alone)
    bool m2;    // 0.9.66: only with wr_m2 on (once per M2 draw entry; docs/m2-draw.md)
};
const WrSite k_wr[] = {
    {0x482E75, 0x483460, WR_SCENE, "Scene"},
    {0x681130, 0x685A90, WR_CULL, "Cull_Areas"},
    {0x6811B6, 0x682FA0, WR_CULL, "Cull_Chunks"},
    {0x6811FF, 0x682FA0, WR_CULL, "Cull_Chunks2"},
    {0x681292, 0x6D4810, WR_SKY, "Sky_A"},
    {0x68129F, 0x6D4810, WR_SKY, "Sky_B"},
    {0x6812AC, 0x6D4940, WR_SKY, "Sky_Box"},
    {0x6812B1, 0x684510, WR_TERRAIN, "Terrain"},
    {0x6812B6, 0x684840, WR_WMO, "MapObjects"},
    {0x6812BB, 0x6855A0, WR_LIQUID, "Liquid_World"},
    {0x4836E4, 0x6701D0, WR_LIQUID, "Liquid_PassA"},
    {0x4836FE, 0x6701D0, WR_LIQUID, "Liquid_PassB"},
    {0x6812C0, 0x683F80, WR_DOODADS, "Doodads_A"},
    {0x6812C5, 0x683DD0, WR_DOODADS, "Doodads_B"},
    {0x4836CA, 0x6701C0, WR_WORLD2, "World2"},
    {0x483679, 0x7074B0, WR_M2_ANIMATE, "M2_AdvanceTime"},
    {0x48368A, 0x707680, WR_M2_ANIMATE, "M2_Animate"},
    {0x4836A6, 0x708900, WR_MODELS, "M2_Draw0"},
    {0x4836DF, 0x708900, WR_MODELS, "M2_Draw2a"},
    {0x4836F4, 0x708900, WR_MODELS, "M2_Draw1"},
    {0x483707, 0x708900, WR_MODELS, "M2_Draw2b"},
    {0x4836E9, 0x670210, WR_WEATHER, "Weather_A"},
    {0x4836F9, 0x670210, WR_WEATHER, "Weather_B"},
    {0x483731, 0x6701E0, WR_PARTICULATES, "Particulates"},
    {0x48372C, 0x6ECB20, WR_EFFECTS, "Effects_A"},
    {0x48376A, 0x6ECA20, WR_EFFECTS, "Effects_B"},
    {0x48373B, 0x475F30, WR_TEXCACHE, "TextureCache"},
    {0x483601, 0x66FF20, WR_DAYNIGHT, "DayNight_A"},
    {0x483740, 0x6D48C0, WR_DAYNIGHT, "DayNight_B"},
    {0x48350E, 0x6CD890, WR_SCREENFX, "ScreenFx_Begin"},
    {0x48379D, 0x6CDA70, WR_SCREENFX, "ScreenFx_End"},
    // 0.9.18: the rest of the scene (docs/world-render-analysis.md) ...
    {0x483622, 0x672EF0, WR_M2_LIGHTS, "M2Lights"},
    {0x483647, 0x608CE0, WR_NAMEPLATES, "Nameplates"},
    {0x6810D3, 0x682910, WR_WORLD_PREP, "Prep_Camera"},
    {0x681120, 0x685FE0, WR_WORLD_PREP, "Prep_View1"},
    {0x681157, 0x687670, WR_WORLD_PREP, "Prep_Portals"},
    {0x6811AF, 0x685FE0, WR_WORLD_PREP, "Prep_View2"},
    {0x6811DB, 0x685FE0, WR_WORLD_PREP, "Prep_View3"},
    {0x681209, 0x680390, WR_WORLD_PREP, "Prep_Sort"},
    {0x68120E, 0x6AE640, WR_WORLD_PREP, "Prep_ChunkBuffers"},
    {0x681213, 0x68CA50, WR_WORLD_PREP, "Prep_LiquidBuffers"},
    {0x681218, 0x6A3420, WR_WORLD_PREP, "Prep_Buffers4"},
    {0x68121D, 0x6B1D30, WR_WORLD_PREP, "Prep_DetailBuffers"},
    {0x6812CA, 0x6841A0, WR_WORLD_PREP, "Prep_Matrices"},
    {0x681307, 0x67BDD0, WR_WEATHER, "Weather_Volume"},
    {0x681367, 0x523840, WR_TEX_WAIT, "TextureWait"},
    // ... and worldUpdate 0x482EA0 (call 0x482E6E), outside the scene.
    {0x483094, 0x511BC0, WU_CAMERA, "wu_Camera_A"},
    {0x4830E3, 0x4549A0, WU_CAMERA, "wu_Camera_B"},
    {0x4830F5, 0x511C50, WU_CAMERA, "wu_Camera_C"},
    {0x483100, 0x482AD0, WU_CAMERA, "wu_Camera_D"},
    {0x48310B, 0x50C860, WU_CAMERA, "wu_Camera_E"},
    {0x48322F, 0x482CA0, WU_UNITS, "wu_Units"},
    {0x48323F, 0x66FCC0, WU_WORLD, "wu_World"},
    {0x48324E, 0x61F680, WU_MODEL_LISTS, "wu_ModelLists_A"},
    {0x483253, 0x61E930, WU_MODEL_LISTS, "wu_ModelLists_B"},
    {0x483297, 0x66FD50, WU_MAP, "wu_Map"},
    // 0.9.19: inside wuMap 0x66FD50 (only caller 0x483297), nested in WU_MAP. 0x698390's
    // other callers (0x69446E, 0x694947: world loading) also reach the sites inside it.
    {0x66FE6A, 0x680BC0, WM_CAMERA, "wm_Camera"},
    {0x66FE7D, 0x66FF60, WM_LIGHT, "wm_Light"},
    {0x66FE8D, 0x698390, WM_UPDATE, "wm_Update"},
    {0x6983C2, 0x6985D0, WM_AREAS, "wm_Areas"},
    {0x698689, 0x443BD0, WM_AREA_WAIT, "wm_AreaWait"},
    {0x6986E6, 0x6C2880, WM_CHUNK_CREATE, "wm_ChunkCreate"},
    {0x6983EB, 0x698720, WM_WMO_GROUPS, "wm_WmoGroups"},
    {0x6987AA, 0x6A4A50, WM_WMO_LOAD, "wm_WmoLoad_Root"},
    {0x698886, 0x6A4A30, WM_WMO_LOAD, "wm_WmoLoad_Group"},
    {0x6983BD, 0x6B3890, WM_PASS1, "wm_Pass1"},
    {0x6983DD, 0x698C50, WM_PASS2, "wm_Pass2"},
    {0x6983E4, 0x6984F0, WM_PASS3, "wm_Pass3"},
    {0x6983F2, 0x6989E0, WM_PASS4, "wm_Pass4"},
    {0x66FEFB, 0x68E930, WM_TAIL, "wm_Tail_A"},
    {0x66FF06, 0x67BE40, WM_TAIL, "wm_Tail_B"},
    // 0.9.20: inside wmPass3 0x6984F0 -> 0x6C1F70 (per ADT area) -> 0x6AFAD0 (per map
    // chunk in the camera rectangle) and the WMO doodad loop 0x683DD0.
    {0x6C1FDF, 0x6AFAD0, WM_CHUNKS, "wm_Chunks", true},
    {0x6AFCA6, 0x6818B0, WM_CHUNK_SORT, "wm_ChunkSort", true},
    {0x6AFCE7, 0x6816F0, WM_CHUNK_WMO, "wm_ChunkWmo", true},
    {0x6AFDDA, 0x681970, WM_CHUNK_LIQUID, "wm_ChunkLiquid", true},
    {0x683EC3, 0x6D78F0, WR_DOODAD_SHADOW, "DoodadShadow"},
    // 0.9.65: uiUpdate's calls (CSimpleTop::OnLayerUpdate 0x765650, one caller 0x764340). ClassicAPI
    // redirects 0x765799 to its own code, which then calls 0x768ED0: timed through, whatever it is.
    {0x7656BA, 0x768ED0, UI_UPD_LAYOUT1, "ui_Layout1"},
    {0x765799, 0x768ED0, UI_UPD_TAIL, "ui_Tail", false, true},
    {0x7657BE, 0x7660D0, UI_UPD_FINAL, "ui_Final"},
    // 0.9.65: CGWorldFrame::OnLayerUpdate 0x481790 (the WorldFrame's vtable slot 0x38: one caller per frame).
    {0x4817A3, 0x4B1060, WF_4B1060, "wf_4B1060"},
    {0x48184A, 0x481190, WF_PICK, "wf_Pick", false, true}, // mousepick redirects it: timed through
    {0x4818A5, 0x4820F0, WF_PICK, "wf_Pick1"},
    {0x481898, 0x4828D0, WF_PICK, "wf_Pick2"},
    {0x48186E, 0x482090, WF_PICK, "wf_Pick3a"},
    {0x481880, 0x482090, WF_PICK, "wf_Pick3b"},
    {0x4818AB, 0x5143E0, WF_5143E0, "wf_5143E0"},
    {0x4818B2, 0x5143F0, WF_5143E0, "wf_5143F0"},
    {0x4818C0, 0x493230, WF_493230, "wf_493230"},
    {0x4818C5, 0x492130, WF_492130, "wf_492130"},
    {0x4818CA, 0x4923B0, WF_4923B0, "wf_4923B0"},
    {0x4818D0, 0x4ADE60, WF_4ADE60, "wf_4ADE60"},
    {0x4818D5, 0x4AA090, WF_4AA090, "wf_4AA090"},
    // 0.9.66: inside the M2 draw 0x708900 (wrModels), only with wr_m2 (docs/m2-draw.md). Every
    // site byte-checked in WoW.exe 5875. The handler sites are in 0x70B360's type switch.
    {0x708942, 0x70B0E0, MD_PREP, "md_Prep", false, false, true},
    {0x70B627, 0x70CB30, MD_BATCH, "md_Batch", false, false, true},
    {0x70B63B, 0x70D330, MD_GROUP, "md_Group", false, false, true},
    {0x70B630, 0x70CF70, MD_CUSTOM, "md_Custom1", false, false, true},
    {0x70B663, 0x70D960, MD_CUSTOM5, "md_Custom5", false, false, true},
    {0x70B651, 0x70D820, MD_RIBBONS, "md_Ribbons", false, false, true},
    {0x70B65A, 0x70D8B0, MD_PARTICLES, "md_Particles", false, false, true},
    {0x70CB9B, 0x70B740, MD_STATE_A, "md_StateA_Batch", false, false, true},
    {0x70D399, 0x70B740, MD_STATE_A, "md_StateA_Group", false, false, true},
    {0x70CA5A, 0x70B740, MD_STATE_A, "md_StateA_Other", false, false, true},
    {0x70CBA2, 0x70BAF0, MD_STATE_B, "md_StateB_Batch", false, false, true},
    {0x70D3A0, 0x70BAF0, MD_STATE_B, "md_StateB_Group", false, false, true},
    {0x70CA61, 0x70BAF0, MD_STATE_B, "md_StateB_Other", false, false, true},
    {0x70CBA9, 0x70C190, MD_STATE_C, "md_StateC_Batch", false, false, true},
    {0x70D3A7, 0x70C190, MD_STATE_C, "md_StateC_Group", false, false, true},
    {0x70CA68, 0x70C190, MD_STATE_C, "md_StateC_Other", false, false, true},
    {0x70CE0F, 0x719930, MD_BUFFERS, "md_Buf_719930", false, false, true},
    {0x70CE3F, 0x71DAB0, MD_BUFFERS, "md_Buf_71DAB0", false, false, true},
    {0x70CE72, 0x71DC80, MD_BUFFERS, "md_Buf_71DC80", false, false, true},
    {0x70D4B9, 0x71DAB0, MD_BUFFERS, "md_Buf_71DAB0g", false, false, true},
    {0x70D4CC, 0x71DC80, MD_BUFFERS, "md_Buf_71DC80g", false, false, true},
    {0x70CEEB, 0x719AC0, MD_CPU_SKIN, "md_CpuSkinA", false, false, true},
    {0x70CF03, 0x719B20, MD_CPU_SKIN, "md_CpuSkinB", false, false, true},
    {0x70CD34, 0x58B330, MD_BONE_CONSTS, "md_BonesA", false, false, true},
    {0x70CDC1, 0x58B330, MD_BONE_CONSTS, "md_BonesB", false, false, true},
    {0x70D490, 0x58B330, MD_BONE_CONSTS, "md_BonesGA", false, false, true},
    {0x70D646, 0x58B330, MD_BONE_CONSTS, "md_BonesGB", false, false, true},
    {0x70CF57, 0x58A830, MD_GX_DRAW, "md_Draw", false, false, true},
    {0x70D7FD, 0x58A830, MD_GX_DRAW, "md_DrawGroup", false, false, true},
    // CGxDeviceD3d's draw 0x5A0F50 (every draw of the frame: counted only while g_m2pass).
    {0x5A0FF9, 0x592B00, MD_GX_STREAMS, "md_Gx592B00", false, false, true},
    {0x5A1000, 0x5A1B20, MD_GX_FLUSH, "md_Gx5A1B20", false, false, true},
    {0x5A1061, 0x592C10, MD_GX_592C10, "md_Gx592C10a", false, false, true},
    {0x5A10B6, 0x592C10, MD_GX_592C10, "md_Gx592C10b", false, false, true},
    // Second split: the type 1 handler 0x70CF70 and its callback 0x672B30, the particle emitter
    // render 0x7B3D20 (counted only while g_m2pass: also called for other particles).
    {0x70D071, 0x719C20, MD_CB_LIGHT, "md_CbLight", false, false, true},
    {0x70CFC6, 0x4078E0, MD_CB_MATH, "md_CbMath0", false, false, true},
    {0x70D1E4, 0x40A2B0, MD_CB_MATH, "md_CbMath1", false, false, true},
    {0x70D22B, 0x40A2B0, MD_CB_MATH, "md_CbMath2", false, false, true},
    {0x70D272, 0x40A2B0, MD_CB_MATH, "md_CbMath3", false, false, true},
    {0x70D2BF, 0x40A2B0, MD_CB_MATH, "md_CbMath4", false, false, true},
    {0x672B48, 0x6D7480, MD_CB_WORLD, "md_CbWorld", false, false, true},
    // docs/m2-draw.md "Ground effects": inside 0x6D7480: query, vertex and index fill, draw per batch.
    {0x6D74B5, 0x6723B0, MW_QUERY, "mw_Query", false, false, true},
    {0x6AD2E0, 0x6AD330, MW_Q_OBJECTS, "mw_QObjects", false, false, true},
    {0x6AD2F5, 0x6AD4E0, MW_Q_OTHER, "mw_QOther", false, false, true},
    {0x6D76DF, 0x6D7760, MW_FILL, "mw_Fill1", false, false, true},
    {0x6D76F0, 0x6D7810, MW_FILL, "mw_Fill2", false, false, true},
    {0x6D76F7, 0x6D78A0, MW_INDEX, "mw_Index", false, false, true},
    {0x6D7720, 0x58A830, MW_DRAW, "mw_Draw", false, false, true},
    {0x7B4B59, 0x7B3D20, MP_EMITTER, "mp_Emitter", false, false, true},
    {0x7B42A3, 0x589F40, MP_STATE, "mp_Push", false, false, true},
    {0x7B44C4, 0x589F50, MP_STATE, "mp_Pop", false, false, true},
    {0x7B42B2, 0x44ACF0, MP_STATE, "mp_Texture", false, false, true},
    {0x7B42C6, 0x589E80, MP_STATE, "mp_RenderState", false, false, true},
    {0x7B431B, 0x58A140, MP_LOCK, "mp_Buffer", false, false, true},
    {0x7B4325, 0x58A080, MP_LOCK, "mp_Lock", false, false, true},
    {0x7B4407, 0x7B3A10, MP_FILL, "mp_Fill", false, false, true},
    {0x7B4413, 0x58A0A0, MP_UNLOCK, "mp_Unlock", false, false, true},
    {0x7B441C, 0x58A7C0, MP_UNLOCK, "mp_Stream", false, false, true},
    {0x7B4486, 0x58A800, MP_UNLOCK, "mp_Indices", false, false, true},
    {0x7B44BF, 0x58A830, MP_DRAW, "mp_Draw", false, false, true},
    // 0.9.66 (docs/appearance.md): appearance and create work in server message handlers.
    {0x5E283D, 0x5DEE30, AP_ITEM, "ap_Item"},
    // visibleitem_skipui redirects the three UI calls to its stubs: timed through them.
    {0x5DEE70, 0x4FCA20, AP_ITEM_UI, "ap_ItemUi1", false, true},
    {0x5DEE75, 0x4F60C0, AP_ITEM_UI, "ap_ItemUi2", false, true},
    {0x5DEE7A, 0x4C7EE0, AP_ITEM_UI, "ap_ItemUi3", false, true},
    {0x5DEF3B, 0x478BD0, AP_ITEM_COMP, "ap_ItemComp1"},
    {0x5DEF81, 0x478960, AP_ITEM_COMP, "ap_ItemComp2"},
    {0x5DEF8F, 0x60BA00, AP_ITEM_WEAPON, "ap_ItemWeapon1"},
    {0x5DF046, 0x60BA00, AP_ITEM_WEAPON, "ap_ItemWeapon2"},
    {0x5DEFEB, 0x47A310, AP_ITEM_47A310, "ap_Item47A310a"},
    {0x5DF095, 0x47A310, AP_ITEM_47A310, "ap_Item47A310b"},
    {0x5DF0CF, 0x47A310, AP_ITEM_47A310, "ap_Item47A310c"},
    {0x5DF0DE, 0x5ED700, AP_ITEM_ATTACH, "ap_ItemAttach"},
    {0x5DF0FA, 0x611CF0, AP_ITEM_RANGED, "ap_ItemRanged1"},
    {0x5DF103, 0x5FD9E0, AP_ITEM_RANGED, "ap_ItemRanged2"},
    {0x5DF119, 0x491A50, AP_ITEM_EVENT, "ap_ItemEvent"},
    {0x465D79, 0x614E90, AP_CREATE_OBJ, "ap_CreateObj"},
    {0x465D8E, 0x465330, AP_CREATE_REFRESH, "ap_CreateRefresh", false, true}, // 1.3: areacb redirects it too
    {0x465DBC, 0x5DEBE0, AP_CREATE_PLAYER, "ap_CreatePlayer"},
    {0x465DD7, 0x5FB880, AP_CREATE_UNIT, "ap_CreateUnit"},
    {0x465E1F, 0x5F7C40, AP_CREATE_OTHER, "ap_CreateGo"},
    {0x465E37, 0x5D5420, AP_CREATE_OTHER, "ap_CreateDyn"},
    {0x465E4F, 0x5D6260, AP_CREATE_OTHER, "ap_CreateCorpse"},
    {0x5DEC12, 0x609210, AP_PLAYER_INIT, "ap_PlayerInit1"},
    {0x5DEC19, 0x5E08E0, AP_PLAYER_INIT, "ap_PlayerInit2"},
    {0x5DEC7B, 0x5DEA50, AP_PLAYER_INIT, "ap_PlayerInit3"},
    {0x5FB88B, 0x60AFB0, AP_INIT_60AFB0, "ap_Init60AFB0"},
    {0x5FB956, 0x613AF0, AP_INIT_613AF0, "ap_Init613AF0"},
    {0x5FB981, 0x607800, AP_INIT_607800, "ap_Init607800"},
    {0x5FB9A4, 0x5FC310, AP_INIT_5FC310, "ap_Init5FC310"},
    {0x5FB9AB, 0x623800, AP_INIT_623800, "ap_Init623800"},
    {0x5FB9DD, 0x60B270, AP_INIT_60B270, "ap_Init60B270"},
    {0x5FBA2C, 0x614120, AP_INIT_614120, "ap_Init614120"},
    {0x5FBA33, 0x6005D0, AP_INIT_6005D0, "ap_Init6005D0"},
    {0x5FBA6B, 0x5FD9E0, AP_INIT_5FD9E0, "ap_Init5FD9E0"},
    {0x5FBA72, 0x607380, AP_INIT_607380, "ap_Init607380"},
    {0x5FBB21, 0x60C520, AP_INIT_TAIL, "ap_InitTail1"},
    {0x5FBB28, 0x606FE0, AP_INIT_TAIL, "ap_InitTail2"},
    {0x5FBB35, 0x607710, AP_INIT_TAIL, "ap_InitTail3"},
    {0x5FBB3C, 0x5FF130, AP_INIT_TAIL, "ap_InitTail4"},
    {0x5FBB43, 0x612A30, AP_INIT_TAIL, "ap_InitTail5"},
    {0x5E6C19, 0x496720, AP_GROUP_EVENTS, "ap_GroupEvent1"},
    {0x5E6CC1, 0x496720, AP_GROUP_EVENTS, "ap_GroupEvent2"},
    {0x5E6D37, 0x496720, AP_GROUP_EVENTS, "ap_GroupEvent3"},
    {0x5E6B19, 0x4E84A0, AP_GROUP_4E8, "ap_Group4E84A0"},
    {0x5E6C4A, 0x4E82D0, AP_GROUP_4E8, "ap_Group4E82D0"},
    {0x5E6C7E, 0x4E8250, AP_GROUP_4E8, "ap_Group4E8250"},
    {0x5E6E52, 0x4E86F0, AP_GROUP_4E8, "ap_Group4E86F0"},
    {0x5E6EB4, 0x4BA5F0, AP_GROUP_4BA, "ap_Group4BA5F0"},
    {0x5E6EBB, 0x4BA550, AP_GROUP_4BA, "ap_Group4BA550"},
    {0x5E6AB4, 0x491920, AP_GROUP_OTHER, "ap_Group491920"},
    {0x5E6C8F, 0x458030, AP_GROUP_OTHER, "ap_Group458030"},
    {0x5E6D2B, 0x55F080, AP_GROUP_OTHER, "ap_Group55F080"},
    {0x5E6DF7, 0x493910, AP_GROUP_OTHER, "ap_Group493910"},
    {0x4BA753, 0x496720, AP_G_EVENTS, "ap_GEvent1"},
    {0x4BA7FD, 0x496720, AP_G_EVENTS, "ap_GEvent2"},
    {0x4BA83F, 0x496720, AP_G_EVENTS, "ap_GEvent3"},
    {0x4BA564, 0x496720, AP_G_EVENTS, "ap_GEvent4"},
    {0x4BA744, 0x55F080, AP_G_55F, "ap_G55F080a"},
    {0x4BA7E3, 0x55F080, AP_G_55F, "ap_G55F080b"},
    {0x4BA9C7, 0x55F080, AP_G_55F, "ap_G55F080c"},
    {0x4BA64B, 0x55F870, AP_G_55F, "ap_G55F870"},
    {0x4BA60D, 0x4B5390, AP_G_4B5390, "ap_G4B5390"},
    {0x4BAA74, 0x60C4F0, AP_G_60C4F0, "ap_G60C4F0a"},
    {0x4BAA80, 0x60C4F0, AP_G_60C4F0, "ap_G60C4F0b"},
    {0x4BA5CB, 0x608A90, AP_G_608A90, "ap_G608A90"},
    {0x5E6D50, 0x468460, AP_G_LOOKUP, "ap_GLookup1"},
    {0x5E6DA1, 0x468460, AP_G_LOOKUP, "ap_GLookup2"},
    {0x4BAA18, 0x468460, AP_G_LOOKUP, "ap_GLookup3"},
    {0x4BAA64, 0x468460, AP_G_LOOKUP, "ap_GLookup4"},
    {0x5E6C66, 0x703E50, AP_G_703E50, "ap_G703E50", false, true} /* groupdiag: timed through */,
};
constexpr int WR_COUNT = sizeof k_wr / sizeof k_wr[0];
static_assert(WR_COUNT <= sitetimer::SLOTS, "one site timer slot per world render site");
bool g_wr_on[WR_COUNT];

// Tracy zone name of site i (core/dptracy.h): the counter's name as in /dperf wr,
// or "counter/site" (wrModels/M2_Draw0) when several sites feed that counter.
// Built once per site; Tracy keeps the pointer.
const char *wrZoneName(int i) {
    static char names[WR_COUNT][48];
    if (names[i][0]) return names[i];
    const WrSite &w = k_wr[i];
    int shared = 0;
    for (int j = 0; j < WR_COUNT; j++) shared += k_wr[j].counter == w.counter;
    if (shared > 1)
        snprintf(names[i], sizeof names[i], "%s/%s", k_counter_names[w.counter], w.name);
    else
        snprintf(names[i], sizeof names[i], "%s", k_counter_names[w.counter]);
    return names[i];
}
bool g_wr_failed[WR_COUNT]; // logged once: not retried on every counting switch
int g_wr_counters = 1;   // cfg wr_counters (0.9.17): the world render site timers, live
int g_wr_deep = 0;       // cfg wr_deep (0.9.20): also the per-chunk sites, live
int g_wr_m2 = 0;         // cfg wr_m2 (0.9.66): also the per-entry M2 draw sites, live
// 0.9.20: wmTail's particle part (also counted in wmTail).
const uintptr_t TAIL_PARTICLES_SITE = 0x66FEFB;
// 0.9.18: sampled after advance time 0x7074B0 (0x483679). 0.9.17 sampled after
// animate 0x707680 (0x48368A), which empties the list (0x707845: each model is
// unlinked, +0x44 / +0x48 cleared, 0x7192B0), so it always read 0.
const uintptr_t M2_COUNT_SITE = 0x483679;

// 0.9.19: the doodad lists 0x683F80 / 0x683DD0 walk, sampled when map objects
// 0x684840 (0x6812B6) return, right before them (0x6812BB liquid in between).
const uintptr_t DOODAD_COUNT_SITE = 0x6812B6;
const uintptr_t DOODAD_WMO_SITE = 0x6812C5;

#ifdef DP_TEST
uint32_t g_test_m2_models, g_test_doodads, g_test_doodads_wmo;
uint32_t m2SceneModels() { return g_test_m2_models; }
uint32_t doodadsAdt() { return g_test_doodads; }
uint32_t doodadsWmo() { return g_test_doodads_wmo; }
#else
// The world's M2 scene [0xC7B298]: models from [scene + 0x20], next at +0x48
// (the list 0x7074B0 and 0x707680 walk: the models queued for this frame).
uint32_t m2SceneModels() {
    uint32_t scene = *(const uint32_t *)0xC7B298, n = 0;
    if (!scene) return 0;
    for (uint32_t m = *(const uint32_t *)(uintptr_t)(scene + 0x20); m && n < 100000; n++)
        m = *(const uint32_t *)(uintptr_t)(m + 0x48);
    return n;
}
// A client TSList: head at `head`, link offset at `off`, next = [node + off + 4];
// ends at 0 or a tagged (odd) value. 0x683F80 walks [0xC7CAEC] (off [0xC7CAE4]):
// ADT doodads; 0x683DD0 shows [0xC7CB10] (off [0xC7CB08]): WMO doodads.
uint32_t tsListCount(uintptr_t head, uintptr_t off) {
    uint32_t o = *(const uint32_t *)off, n = 0;
    for (uint32_t m = *(const uint32_t *)head; m && !(m & 1) && n < 100000; n++)
        m = *(const uint32_t *)(uintptr_t)(m + o + 4);
    return n;
}
uint32_t doodadsAdt() { return tsListCount(0xC7CAEC, 0xC7CAE4); }
uint32_t doodadsWmo() { return tsListCount(0xC7CB10, 0xC7CB08); }
#endif

void wrDone(int slot, int64_t ticks) {
    if (!g_counting || slot < 0 || slot >= WR_COUNT) return;
    const Counter c = k_wr[slot].counter;
    // 0.9.66: the Gx draw internals run for every draw of the frame; only the M2 pass's count.
    if (((c >= MD_GX_STREAMS && c <= MD_GX_592C10) || (c >= MD_CB_WORLD && c <= MP_DRAW) ||
         (c >= MW_QUERY && c <= MW_DRAW)) &&
        !g_m2pass)
        return;
    Slot &s = g_cur.c[c];
    s.calls++;
    s.ticks += ticks;
    if (k_wr[slot].site == M2_COUNT_SITE) s.bytes = m2SceneModels(); // gauge: models queued this frame
    else if (k_wr[slot].site == DOODAD_COUNT_SITE) { // gauges: doodads about to be queued
        g_cur.c[WR_DOODADS].bytes = doodadsAdt();
        g_cur.c[WR_DOODADS_WMO].bytes = doodadsWmo();
    } else if (k_wr[slot].site == DOODAD_WMO_SITE || k_wr[slot].site == TAIL_PARTICLES_SITE) {
        // Also its own part: wrDoodadsWmo of wrDoodads, wmTailParticles of wmTail.
        Slot &d = g_cur.c[k_wr[slot].site == DOODAD_WMO_SITE ? WR_DOODADS_WMO : WM_TAIL_PARTICLES];
        d.calls++;
        d.ticks += ticks;
    }
}

bool setWrSite(int i, bool on) {
    if (on == g_wr_on[i]) return true;
    const WrSite &w = k_wr[i];
    char name[48];
    snprintf(name, sizeof name, "wr%s", w.name);
    if (on && g_wr_failed[i]) return false; // logged when it failed
    if (on && sitetimer::cut(i)) return true; // 1.2: never chained again after a cycle (logged then)
    uint8_t *code = siteCode(w.site);
    if (!code) { // DP_TEST without fake bytes
        g_wr_on[i] = on;
        return true;
    }
    uintptr_t orig = sitetimer::target(i), thunk = sitetimer::thunk(i);
    // 0.9.17: a site another DLL changed (call to elsewhere, jmp, anything but
    // the client's call or ours) is left alone: that DLL may rely on it.
    if (on && !w.chain && code[0] == 0xE8 && callsite::callTarget(code, w.site) != w.target &&
        callsite::callTarget(code, w.site) != thunk) {
        LOG("framestats: %s: call at 0x%08X points to 0x%08X, not 0x%08X (changed by another DLL); not hooked", name,
            (unsigned)w.site, (unsigned)callsite::callTarget(code, w.site), (unsigned)w.target);
        g_wr_failed[i] = true;
        return false;
    }
    if (on && dptracy::on()) sitetimer::setName(i, wrZoneName(i)); // Tracy zone name
    if (on && w.chain) sitetimer::setSite(i, code, w.site, w.target); // 1.2: cycle guard (sitetimer.h)
    // The thunk's target must be valid before the call points to it.
    if (on && code[0] == 0xE8 && callsite::callTarget(code, w.site) != thunk)
        sitetimer::setTarget(i, callsite::callTarget(code, w.site));
    char bytes[16];
    hexBytes(bytes, code, 5);
    callsite::Result r = callsite::set(code, w.site, on, w.target, thunk, &orig,
                                       [](uint8_t *p, const void *b, size_t n) { writeSite(p, b, n); });
    if (r == callsite::NOT_A_CALL) {
        LOG("framestats: %s: call site 0x%08X has %s, expected E8 call 0x%08X; not hooked", name, (unsigned)w.site,
            bytes, (unsigned)w.target);
        g_wr_failed[i] = true;
        return false;
    }
    if (on) sitetimer::setTarget(i, orig); // what callsite::set saw (same as above)
    if (r == callsite::CHAINED)
        LOG("framestats: %s: call at 0x%08X already pointed to 0x%08X (another DLL), timed through it", name,
            (unsigned)w.site, (unsigned)orig);
    if (r == callsite::LEFT) {
        LOG("framestats: %s: call at 0x%08X left redirected (%s: changed on top of ours)", name, (unsigned)w.site, bytes);
        return true; // stays on: the thunk passes through while counting is off
    }
    g_wr_on[i] = on;
    return true;
}

// Puts every hook in its wanted state. Hooks with code bytes (UI, world, ft)
// and the world render sites wait for the second rendered frame
// (allow_deferred false): g_ui_pending.
bool applyHooks(bool counting, bool allow_deferred) {
    bool ok = true;
    bool pend = false;
    // 0.9.46: one batch, one thread freeze (core.cpp); the bytes of hooks
    // switched on are saved once the batch is applied.
    bool was_on[HOOK_COUNT];
    memcpy(was_on, g_hook_on, sizeof was_on);
    g_batching = true;
    hooks_batch_begin();
    for (int i = 0; i < HOOK_COUNT; i++) {
        bool w = wanted(i, counting);
        if (w && k_hooks[i].code && !allow_deferred) {
            pend |= !g_hook_on[i];
            continue;
        }
        ok &= setHook(i, w);
    }
    g_batching = false;
    if (!hooks_batch_end()) {
        ok = false;
        noteFailure("(queued hooks)");
    }
    for (int i = 0; i < HOOK_COUNT; i++)
        if (g_hook_on[i] && !was_on[i]) saveBytes(i);
    const bool wr = counting && g_wr_counters; // 0.9.17: wr_counters off = no world render site touched
    sitetimer::setDone(&wrDone);
    sitetimer::setThread(g_main_tid);
    for (int i = 0; i < WR_COUNT; i++) {
        const bool want = wr && (!k_wr[i].deep || g_wr_deep) && (!k_wr[i].m2 || g_wr_m2);
        if (want && !allow_deferred) {
            pend |= !g_wr_on[i] && !g_wr_failed[i];
            continue;
        }
        setWrSite(i, want); // a failed site is logged on its own and never fails the other hooks
    }
    sitetimer::setTiming(wr && g_main_tid);
    g_ui_pending = pend;
    return ok;
}

bool enableUiHooks() {
    g_failed[0] = 0;
    bool ok = applyHooks(g_counting, true);
    if (!ok) LOG("framestats: some UI hooks failed: %s (reasons above)", g_failed);
    return ok;
}

void resetStats() {
    memset(&g_cur, 0, sizeof g_cur);
    g_cur_ops.clear();
    memset(&g_last, 0, sizeof g_last);
    memset(&g_worst, 0, sizeof g_worst);
    memset(&g_total, 0, sizeof g_total);
    g_frames = 0;
}

bool setCounting(bool on) {
    if (on == g_counting) return true;
    if (on) resetStats();
    g_failed[0] = 0;
    bool defer_ui = on && !g_main_tid; // at load: no frame rendered yet (see onFrameEnd)
    bool ok = applyHooks(on, g_main_tid != 0);
    g_counting = on; // even if a hook failed: the other counters still work
    LOG("framestats: counting %s%s%s%s%s", on ? "on" : "off", ok ? "" : " (failed: ", ok ? "" : g_failed, ok ? "" : ")",
        defer_ui ? " (UI counters from the first frame)" : "");
    return ok;
}

} // namespace

bool applyFtHooks() { return applyHooks(g_counting, g_main_tid != 0); }

namespace {

// --- Lua API ------------------------------------------------------------------------

using lua::argOn;

using timing::ms;

using lua::setField;

void fillTable(lua_State L, int t, const Frame &f) {
    setField(L, t, "frameMs", ms(f.ticks));
    for (int i = 0; i < COUNTER_COUNT; i++) {
        setField(L, t, g_keys[i][0], ms(f.c[i].ticks));
        setField(L, t, g_keys[i][1], (double)f.c[i].calls);
        setField(L, t, g_keys[i][2], (double)f.c[i].bytes);
    }
    // 0.9.6-0.9.7 name of chatBubbles (PerfLog 1.13.0 reads it): same data.
    const Slot &b = f.c[CHAT_BUBBLES];
    setField(L, t, "worldPlatesMs", ms(b.ticks));
    setField(L, t, "worldPlatesCalls", (double)b.calls);
    setField(L, t, "worldPlatesBytes", (double)b.bytes);
}

int __fastcall luaFrameStats(lua_State L) {
    if (lua::gettop(L) >= 1 && lua::type(L, 1) != lua::TNIL) setCounting(argOn(L, 1));
    if (g_counting) lua::pushnumber(L, 1);
    else lua::pushnil(L);
    return 1;
}

int __fastcall luaGetFrameStats(lua_State L) {
    if (lua::type(L, 1) == lua::TTABLE) fillTable(L, 1, g_last);
    if (lua::type(L, 2) == lua::TTABLE) fillTable(L, 2, g_worst);
    if (lua::type(L, 3) == lua::TTABLE) {
        fillTable(L, 3, g_total);
        setField(L, 3, "frames", g_frames);
    }
    lua::pushnumber(L, g_frames);
    return 1;
}

int __fastcall luaResetFrameStats(lua_State L) {
    resetStats();
    return 0;
}

#ifndef DP_TEST
// DucielPerf_GetSystemStats([t]) -> t (0.9.38): context for GPU waits, sampled at most once a second.
//   wowClients  processes with a WoW game window (this one included)
//   foreground  1 if this client's window is the foreground window
//   minimized   1 if it is minimized
//   gpuTimer    1 GPU timestamps working, 0 not available, -1 not tried yet (frame counters off)
//   gpuLastMs   last GPU frame time measured (ms); gpuMeasured, gpuDisjoint, gpuSkipped: frame counts
int __fastcall luaGetSystemStats(lua_State L) {
    lua::statsTable(L);
    const gputimer::SystemStats &s = gputimer::systemStats();
    auto put = [&](const char *k, double v) {
        lua::pushstring(L, k);
        lua::pushnumber(L, v);
        lua::settable(L, 1);
    };
    put("wowClients", s.wowClients);
    put("foreground", s.foreground);
    put("minimized", s.minimized);
    put("gpuTimer", gputimer::support());
    put("gpuLastMs", gputimer::lastMs());
    put("gpuMeasured", (double)gputimer::measured());
    put("gpuDisjoint", (double)gputimer::disjointFrames());
    put("gpuSkipped", (double)gputimer::skippedFrames());
    return 1;
}
#endif

int __fastcall luaWatchdog(lua_State L) {
    int n = lua::gettop(L);
    if (n >= 1 && lua::type(L, 1) != lua::TNIL) {
        uint32_t thr = wd::threshold();
        if (n >= 2 && lua::isnumber(L, 2)) thr = (uint32_t)lua::tonumber(L, 2);
        wd::setEnabled(argOn(L, 1), thr);
    }
    if (wd::enabled()) lua::pushnumber(L, 1);
    else lua::pushnil(L);
    lua::pushnumber(L, wd::threshold());
    lua::pushnumber(L, wd::reportCount());
    return 3;
}

// --- Garbage collector -----------------------------------------------------------------
// global_State (L+0x10): +0x24 GCthreshold, +0x28 totalbytes (both bytes).

struct GcStats {
    uint32_t cycles;
    int64_t total_ticks, last_ticks, max_ticks;
    uint64_t total_freed, last_freed;
};
GcStats g_gc;

// GC deferral during combat (see gc::collect). Main thread only.
constexpr uint32_t DEFER_STEP = 2u << 20; // re-check every 2 MB of allocations
bool g_defer_on = true;                   // gcdefer=0 / DucielPerf_GCDefer(0) switches it off
uint32_t g_defer_cap = 128u << 20;        // gcdefer_mb: most memory growth allowed while deferring
bool g_in_combat;                         // in combat, or less than the grace delay since it ended
int64_t g_combat_flag_off;                // when the player's in-combat flag dropped (0 = flag set / not in combat)
bool g_deferring;                         // at least one collection skipped in this fight
uint32_t g_defer_start_mem;               // Lua memory at the first skipped collection
uint32_t g_defer_g;                       // global_State of the skipped collections (see liveGlobal)
uint32_t g_deferred, g_deferred_fights, g_defer_cap_hits;
uint32_t g_defer_peak_extra;              // largest growth while deferring (bytes)

// GC deferral while the client loads addons and SavedVariables (login, /reload):
// see gc::collect and gcLoadBegin. Main thread only.
constexpr uint32_t LOAD_STEP = 8u << 20;  // re-check every 8 MB of allocations
uint32_t g_load_cap = 384u << 20;         // gcload_mb: most memory growth before collecting anyway
bool g_load_on = true;                    // gcload=0 switches it off
bool g_loading;                           // between Player_LoadScriptFunctions and the first in-world frame
int64_t g_wl_t0;                          // 1.0: the world load in progress started here (0: none)
double g_wl_last_ms;                      // 1.0: the last one's length (lastWorldLoadMs)
int64_t g_load_start;                     // when loading began (for the safety timeout)
uint32_t g_load_g;                        // global_State of the skipped collections (0: none skipped yet)
uint32_t g_load_start_mem;                // Lua memory at the first skip (or after a cap hit)
uint32_t g_load_skipped, g_load_extra;    // this load: skipped collections, largest growth (bytes)
bool g_load_log_pending;                  // log the summary after the end-of-loading collection
uint32_t g_load_deferred, g_load_cap_hits, g_load_timeouts;
uint32_t g_load_peak_extra;               // largest growth while loading, all loads (bytes)

// The client ends the game when the Lua heap passes 500 MB ("The user interface is using more
// than 500MB of memory"). Deferral never lets the heap past MEM_CEILING, whatever gcdefer_mb /
// gcload_mb say: a big UI heap + gcdefer_mb=512 reached the limit in replay benchmarks (one long
// fight over several in-session runs, combat never ending in between). After a collection the
// stock threshold (twice the live heap) is held below it too.
constexpr uint32_t MEM_CEILING = 400u << 20;
uint32_t g_ceiling_hits;
bool g_force_collect;                     // gc::collectSoon: the next check collects, deferral or not
uint32_t g_last_g;                        // global_State of the last collection check

// 1.0 fix (crash leaving a replay, 4 Dec 2026): the state pointers above outlive their
// Lua state. Leaving a replay logs out; the logout lua_close()s the in-game state
// (0x491236 -> 0x703BA6) and its memory goes back to the heap. gcdefer was deferring (the
// replayed raid fight), so 5 s later (the grace delay) updateCombat wrote GCthreshold = 0
// through the freed lua_State: its +0x10 held 1.0f by then, ACCESS_VIOLATION writing
// 0x3F800024. A /reload in combat wrote into freed memory the same way when the fight ended.
// Now the global_State is kept, not the lua_State (collections can also run on a
// coroutine's lua_State, which the collector frees), and it is used only while it is still
// the client's.
#ifdef DP_TEST
} // namespace
volatile uint32_t g_test_game_L;          // stands in for the client's lua_State* (addr::LUA_STATE)
namespace {
uint32_t gameLuaState() { return g_test_game_L; }
#else
uint32_t gameLuaState() { return rd<uint32_t>(addr::LUA_STATE); }
#endif

// global_State of the client's current Lua state; 0 between a lua_close and the next state.
uint32_t gameGlobal() {
    uint32_t L = gameLuaState();
    return L ? *(uint32_t *)(uintptr_t)(L + 0x10) : 0;
}

// `g` when it is still the client's global_State; otherwise 0, and `g` is dropped (its
// state was closed: logout, /reload, back to the login screen). `who`: logged then.
uint32_t liveGlobal(uint32_t &g, const char *who = nullptr) {
    if (g && g != gameGlobal()) {
        if (who)
            LOG("%s: the Lua state of the skipped collections was closed (logout or /reload): nothing left to collect",
                who);
        g = 0;
    }
    return g;
}

#ifdef DP_TEST
} // namespace
volatile bool g_test_in_combat;
volatile uint32_t g_test_grace_ms = 5000;
volatile bool g_test_in_world = true;
volatile uint32_t g_test_load_timeout_ms = 60000;
namespace {
bool playerInCombat() { return g_test_in_combat; }
uint32_t combatGraceMs() { return g_test_grace_ms; }
bool inWorld() { return g_test_in_world; }
uint32_t loadTimeoutMs() { return g_test_load_timeout_ms; }
#else
bool inWorld() { return wow::isInGame(); }
// Loading never lasts this long: never stay stuck deferring.
uint32_t loadTimeoutMs() { return 60000; }
// Combat counts as ongoing for this long after the in-combat flag drops, so a
// flag that drops for a moment (Feign Death, Vanish, a dead player released
// and rezzed, a flag that flickers between pulls) neither collects at once
// nor lets a normal collection through mid-fight.
uint32_t combatGraceMs() { return 5000; }
// UNIT_FIELD_FLAGS (descriptor + 0x2E * 4) & UNIT_FLAG_IN_COMBAT (0x80000).
bool unitInCombat(uint32_t obj) {
    uint32_t desc = wow::getDescriptor(obj);
    return desc && (rd<uint32_t>(desc + 0xB8) & 0x80000) != 0;
}
// 0.9.65 (gcdefer_group, default on): the fight goes on while anyone of the party or raid
// in range is in combat, not only the player. A player out of combat mid-fight (a kill of
// its target, a dead or idle healer: BWL Firemaw, 2026-11-26, the player's flag dropped 22 s
// before the raid's) let the whole deferred collection through mid-fight: 65-71 ms.
bool g_defer_group = true;
bool playerInCombat() {
    if (!wow::isInGame()) return false;
    if (unitInCombat(wow::getLocalPlayer())) return true;
    if (!g_defer_group) return false;
    for (int i = 0; i < 4; i++) {
        uint64_t m = wow::readGUID(addr::PARTY_MEMBER_GUIDS + i * 8);
        if (m && unitInCombat(wow::getObjectByGUID(m))) return true;
    }
    uint32_t count = rd<uint32_t>(addr::RAID_ROSTER_COUNT);
    for (uint32_t j = 0; j < count && j < 40; j++) {
        uint32_t e = rd<uint32_t>(addr::RAID_ROSTER_ARRAY + j * 4);
        if (e && wow::isValidPtr(e) && unitInCombat(wow::getObjectByGUID(wow::readGUID(e)))) return true;
    }
    return false;
}
#endif

// Called at frame end: track combat; when a fight with skipped collections
// ends (flag off for the whole grace delay), make the next allocation collect
// (threshold = 0).
void updateCombat() {
    bool flag = g_defer_on && playerInCombat();
    bool c = flag;
    if (flag || !g_defer_on || !g_in_combat) {
        g_combat_flag_off = 0;
    } else {
        int64_t t = now();
        if (!g_combat_flag_off) g_combat_flag_off = t;
        if (ms(t - g_combat_flag_off) < (double)combatGraceMs()) c = true; // still within the grace delay
        else g_combat_flag_off = 0;
    }
    if (c == g_in_combat) return;
    g_in_combat = c;
    if (!c && g_deferring) {
        g_deferring = false;
        if (uint32_t g = liveGlobal(g_defer_g, "gcdefer"))
            *(uint32_t *)(uintptr_t)(g + 0x24) = 0; // GCthreshold: collect at the next check
    }
}

gc::CollectFn o_collect;
#ifdef DP_TEST
} // namespace
gc::CollectFn g_test_collect; // stands in for the client's luaC_collectgarbage (no hook in the tests)
namespace {
gc::CollectFn clientCollect() { return g_test_collect; }
#else
gc::CollectFn clientCollect() { return o_collect; }
#endif
int g_collect_depth;   // > 0 while a collection runs (gc::collect)
bool g_load_final_now; // the load's final collection ran in endLoading, before the first world frame showed

// 1.2: the load's final collection at once, from the first in-world frame's end (SceneEnd,
// before that frame is presented: the loading screen still shows). Before, endLoading set the
// threshold to 0 and the collection came at the next allocation check, in the world: a
// separate ~200 ms hitch 0-1 s after "UI load" (43 in the week of 7-13 Dec 2026).
// Only when it is the safe point the client's own checks use: the client's state, of this
// load, no collection running (no reentry), no Lua function on its stack (L->ci == base_ci:
// SceneEnd is reached from the main loop, not from a script), the GC enabled (L+0x60).
// Otherwise false, and the next check collects as before.
bool collectLoadNow(uint32_t g) {
    uint32_t L = gameLuaState();
    gc::CollectFn fn = clientCollect();
    if (!fn || !L || g_collect_depth) return false;
    if (*(uint32_t *)(uintptr_t)(L + 0x10) != g || *(uint32_t *)(uintptr_t)(L + 0x60) == 0) return false;
    if (*(uint32_t *)(uintptr_t)(L + 0x14) != *(uint32_t *)(uintptr_t)(L + 0x28)) return false; // ci != base_ci
    g_load_final_now = true;
    gc::collect(L, fn); // in a fight (a /reload in combat), gcdefer may defer it, as it did the next check
    if (g_load_log_pending) g_load_final_now = false; // deferred: it comes later, at a check
    return true;
}

// Loading is over (first in-world frame, timeout or switched off): when
// collections were skipped, collect once: at once when `now` and it is safe
// (collectLoadNow), otherwise at the next allocation check.
void endLoading(const char *why, bool now = false) {
    if (!g_loading) return;
    g_loading = false;
    uint32_t g = liveGlobal(g_load_g, "gcload");
    if (g_load_skipped && g) {
        g_load_log_pending = true;
        if (!now || !collectLoadNow(g))
            *(uint32_t *)(uintptr_t)(g + 0x24) = 0; // GCthreshold: collect at the next check
    } else if (!g_load_skipped) {
        LOG("gcload: no collection skipped (%s)", why);
    } // else: skipped in a state closed since (liveGlobal logged it)
    if (strcmp(why, "loaded") != 0) LOG("gcload: loading ended by %s", why);
}

// Baseline of the previous DucielPerf_GetGCStats call (for allocatedSinceLastCall).
uint32_t g_prev_g, g_prev_mem;
uint64_t g_prev_freed;

void __fastcall collectDetour(uint32_t L) { gc::collect(L, o_collect); }

bool gCounters(uint32_t g, uint32_t *mem, uint32_t *threshold) {
    if (!g) return false;
    *threshold = *(uint32_t *)(uintptr_t)(g + 0x24);
    *mem = *(uint32_t *)(uintptr_t)(g + 0x28);
    return true;
}
bool gcCounters(uint32_t L, uint32_t *mem, uint32_t *threshold) {
    return gCounters(L ? *(uint32_t *)(uintptr_t)(L + 0x10) : 0, mem, threshold);
}

int __fastcall luaGetGCStats(lua_State L) {
    uint32_t mem = 0, threshold = 0, g = *(uint32_t *)(uintptr_t)((uint32_t)L + 0x10);
    gcCounters((uint32_t)L, &mem, &threshold);
    // Allocated = memory growth + what the collector freed in between. A new
    // Lua state (/reload) or the first call starts a new baseline.
    double allocated = 0;
    if (g == g_prev_g) allocated = (double)mem - (double)g_prev_mem + (double)(g_gc.total_freed - g_prev_freed);
    if (allocated < 0) allocated = 0;
    g_prev_g = g;
    g_prev_mem = mem;
    g_prev_freed = g_gc.total_freed;
    if (lua::type(L, 1) == lua::TTABLE) {
        setField(L, 1, "cycles", g_gc.cycles);
        setField(L, 1, "totalMs", ms(g_gc.total_ticks));
        setField(L, 1, "lastMs", ms(g_gc.last_ticks));
        setField(L, 1, "maxMs", ms(g_gc.max_ticks));
        setField(L, 1, "lastFreed", (double)g_gc.last_freed);
        setField(L, 1, "totalFreed", (double)g_gc.total_freed);
        setField(L, 1, "allocatedSinceLastCall", allocated);
        setField(L, 1, "memory", mem);
        setField(L, 1, "threshold", threshold);
        setField(L, 1, "deferOn", g_defer_on ? 1 : 0);
        setField(L, 1, "deferring", g_deferring ? 1 : 0);
        setField(L, 1, "deferred", g_deferred);
        setField(L, 1, "deferredFights", g_deferred_fights);
        setField(L, 1, "deferCapHits", g_defer_cap_hits);
        setField(L, 1, "deferPeakExtra", g_defer_peak_extra);
        setField(L, 1, "loadOn", g_load_on ? 1 : 0);
        setField(L, 1, "loading", g_loading ? 1 : 0);
        setField(L, 1, "loadDeferred", g_load_deferred);
        setField(L, 1, "loadCapHits", g_load_cap_hits);
        setField(L, 1, "loadTimeouts", g_load_timeouts);
        setField(L, 1, "loadPeakExtra", g_load_peak_extra);
        setField(L, 1, "loadCapMb", (double)(g_load_cap >> 20));
        setField(L, 1, "ceilingHits", g_ceiling_hits);
        setField(L, 1, "ceilingMb", (double)(MEM_CEILING >> 20));
    }
    lua::pushnumber(L, g_gc.cycles);
    lua::pushnumber(L, ms(g_gc.total_ticks));
    return 2;
}

int __fastcall luaGCDefer(lua_State L) {
    if (lua::gettop(L) >= 1 && lua::type(L, 1) != lua::TNIL) setGcDefer(argOn(L, 1));
    if (g_defer_on) lua::pushnumber(L, 1);
    else lua::pushnil(L);
    return 1;
}

// --- Config file ----------------------------------------------------------------------

void readConfig() {
    bool counting = config_int("framestats", 0) != 0;
    bool watchdog = config_int("watchdog", 0) != 0;
    uint32_t watchdog_ms = (uint32_t)config_int("watchdog_ms", 0);
    // 0.9.20: read here, before the hooks go in (0.9.17-0.9.19 started with wr_counters
    // on whatever the file said; the setting only applied when changed in game).
    g_wr_counters = config_int("wr_counters", g_wr_counters) != 0;
    g_wr_deep = config_int("wr_deep", g_wr_deep) != 0;
    g_wr_m2 = config_int("wr_m2", g_wr_m2) != 0;
    LOG("framestats: ducielperf.cfg framestats=%d watchdog=%d watchdog_ms=%u", counting, watchdog, watchdog_ms);
    applyConfig(counting, watchdog, watchdog_ms);
}

} // namespace

void end(Counter c, int64_t t0, uint64_t bytes) {
    if (!t0) return;
    if (dptracy::on()) dptracy::counterEnd(c, t0); // the zone of begin(c), if any
    Slot &s = g_cur.c[c];
    s.calls++;
    s.bytes += bytes;
    s.ticks += now() - t0;
}

void add(Counter c, uint32_t calls, uint64_t bytes, int64_t t0) {
    if (!g_counting || timing::threadId() != g_main_tid) return;
    Slot &s = g_cur.c[c];
    s.calls += calls;
    s.bytes += bytes;
    if (t0) s.ticks += now() - t0;
}

void onFrameEnd() {
    int64_t t = now();
    if (!g_main_tid) {
        wd::captureMainThread();
        InterlockedExchange64((volatile LONG64 *)&g_frame_start, t);
        g_main_tid = timing::threadId();
        return;
    }
    if (timing::threadId() != g_main_tid) return;
    // 1.2: the first in-world frame after a UI load: the load's final collection runs here,
    // before this frame is presented (see collectLoadNow), and counts in this (loading) frame.
    [[maybe_unused]] const bool was_loading = g_loading; // slowperiod (not in the tests)
    if (g_loading && inWorld() && ms(t - g_load_start) < (double)loadTimeoutMs()) {
        endLoading("loaded", true);
        t = now();
    }
    int64_t start = g_frame_start;
    g_cur.ticks = t - start;
    capianim::onFrameEnd(); // gauges of ClassicAPI's group map
    {   // Derived: the UI's own render work, without the world it draws.
        Slot &d = g_cur.c[UI_DRAW];
        const Slot &r = g_cur.c[UI_RENDER], &w = g_cur.c[WORLD_RENDER];
        d.calls = r.calls;
        d.bytes = 0;
        d.ticks = r.ticks > w.ticks ? r.ticks - w.ticks : 0;
    }
    {   // Derived (0.9.16): the scene's time outside the timed parts.
        Slot &o = g_cur.c[WR_OTHER];
        const Slot &s = g_cur.c[WR_SCENE];
        int64_t parts = 0;
        for (int i = WR_CULL; i < WR_OTHER; i++) parts += g_cur.c[i].ticks;
        for (int i = WR_M2_LIGHTS; i <= WR_TEX_WAIT; i++) parts += g_cur.c[i].ticks; // 0.9.18
        parts += g_cur.c[CHAT_BUBBLES].ticks; // 0.9.18: its call 0x48377B is in the scene
        o.calls = s.calls;
        o.bytes = 0;
        o.ticks = s.ticks > parts ? s.ticks - parts : 0;
    }
    {   // Derived (0.9.18): worldUpdate's time outside its timed parts (only when they are timed).
        Slot &o = g_cur.c[WU_OTHER];
        const Slot &u = g_cur.c[WORLD_UPDATE];
        int64_t parts = 0;
        uint32_t n = 0;
        for (int i = WU_CAMERA; i < WU_OTHER; i++) parts += g_cur.c[i].ticks, n += g_cur.c[i].calls;
        parts += g_cur.c[WU_MODELS].ticks, n += g_cur.c[WU_MODELS].calls; // 0.9.64
        o.calls = n ? u.calls : 0;
        o.bytes = 0;
        o.ticks = n && u.ticks > parts ? u.ticks - parts : 0;
    }
    {   // Derived (0.9.65): uiUpdate outside its timed calls (frame deletion + the per-frame update loop).
        Slot &o = g_cur.c[UI_UPD_LOOP];
        const Slot &u = g_cur.c[UI_UPDATE];
        int64_t parts = g_cur.c[UI_UPD_LAYOUT1].ticks + g_cur.c[UI_UPD_TAIL].ticks + g_cur.c[UI_UPD_FINAL].ticks;
        bool timed = g_cur.c[UI_UPD_LAYOUT1].calls || g_cur.c[UI_UPD_TAIL].calls;
        o.calls = timed ? u.calls : 0;
        o.bytes = 0;
        o.ticks = timed && u.ticks > parts ? u.ticks - parts : 0;
    }
    g_frame_note[0] = 0;
    if (g_frame_observer && g_counting) g_frame_observer(g_cur, g_cur_ops); // 0.9.65: benchmark spikes
    static uint32_t s_cuts_logged;
    if (sitetimer::cuts() != s_cuts_logged) { // 1.2: cycles cut by the site timer (sitetimer.h, setSite)
        s_cuts_logged = sitetimer::cuts();
        static bool cut_logged[WR_COUNT];
        for (int i = 0; i < WR_COUNT; i++)
            if (sitetimer::cut(i) && !cut_logged[i]) {
                cut_logged[i] = true;
                LOG("framestats: wr%s: call at 0x%08X taken back by another DLL (0x%08X%s) that now calls our timer: "
                    "calling the client's 0x%08X after it (no loop)",
                    k_wr[i].name, (unsigned)k_wr[i].site, (unsigned)sitetimer::cutFrom(i), dllOf(sitetimer::cutFrom(i)),
                    (unsigned)k_wr[i].target);
            }
    }
    if (sitetimer::depth() != 0) { // a timed call never returned through the exit stub (should not happen)
        static bool logged;
        if (!logged) LOG("framestats: site timer depth %d at frame end", sitetimer::depth());
        logged = true;
    }
    const bool slow = wd::enabled() && ms(g_cur.ticks) >= (double)wd::threshold();
    allocstats::frameEnd(slow, start, t); // 1.0.1: keeps this frame's allocations for the report, or drops them
    if (slow) {
        g_slow_frame = g_cur;
        g_slow_ops = g_cur_ops;
        memcpy(g_slow_note, g_frame_note, sizeof g_slow_note);
        g_slow_frame_start = start;
        MemoryBarrier();
        g_slow_frame_seq = g_slow_frame_seq + 1;
    }
#ifndef DP_TEST
    {   // 0.9.29: slow periods (long low-FPS stretches) in the info log.
        double parts[slowperiod::PART_COUNT];
        if (g_counting) {
            parts[slowperiod::WORLD_UPDATE] = ms(g_cur.c[WORLD_UPDATE].ticks);
            parts[slowperiod::WORLD_RENDER] = ms(g_cur.c[WORLD_RENDER].ticks);
            parts[slowperiod::PRESENT] = ms(g_cur.c[PRESENT].ticks);
            parts[slowperiod::LUA_ONUPDATE] = ms(g_cur.c[UI_ONUPDATE].ticks);
            parts[slowperiod::PACKET] = ms(g_cur.c[PACKET].ticks);
            parts[slowperiod::GC] = ms(g_cur.c[GC].ticks);
            parts[slowperiod::UI_RENDER] = ms(g_cur.c[UI_RENDER].ticks);
            parts[slowperiod::GPU] = ms(g_cur.c[GPU_FRAME].ticks);
        }
        slowperiod::onFrame(ms(g_cur.ticks), g_counting ? parts : nullptr, !was_loading && inWorld());
        // gputimer's system context (other clients, foreground) is sampled when read (1.0).
    }
#endif
    if (g_counting) {
        g_last = g_cur;
        if (g_cur.ticks > g_worst.ticks) g_worst = g_cur;
        g_total.ticks += g_cur.ticks;
        for (int i = 0; i < COUNTER_COUNT; i++) {
            g_total.c[i].calls += g_cur.c[i].calls;
            g_total.c[i].bytes += g_cur.c[i].bytes;
            g_total.c[i].ticks += g_cur.c[i].ticks;
        }
        g_frames++;
    }
    memset(&g_cur, 0, sizeof g_cur);
    g_cur_ops.clear();
    InterlockedExchange64((volatile LONG64 *)&g_frame_start, t); // atomic: read by the watchdog
    if (g_ui_pending) enableUiHooks();
    if (g_ft_life_pending) applyFtLife();
    {   // 0.9.48: server messages by opcode in ducielperf.log every 15 minutes too (long sessions without /reload)
        static int64_t last_pkt_log;
        if (!last_pkt_log) last_pkt_log = t;
        else if (t - last_pkt_log > g_qpc_freq * 900) {
            last_pkt_log = t;
            logPacketStats("last 15 minutes");
        }
    }
    static uint32_t frame_no;
    if ((++frame_no & 7) == 0 || g_deferring || g_combat_flag_off) updateCombat(); // every 8th frame (each frame while deferring or in the grace delay)
    if (g_wl_t0 && inWorld()) { // 1.0: the first frame drawn in the world ends the load
        g_wl_last_ms = ms(t - g_wl_t0);
        g_wl_t0 = 0;
    }
    if (g_loading) {
        if (ms(t - g_load_start) >= (double)loadTimeoutMs()) {
            g_load_timeouts++;
            endLoading("timeout");
        } else if (inWorld()) {
            endLoading("loaded"); // (ended at the top of this function: kept as a fallback)
        }
    }
}

#ifdef DP_TEST
const Frame &testLastFrame() { return g_last; }
// 0.9.18: a timed world render call returning on `site`, with `models` in the M2 scene.
bool testWrReturn(uintptr_t site, uint32_t models) {
    for (int i = 0; i < WR_COUNT; i++)
        if (k_wr[i].site == site) {
            g_test_m2_models = models;
            g_test_doodads = models + 1, g_test_doodads_wmo = models + 2;
            wrDone(i, 1000);
            return true;
        }
    return false;
}

#endif

void framePresented(int64_t frame_start_before) {
    if (!g_counting || timing::threadId() != g_main_tid) return;
    int64_t s = g_frame_start;
    if (s == frame_start_before) return; // no EndScene inside (device lost): nothing presented
    Slot &p = g_cur.c[PRESENT];
    p.calls++;
    p.ticks += now() - s;
}

double lastWorldLoadMs() { return g_wl_last_ms; }

void gcLoadBegin() {
    g_wl_t0 = now(); // 1.0: timed whatever gcload says
    if (!g_load_on) return;
    g_loading = true;
    g_load_start = now();
    g_load_g = 0;
    g_load_skipped = 0;
    g_load_extra = 0;
    g_load_log_pending = false;
}

namespace gc {
void collect(uint32_t L, CollectFn original) {
    // The client's entry returns at once when this flag is 0 (GC disabled):
    // only real collections are counted.
    if (!L || *(uint32_t *)(uintptr_t)(L + 0x60) == 0) {
        original(L);
        return;
    }
    uint32_t before = 0, after = 0, threshold;
    uint32_t g = *(uint32_t *)(uintptr_t)(L + 0x10); // global_State: the same for the state's coroutines
    bool have = gCounters(g, &before, &threshold);
    g_last_g = g;
    // Forced (gc::collectSoon) or near the client's 500 MB limit: collect now, no deferral.
    bool must = g_force_collect || (have && before >= MEM_CEILING);
    if (must && !g_force_collect && (g_loading || (g_defer_on && g_in_combat)) && g_ceiling_hits++ == 0)
        LOG("gc: Lua heap at %.0f MB, collecting despite gcdefer / gcload (ceiling %u MB)", before / 1048576.0,
            MEM_CEILING >> 20);
    g_force_collect = false;
    // Loading addons and SavedVariables: skip the collection and raise the
    // threshold by LOAD_STEP, up to gcload_mb of growth since the first skip;
    // one collection runs when loading ends (see onFrameEnd / endLoading).
    bool load_cap_hit = false;
    if (have && !must && g_loading) {
        if (ms(now() - g_load_start) >= (double)loadTimeoutMs()) {
            g_load_timeouts++;
            endLoading("timeout");
        } else {
            if (g_load_g != g) { // first skip of this load (or a new Lua state)
                g_load_g = g;
                g_load_start_mem = before;
            }
            uint32_t extra = before > g_load_start_mem ? before - g_load_start_mem : 0;
            if (extra < g_load_cap) {
                *(uint32_t *)(uintptr_t)(g + 0x24) = before + LOAD_STEP;
                g_load_skipped++;
                g_load_deferred++;
                if (extra > g_load_extra) g_load_extra = extra;
                if (extra > g_load_peak_extra) g_load_peak_extra = extra;
                return;
            }
            g_load_cap_hits++; // over the cap: collect now, keep deferring from the new baseline
            load_cap_hit = true;
        }
    }
    // In combat: skip the collection and raise the threshold by DEFER_STEP,
    // as long as memory hasn't grown by more than the cap since the first
    // skip. The collection happens after the fight (see updateCombat).
    if (have && !must && !load_cap_hit && g_defer_on && g_in_combat) {
        if (!g_deferring) {
            g_deferring = true;
            g_defer_start_mem = before;
            g_defer_g = g;
            g_deferred_fights++;
        } else if (g_defer_g != g) { // a new Lua state mid-fight (/reload in combat): new baseline
            g_defer_start_mem = before;
            g_defer_g = g;
        }
        uint32_t extra = before > g_defer_start_mem ? before - g_defer_start_mem : 0;
        if (extra < g_defer_cap) {
            *(uint32_t *)(uintptr_t)(g + 0x24) = before + DEFER_STEP;
            g_deferred++;
            if (extra > g_defer_peak_extra) g_defer_peak_extra = extra;
            return;
        }
        g_defer_cap_hits++; // over the cap: collect now, keep deferring afterwards (new baseline below)
    }
    int64_t t0 = now();
    int64_t ft = begin(GC); // per-frame GC counter (when counting)
    g_collect_depth++;
    original(L);
    g_collect_depth--;
    int64_t t = now() - t0;
    if (have) gCounters(g, &after, &threshold);
    // Stock Lua 5.0 sets the next threshold to twice the live heap: with 200+ MB live, the
    // next collection would come after the client's 500 MB limit. Hold it at the ceiling.
    if (have && threshold > MEM_CEILING && after < MEM_CEILING) {
        *(uint32_t *)(uintptr_t)(g + 0x24) = MEM_CEILING;
    }
    if (must && g_loading) g_load_start_mem = after, g_load_g = g;
    uint64_t freed = have && before > after ? before - after : 0;
    end(GC, ft, freed);
    g_gc.cycles++;
    g_gc.total_ticks += t;
    g_gc.last_ticks = t;
    if (t > g_gc.max_ticks) g_gc.max_ticks = t;
    g_gc.last_freed = freed;
    g_gc.total_freed += freed;
    if (g_deferring) g_defer_start_mem = after; // after a cap hit: count growth from here
    if (load_cap_hit) g_load_start_mem = after;
    if (g_load_log_pending && !g_loading) {
        g_load_log_pending = false;
        LOG("gcload: %u collections skipped, +%.1f MB, final collection %.0f ms %s (%.1f MB freed)", g_load_skipped,
            g_load_extra / 1048576.0, ms(t), g_load_final_now ? "before the world showed" : "at the next check",
            freed / 1048576.0);
        g_load_final_now = false;
    }
}

uint32_t heapBytes() {
    uint32_t mem = 0, threshold = 0;
    return gCounters(liveGlobal(g_last_g), &mem, &threshold) ? mem : 0;
}

bool collectSoon() {
    uint32_t g = liveGlobal(g_last_g);
    if (!g) return false;
    g_force_collect = true;
    *(uint32_t *)(uintptr_t)(g + 0x24) = 0; // GCthreshold: collect at the next check
    return true;
}
} // namespace gc

bool countingOn() { return g_counting; }
bool setCountingOn(bool on) { return setCounting(on); }
int wrCounters() { return g_wr_counters; }
bool setWrCounters(bool on) {
    if (on == (g_wr_counters != 0)) return true;
    g_wr_counters = on;
    bool ok = applyHooks(g_counting, g_main_tid != 0);
    LOG("wr_counters: %s", on ? "on" : "off");
    return ok;
}
int wrDeep() { return g_wr_deep; }
bool setWrDeep(bool on) {
    if (on == (g_wr_deep != 0)) return true;
    g_wr_deep = on;
    bool ok = applyHooks(g_counting, g_main_tid != 0);
    LOG("wr_deep: %s", on ? "on" : "off");
    return ok;
}
int wrM2() { return g_wr_m2; }
bool setWrM2(bool on) {
    if (on == (g_wr_m2 != 0)) return true;
    g_wr_m2 = on;
    bool ok = applyHooks(g_counting, g_main_tid != 0);
    LOG("wr_m2: %s", on ? "on" : "off");
    return ok;
}

// --- Reports file (0.9.20) -------------------------------------------------------
// /dperf wr / ft write their report to Logs\ducielperf_reports.log instead of the
// chat. Opened, written and closed per report (the data is on disk at once); never
// throws, never crashes on a missing folder or a locked file: returns false.
bool appendReport(const char *path, const char *old_path, const char *text, size_t len, uint32_t max_bytes) {
    if (!path || !text) return false;
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (old_path && max_bytes && GetFileAttributesExA(path, GetFileExInfoStandard, &a) &&
        (a.nFileSizeHigh || a.nFileSizeLow >= max_bytes))
        MoveFileExA(path, old_path, MOVEFILE_REPLACE_EXISTING); // on failure: keeps appending
    HANDLE f = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL ok = WriteFile(f, text, (DWORD)len, &written, nullptr);
    CloseHandle(f);
    return ok && written == (DWORD)len;
}

namespace {
const uint32_t REPORT_MAX_BYTES = 5u << 20;

// <WoW>\Logs\<name>; false if the path does not fit.
bool logsPath(char *out, size_t cap, const char *name) {
    DWORD n = GetModuleFileNameA(nullptr, out, (DWORD)cap);
    char *slash = n && n < cap ? strrchr(out, '\\') : nullptr;
    if (!slash || (size_t)(slash - out) + 6 + strlen(name) + 1 >= cap) return false;
    strcpy(slash + 1, "Logs\\");
    strcat(slash + 1, name);
    return true;
}

// DucielPerf_WriteReport(text): appends text (and a newline if it has none) to
// Logs\ducielperf_reports.log, rotated to ducielperf_reports.old.log at 5 MB.
// Returns true, or nil and a reason.
int __fastcall luaWriteReport(lua_State L) {
    char path[MAX_PATH], old[MAX_PATH];
    if (!lua::isstring(L, 1)) {
        lua::pushnil(L);
        lua::pushstring(L, "no text");
        return 2;
    }
    const char *text = lua::tostring(L, 1);
    size_t len = text ? strlen(text) : 0;
    bool ok = logsPath(path, sizeof path, "ducielperf_reports.log") &&
              logsPath(old, sizeof old, "ducielperf_reports.old.log") &&
              appendReport(path, old, text, len, REPORT_MAX_BYTES) &&
              (len && text[len - 1] == '\n' ? true : appendReport(path, nullptr, "\r\n", 2, 0));
    if (ok) {
        lua::pushnumber(L, 1);
        return 1;
    }
    lua::pushnil(L);
    lua::pushstring(L, "cannot write Logs\\ducielperf_reports.log");
    return 2;
}

// DucielPerf_ReportInfo(): x, y, z of the player (nil when not in the world), the
// world far clip [0xC7B498] and the map chunk rectangle around the camera
// (0xC63274..0xC63280: chunks wmPass3 walks), width and height.
int __fastcall luaReportInfo(lua_State L) {
#ifdef DP_TEST
    (void)L;
    return 0;
#else
    Vec3 p = {0, 0, 0};
    bool have = false;
    if (wow::isInGame()) {
        uint32_t obj = wow::getObjectByGUID(wow::getPlayerGUID());
        if (obj) {
            p = wow::getUnitPosition(obj);
            have = p.x != 0 || p.y != 0 || p.z != 0;
        }
    }
    if (have) {
        lua::pushnumber(L, p.x);
        lua::pushnumber(L, p.y);
        lua::pushnumber(L, p.z);
    } else {
        lua::pushnil(L);
        lua::pushnil(L);
        lua::pushnil(L);
    }
    lua::pushnumber(L, *(const float *)0xC7B498);
    int x0 = *(const int *)0xC63274, y0 = *(const int *)0xC63278;
    int x1 = *(const int *)0xC6327C, y1 = *(const int *)0xC63280;
    lua::pushnumber(L, x1 >= x0 ? x1 - x0 + 1 : 0);
    lua::pushnumber(L, y1 >= y0 ? y1 - y0 + 1 : 0);
    return 6;
#endif
}
// weirdperformance.dll loaded before us: it owns the "weirdperformance" module
// and runs its own Lua garbage collector, which never frees what gcload/gcdefer
// defer (a load's final collection: 2 ms, 0.0 MB freed) and the Lua heap ran
// out (crash in a table resize, 26 Nov). Both stay off then; loaded after us,
// it skips that module (our mutex) and its collector with it.
bool g_weird_gc;
} // namespace
bool gcDeferOn() { return g_defer_on; }
void setGcDefer(bool on) {
    if (on && g_weird_gc) {
        LOG("gcdefer: stays off (weirdperformance.dll runs its own Lua garbage collector)");
        return;
    }
    if (on != g_defer_on) LOG("gcdefer: %s", on ? "on" : "off");
    g_defer_on = on;
    if (!on) updateCombat(); // ends a deferral in progress
}
bool gcLoadOn() { return g_load_on; }
void setGcLoad(bool on) {
    if (on && g_weird_gc) {
        LOG("gcload: stays off (weirdperformance.dll runs its own Lua garbage collector)");
        return;
    }
    if (on != g_load_on) LOG("gcload: %s", on ? "on" : "off");
    g_load_on = on;
    if (!on) endLoading("switching it off");
}
int gcDeferMb() { return (int)(g_defer_cap >> 20); }
void setGcDeferMb(int mb) {
    if (mb < 8) mb = 8;
    if (mb > 512) mb = 512;
    g_defer_cap = (uint32_t)mb << 20;
}
int gcLoadMb() { return (int)(g_load_cap >> 20); }
void setGcLoadMb(int mb) {
    if (mb < 64) mb = 64;
    if (mb > 1024) mb = 1024;
    g_load_cap = (uint32_t)mb << 20;
}

void applyConfig(bool counting, bool watchdog, uint32_t watchdog_ms) {
    if (counting) setCounting(true);
    if (watchdog) wd::setEnabled(true, watchdog_ms ? watchdog_ms : wd::threshold());
}

namespace {
void opLabel(char *out, size_t n, uint32_t op) {
    const char *nm = packetstats::name(op);
    if (op == packetstats::OTHER) crashsafe::format(out, (uint32_t)n, "opcode >= 0x%X", op);
    else if (nm) crashsafe::format(out, (uint32_t)n, "%s (0x%03X)", nm, op);
    else crashsafe::format(out, (uint32_t)n, "0x%03X", op);
}
} // namespace

void logPacketStats(const char *when) {
    if (!g_ptot.op || !g_ptot.calls) return;
    constexpr int TOP = 10, TOP_MAX = 6;
    uint32_t top[TOP];
    int n = g_ptot.top(top, TOP, false);
    LOG("framestats: server messages, %s: %u in %.0f ms (counted while framestats is on); most time:", when,
        g_ptot.calls, ms(g_ptot.ticks));
    char label[64];
    for (int i = 0; i < n; i++) {
        const packetstats::Op &o = g_ptot.op[top[i]];
        opLabel(label, sizeof label, top[i]);
        LOG("framestats:   %8.1f ms %7u msgs  longest %6.1f ms  %s", ms(o.ticks), o.calls, ms(o.max), label);
    }
    n = g_ptot.top(top, TOP_MAX, true);
    LOG("framestats: longest single messages:");
    for (int i = 0; i < n; i++) {
        const packetstats::Op &o = g_ptot.op[top[i]];
        opLabel(label, sizeof label, top[i]);
        LOG("framestats:   %6.1f ms  %s (%u msgs, %.1f ms in all)", ms(o.max), label, o.calls, ms(o.ticks));
    }
    g_ptot.clear();
}

void formatSlowOps(char *out, size_t n) { formatOps(g_slow_ops, out, n, 8); }

void uiClassTotals(int64_t ticks[UI_CLASSES], uint32_t calls[UI_CLASSES], int64_t script[UI_CLASSES]) {
    memcpy(ticks, g_cls_ticks, sizeof g_cls_ticks);
    memcpy(calls, g_cls_calls, sizeof g_cls_calls);
    memcpy(script, g_cls_script, sizeof g_cls_script);
}

// No C library, lock or heap (1.2: also called while the main thread is stuck).
void formatOps(const packetstats::FrameOps &f, char *out, size_t n, int max) {
    crashsafe::Text o(out, (uint32_t)n);
    if (!f.n) return;
    int idx[packetstats::FrameOps::N];
    int k = f.order(idx);
    char label[64];
    for (int i = 0; i < k && i < max && o.n + 96 < n; i++) {
        opLabel(label, sizeof label, f.op[idx[i]]);
        o.f("%s%s %.1f ms/%u", i ? ", " : "", label, ms(f.ticks[idx[i]]), f.calls[idx[i]]);
    }
    if (k > max && o.n + 32 < n) o.f(", %d more", k - max);
    if (f.more_calls && o.n + 48 < n) o.f(", other opcodes %.1f ms/%u", ms(f.more_ticks), f.more_calls);
}

void currentFrame(Frame &f, packetstats::FrameOps &ops) {
    f = g_cur;
    ops = g_cur_ops;
    if (ops.n > (uint32_t)packetstats::FrameOps::N) ops.n = packetstats::FrameOps::N;
}

bool install() {
    g_qpc_freq = timing::freq();
    g_ptot.op = (packetstats::Op *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(packetstats::Op) * packetstats::OPS);
    for (int i = 0; i < COUNTER_COUNT; i++) {
        snprintf(g_keys[i][0], sizeof g_keys[i][0], "%sMs", k_counter_names[i]);
        snprintf(g_keys[i][1], sizeof g_keys[i][1], "%sCalls", k_counter_names[i]);
        snprintf(g_keys[i][2], sizeof g_keys[i][2], "%sBytes", k_counter_names[i]);
    }
    readConfig();
    g_defer_on = config_int("gcdefer", 1) != 0;
    int cap_mb = config_int("gcdefer_mb", 128);
    if (cap_mb < 8) cap_mb = 8;
    if (cap_mb > 512) cap_mb = 512;
    g_defer_cap = (uint32_t)cap_mb << 20;
#ifndef DP_TEST
    g_defer_group = config_int("gcdefer_group", 1) != 0;
#endif
    LOG("gcdefer: %s (up to +%d MB per fight; the fight lasts while %s in combat)", g_defer_on ? "on" : "off", cap_mb,
#ifndef DP_TEST
        g_defer_group ? "the player or a party / raid member is" :
#endif
                        "the player is");
    g_load_on = config_int("gcload", 1) != 0;
    setGcLoadMb(config_int("gcload_mb", 384));
    LOG("gcload: %s (up to +%d MB per load)", g_load_on ? "on" : "off", gcLoadMb());
    if (GetModuleHandleA("weirdperformance.dll")) {
        g_weird_gc = true;
        g_defer_on = g_load_on = false;
        LOG("gcdefer, gcload: off (weirdperformance.dll is loaded and runs its own Lua garbage collector)");
    }
    capianim::install(); // capi_count / capi_cbtime / capi_dump, off by default
    // Floating combat text (0.9.12): applied from the second frame on.
    int life = config_int("ft_life_ms", 0), cap = config_int("ft_cap", 0);
    if (life) setFtLifeMs(life);
    if (cap) setFtCap(cap);
    // 0.9.13 (the code hooks among them wait for the second frame).
    int proj = config_int("ft_projcache", 0), merge = config_int("ft_merge", 0);
    if (proj) setFtProjCache(proj);
    if (merge) setFtMerge(merge);
    g_ft_merge_heals = config_int("ft_mergeheals", 1) != 0;
    // The collector runs a few times per hour: always measured.
    return hook(0x6F7340, &collectDetour, &o_collect, "luaC_collectgarbage");
}

void registerLua() {
    lua::registerFunction("DucielPerf_FrameStats", &luaFrameStats);
    lua::registerFunction("DucielPerf_GetFrameStats", &luaGetFrameStats);
    lua::registerFunction("DucielPerf_ResetFrameStats", &luaResetFrameStats);
    lua::registerFunction("DucielPerf_Watchdog", &luaWatchdog);
#ifndef DP_TEST
    lua::registerFunction("DucielPerf_GetSystemStats", &luaGetSystemStats);
#endif
    lua::registerFunction("DucielPerf_GetGCStats", &luaGetGCStats);
    lua::registerFunction("DucielPerf_GCDefer", &luaGCDefer);
    lua::registerFunction("DucielPerf_WriteReport", &luaWriteReport);
    lua::registerFunction("DucielPerf_ReportInfo", &luaReportInfo);
}

// --- netrec (0.9.64) -------------------------------------------------------------------------

bool g_packet_hooked;

uint32_t timedPacket(void *original, uint32_t client, uint32_t tick, uint32_t msg) {
    return timedPacketImpl((This2Fn)original, client, 0, tick, msg);
}

bool snapshotTotals(Frame *out, uint32_t *frames) {
    *out = g_total;
    *frames = g_frames;
    return g_counting;
}

bool loadingScreen() { return g_loading; }

} // namespace fstats
