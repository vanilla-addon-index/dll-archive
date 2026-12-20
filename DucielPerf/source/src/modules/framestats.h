// Per-frame counters (main thread only) and the freeze watchdog.
//
// Counters are fed by detours across the DLL (file reads, decompression,
// file lookups, models, textures, network packets). Each counted call costs
// two QueryPerformanceCounter reads; nothing is counted unless counting is on,
// and calls from threads other than the main (rendering) thread are ignored:
// only main-thread work can freeze a frame.
//
// Times are inclusive: a file read that decompresses counts in both
// FILE_READ and DECOMPRESS.
#pragma once

#include <stdint.h>
#include <windows.h>

#include "packetstats_core.h"
#include "../core/dptracy.h"
#include "../core/timing.h"

namespace fstats {

enum Counter {
    FILE_READ,     // ReadFileFromMultipleSources (0x648460); bytes = bytes read
    DECOMPRESS,    // DecompressData_WithOptions (0x661A80); bytes = output size
    FILE_FIND,     // File_FindInArchive (0x6549A0)
    MODEL_OPEN,    // loadModelFromFileAsync (0x71D4E0)
    MODEL_PROCESS, // processLoadedModelData (0x71D640)
    TEXTURE_LOAD,  // LoadTextureFromPath (0x44A310)
    TEXTURE_DONE,  // TextureLoadCallback (0x44A500)
    PACKET,        // NetClient::ProcessMessage (0x537AA0)
    GC,            // luaC_collectgarbage (0x6F7340); bytes = bytes freed
    // UI (CSimpleTop, once per frame from its callback 0x764330):
    UI_UPDATE,       // CSimpleTop::OnLayerUpdate (0x765650): OnUpdate scripts + layout
    UI_ONUPDATE,     // CSimpleFrame::OnLayerUpdate (0x76B2C0): one frame's OnUpdate; calls = frames
    UI_LAYOUT,       // CLayoutFrame resize-pending pass (0x768ED0)
    UI_RESIZE,       // CLayoutFrame::Resize (0x768D20); calls = frames laid out
    UI_LAYOUT_QUEUE, // queue a frame for layout (0x7681B0; with layoutqueue: the fixed function)
    UI_RENDER,       // CSimpleTop render pass (0x7657D0): batch rebuilds + draw
    UI_BATCH,        // rebuild one strata level's render batches (0x765920); calls = levels
    // World and swap (0.9.6, see docs/ui-frame-cost-analysis.md):
    WORLD_RENDER,    // CGWorldFrame draw callback (0x482D70), runs inside UI_RENDER: world update + 3D scene
    WORLD_UPDATE,    // CGWorldFrame world update (0x482EA0), inside WORLD_RENDER, before the scene
    CHAT_BUBBLES,    // chat bubble positions (CGChatBubbleFrame list at 0xB6F038) + a layout pass (0x4B1460), at the
                     // end of the scene. Named worldPlates in 0.9.6-0.9.7 (it is not nameplates); Lua still
                     // gets worldPlates* fields too.
    UI_DRAW,         // derived at frame end: UI_RENDER - WORLD_RENDER (calls = UI_RENDER calls)
    PRESENT,         // GxScenePresent (0x58A960) after EndScene: GPU sync (if any) + IDirect3DDevice9::Present
    // Floating combat text (0.9.11, docs/floating-combat-text-analysis.md), all inside WORLD_RENDER:
    FT_PASS,         // world text pass 0x6C7900 at its only call (0x482E7A): FT_UPDATE + icons + FT_RENDER
    FT_UPDATE,       // one unit's numbers 0x6C6D40 (call 0x6C792C): age, expire, scale, alpha, position; calls = units
    FT_RENDER,       // damage text batch + icons draw 0x6C8820 (tail jump from 0x6C7945, prologue hook)
    FT_SPAWN,        // add a number to a unit 0x6C73F0 (call 0x6C788D); bytes = numbers created (rest: 4 slots full)
    FT_REBUILD,      // rebuild a number's GxString 0x6C81A0 (call 0x6C82D6): on creation and on every scale change
    FT_LIVE,         // gauge, set after FT_PASS: calls = numbers alive, bytes = units in the world text list
    // Inside one number's update 0x6C7CC0 (0.9.12; calls = numbers updated, x3 for FT_PROJECT):
    FT_SCALE,        // scale 0x6C80B0 (call 0x6C7CF7), contains FT_REBUILD
    FT_ALPHA,        // fade 0x6C82E0 (call 0x6C7D0A): alpha + GxString colour and shadow
    FT_PROJECT,      // world -> screen: 0x768320 (0x6C7D58), 0x483EE0 (0x6C7D96), 0x509520 (0x6C7EA3)
    FT_MOVE,         // GxString position 0x5C2770 (call 0x6C7EFF): vertex positions recomputed
    FT_LOOKUP,       // per unit in FT_UPDATE: object 0x468460 (0x6C6D60) + model check 0x710450 (0x6C6D79)
    FT_CAPPED,       // no hook: calls = DoT numbers not created because of ft_cap
    // 0.9.13:
    FT_PLACE,        // the screen-rect placer 0x509520 (call 0x6C7EA3), part of FT_PROJECT; bytes = placements done by ft_projcache
    FT_PLACE_CHECK,  // ft_projcache 2 (verify): calls = placements compared with the client's, bytes = mismatches
    FT_MERGED,       // ft_merge: calls = hits folded into a merged number (not created), bytes = merged numbers created
    // World render parts (0.9.16, docs/world-render-analysis.md), timed at their calls by the site timer
    // (sitetimer.h). WR_SCENE is the scene 0x483460 (call 0x482E75); the others are disjoint parts of it.
    WR_SCENE,        // the whole scene (inside worldRender, after worldUpdate); includes perf_boost's detour of it
    WR_CULL,         // CWorldScene cull: 0x685A90 (0x681130), 0x682FA0 (0x6811B6, 0x6811FF)
    WR_SKY,          // DayNight sky: 0x6D4810 (0x681292, 0x68129F), 0x6D4940 (0x6812AC)
    WR_TERRAIN,      // map chunks + detail doodads 0x684510 (0x6812B1)
    WR_WMO,          // map objects 0x684840 (0x6812B6)
    WR_LIQUID,       // 0x6855A0 (0x6812BB), liquid pass 0x6701D0 (0x4836E4, 0x4836FE)
    WR_DOODADS,      // doodad visibility for the M2 scene: 0x683F80 (0x6812C0), 0x683DD0 (0x6812C5)
    WR_WORLD2,       // second CWorld pass 0x6701C0 -> 0x6813D0 (0x4836CA)
    WR_M2_ANIMATE,   // M2 scene time + animate: 0x7074B0 (0x483679), 0x707680 (0x48368A); bytes = models in the scene
    WR_MODELS,       // M2 scene draw 0x708900 (0x4836A6, 0x4836DF, 0x4836F4, 0x483707): every M2 (units, doodads, spells)
    WR_WEATHER,      // MapWeather 0x670210 (0x4836E9, 0x4836F9)
    WR_PARTICULATES, // ambient particulates 0x6701E0 (0x483731)
    WR_EFFECTS,      // 0x6ECB20 (0x48372C), 0x6ECA20 (0x48376A): lightning / chain effects, ribbons, shards
    WR_TEXCACHE,     // TextureCache 0x475F30 (0x48373B)
    WR_DAYNIGHT,     // 0x66FF20 (0x483601), 0x6D48C0 (0x483740)
    WR_SCREENFX,     // 0x6CD890 (0x48350E), 0x6CDA70 (0x48379D): begin / end around the scene
    WR_OTHER,        // derived at frame end: WR_SCENE - the parts (calls = WR_SCENE calls)
    // 0.9.18: more disjoint parts of the scene (also taken out of WR_OTHER), then worldUpdate's parts.
    WR_M2_LIGHTS,    // M2 lights / model fadeouts 0x672EF0 (0x483622)
    WR_NAMEPLATES,   // nameplate layout 0x608CE0 (0x483647)
    WR_WORLD_PREP,   // CWorldScene 0x681070 setup: camera 0x682910, per-view 0x685FE0, portals 0x687670, sort and
                     // vertex buffers 0x680390 0x6AE640 0x68CA50 0x6A3420 0x6B1D30, matrices 0x6841A0
    WR_TEX_WAIT,     // texture waits 0x523840 (0x681367)
    WU_CAMERA,       // worldUpdate: camera 0x511BC0 0x4549A0 0x511C50 0x482AD0 0x50C860 (0x483094 .. 0x48310B)
    WU_UNITS,        // worldUpdate: object pass 0x482CA0 (0x48322F; enumerates objects with callback 0x482CD0)
    WU_WORLD,        // worldUpdate: CWorld time update 0x66FCC0 (0x48323F)
    WU_MODEL_LISTS,  // worldUpdate: model lists [0xC4DEC8] 0x61F680 (0x48324E), [0xC4DE2C] 0x61E930 (0x483253)
    WU_MAP,          // worldUpdate: map area around the camera 0x66FD50 (0x483297)
    WU_OTHER,        // derived at frame end: WORLD_UPDATE - the WU_ parts (calls = WORLD_UPDATE calls)
    // 0.9.19: inside WU_MAP and WR_DOODADS (nested: not part of WU_OTHER / WR_OTHER sums).
    WM_CAMERA,       // wuMap: camera position / view globals 0x680BC0 (0x66FE6A)
    WM_LIGHT,        // wuMap: light / fog / day-night parameters 0x66FF60 (0x66FE7D)
    WM_UPDATE,       // wuMap: map update 0x698390 (0x66FE8D); contains WM_AREAS .. WM_PASS4
    WM_AREAS,        // map update: ADT area / chunk streaming loop 0x6985D0 (0x6983C2); contains the two below
    WM_AREA_WAIT,    // ADT area async object waited on 0x443BD0 (0x698689): a synchronous load
    WM_CHUNK_CREATE, // map chunk created from a loaded ADT 0x6C2880 (0x6986E6), 5 ms budget per frame
    WM_WMO_GROUPS,   // map update: the WMO / group the camera is in (bbox tests, group BSP) 0x698720 (0x6983EB)
    WM_WMO_LOAD,     // inside it: WMO root / group waited on 0x6A4A50 (0x6987AA), 0x6A4A30 (0x698886)
    WM_PASS1,        // map update 0x6B3890 (0x6983BD)
    WM_PASS2,        // map update 0x698C50 (0x6983DD)
    WM_PASS3,        // map update 0x6984F0 (0x6983E4)
    WM_PASS4,        // map update 0x6989E0 (0x6983F2)
    WM_TAIL,         // wuMap: 0x68E930 (0x66FEFB), 0x67BE40 (0x66FF06)
    WR_DOODADS_WMO,  // the WMO doodad part of WR_DOODADS: 0x683DD0 (0x6812C5); bytes = WMO doodads in its show list
    // 0.9.20 (nested, measuring only). The four WM_CHUNK* sites run once per map chunk
    // (thousands per frame): only with wr_deep on, so their thunk cost stays out of the
    // usual readings.
    WM_CHUNKS,         // wmPass3: per-chunk update 0x6AFAD0 (0x6C1FDF); calls = chunks updated
    WM_CHUNK_SORT,     // inside it, chunk inside the frustum box: depth bucket 0x6818B0 (0x6AFCA6)
    WM_CHUNK_WMO,      // inside it, per indoor WMO ref of such a chunk: 0x6816F0 (0x6AFCE7)
    WM_CHUNK_LIQUID,   // inside it, per liquid layer in the frustum box: 0x681970 (0x6AFDDA)
    WM_TAIL_PARTICLES, // the 0x68E930 part of WM_TAIL (0x66FEFB): particle field moved with the camera
    WR_DOODAD_SHADOW,  // inside WR_DOODADS_WMO: 0x6D78F0 (0x683EC3), flag-0x400 doodads; 0x6D7920 when shadowLOD 1
    // 0.9.22: no hook of its own (perf_rostercoalesce.cpp). calls = roster events dropped (rostercoalesce),
    // bytes = end-of-frame dispatches, time = those dispatches (the Lua handlers they ran).
    ROSTER_COALESCED,
    // 0.9.38: GPU time of a frame (gputimer.cpp, D3D9 timestamp queries), read a few frames late:
    // time = GPU ms, calls = frames measured. Counted in the frame where the result came back.
    GPU_FRAME,
    DISK_CHECK,      // 0.9.44: disk check 0x646D90 (stat of a loose file; perf_diskcheck.cpp)
    // 0.9.64: world models (models.cpp), no hook of their own.
    WU_MODELS,       // the models update inside worldUpdate (taken out of WU_OTHER)
    GROUND_FIT,      // ground shapes fitted to the ground, nested in WU_MODELS: calls = fits made, bytes = rays
                     // cast; a fit cut short by the frame's ray budget adds its time but no call
    MODEL_CREATE,    // entities created by the models module (in WU_MODELS, or in a Lua call)
    // 0.9.65 (perf_uimerge.cpp, only while uimerge is installed): UI batch draws 0x76FB00, inside uiDraw.
    UI_QUADS,        // time = entries + text of every UI batch (not its callbacks: no world), calls = draw
                     // calls issued for entries, bytes = entries (textured regions) drawn
    // 0.9.65: uiUpdate (CSimpleTop::OnLayerUpdate 0x765650) split at its calls (site timers, with wr_counters),
    // to find what in it is not OnUpdate script time (docs/bench-spikes.md).
    UI_UPD_LAYOUT1,  // its first resize-pending pass, call 0x768ED0 at 0x7656BA
    UI_UPD_TAIL,     // its second one, call at 0x765799: ClassicAPI redirects it to its own code first (timed through)
    UI_UPD_FINAL,    // 0x7660D0 at 0x7657BE (only when [top+0x1100] is set)
    UI_UPD_LOOP,     // derived: uiUpdate - the three above = frames destroyed + every frame's OnLayerUpdate
    UI_CLASS,        // the 12 frame classes' own OnLayerUpdate (0x481790 WorldFrame, 0x76D7F0 Model, ...), outermost,
                     // inclusive of their OnUpdate script (also in uiOnUpdate); per class: uiClassTotals
    // 0.9.65: CGWorldFrame's own OnLayerUpdate (0x481790) at its calls, after its OnUpdate script
    // (the part of uiClassUpdate that differs between benchmark runs, docs/bench-spikes.md).
    WF_4B1060,       // 0x4B1060 (0x4817A3)
    WF_PICK,         // with the cursor over the world: what is under it 0x481190 (0x48184A) and its results
                     // 0x4820F0 (0x4818A5), 0x4828D0 (0x481898), 0x482090 (0x48186E, 0x481880)
    WF_5143E0,       // 0x5143E0 (0x4818AB) and 0x5143F0 (0x4818B2)
    WF_493230,       // 0x493230 (0x4818C0)
    WF_492130,       // 0x492130 (0x4818C5)
    WF_4923B0,       // 0x4923B0 (0x4818CA)
    WF_4ADE60,       // 0x4ADE60 (0x4818D0)
    WF_4AA090,       // 0x4AA090 (0x4818D5)
    // 0.9.66: split of wrM2Animate on the main thread (perf_m2animlod.cpp, while its call
    // sites are redirected: m2animlod or m2anim_threads on). calls = root models.
    M2_BONES,        // 0x714260 per root model run on the main thread (attached models included)
    M2_SKIP,         // m2animlod skip work (view test + correction) on the main thread
    M2_EFFECTS,      // 0x718960 (0x707839): lights, ribbons, particles, scene list links
    M2_JOBWAIT,      // main thread waiting for the client's job 0x706D00 (0x7077CC) or the m2anim_threads workers
    // 0.9.66 (docs/m2-draw.md): wrModels (CM2Scene draw 0x708900) split, nested in WR_MODELS, only with
    // wr_m2 on (per-entry sites: thousands of timed calls per frame, which add to wrModels while on).
    // 0x708900 builds a render state object (0x70B0E0) and walks a pass list with 0x70B360, which calls
    // one handler per 64-byte entry by its type (jump table 0x70B728).
    MD_PREP,         // 0x70B0E0 (0x708942): the per-pass render state object
    MD_BATCH,        // type 0, 0x70CB30 (0x70B627): one skin batch of one model; calls = batches drawn
    MD_GROUP,        // type 2, 0x70D330 (0x70B63B): a run of same-state batches of several models (M2BatchDoodads)
    MD_CUSTOM,       // types 1 and 5: 0x70CF70 (0x70B630), 0x70D960 (0x70B663): model callbacks
    MD_RIBBONS,      // type 3, 0x70D820 (0x70B651): ribbon emitter (0x7B80C0)
    MD_PARTICLES,    // type 4, 0x70D8B0 (0x70B65A): particle emitter (0x7B4B40)
    MD_STATE_A,      // inside batch / group / 0x70CA50: 0x70B740, first Gx state setup (not mapped yet)
    MD_STATE_B,      //                                  0x70BAF0, second (texture lookups 0x71C4E0, Gx 0x589CA0..)
    MD_STATE_C,      //                                  0x70C190, third (Gx render states 0x13, 7, 8, 0x14..)
    MD_BUFFERS,      // vertex / index streams: 0x719930, 0x71DAB0, 0x71DC80 (batch), 0x71DAB0, 0x71DC80 (group)
    MD_CPU_SKIN,     // without vertex shader skinning: 0x719AC0 / 0x719B20 (batch)
    MD_BONE_CONSTS,  // with it: bone palette to the Gx shader constants 0x58B330 (batch 0x70CD34 0x70CDC1, group)
    MD_GX_DRAW,      // the draw 0x58A830 (batch 0x70CF57, group 0x70D7FD): Gx state flush + IDirect3DDevice9 calls
    MD_GX_STREAMS,   // inside CGxDeviceD3d draw 0x5A0F50, M2 pass only: 0x592B00 (0x5A0FF9)
    MD_GX_FLUSH,     //                                                 0x5A1B20 (0x5A1000)
    MD_GX_592C10,    //                                                 0x592C10 (0x5A1061, 0x5A10B6)
    // IDirect3DDevice9 calls during the M2 pass (perf_m2draw.cpp, vtable detours, only with wr_m2):
    // time = in the D3D runtime (DXVK), calls = calls, bytes = redundant calls (same value as the last set).
    D3D_DRAW,        // DrawIndexedPrimitive / DrawPrimitive (+ UP); bytes = primitives
    D3D_STATE,       // SetRenderState, SetSamplerState, SetTextureStageState
    D3D_TEXTURE,     // SetTexture
    D3D_VS_CONST,    // SetVertexShaderConstantF; bytes = redundant calls (every register unchanged)
    D3D_VS_REGS,     // no time: calls = float4 registers sent, bytes = registers unchanged
    D3D_PS_CONST,    // SetPixelShaderConstantF
    D3D_SHADER,      // SetVertexShader, SetPixelShader, SetVertexDeclaration, SetFVF
    D3D_STREAM,      // SetStreamSource, SetIndices
    D3D_XFORM,       // SetTransform, SetMaterial, SetLight, LightEnable
    D3D_FRAME_DRAWS, // no time: calls = draw calls of the whole frame (every pass, UI too), bytes = primitives
    MD_ENTRIES,      // gauge at the first draw pass: calls = entries in the M2 scene's array, bytes = models
    MD_GROUPED,      // gauge: calls = type 2 groups in the pass lists, bytes = batches inside them
    // 0.9.66 second split (docs/m2-draw.md): the callbacks and the particle emitters.
    MD_CUSTOM5,      // type 5, 0x70D960 (0x70B663): callback +0x1B8 (MD_CUSTOM is type 1 only from here)
    MD_CB_LIGHT,     // type 1 handler: 0x719C20 (0x70D071), the test that can skip the entry
    MD_CB_MATH,      // type 1 handler: 0x4078E0 (0x70CFC6), 0x40A2B0 (0x70D1E4 0x70D22B 0x70D272 0x70D2BF)
    MD_CB_WORLD,     // the type 1 callback 0x672B30 (set by 0x66F9FA) doing its work: 0x6D7480 (0x672B48)
    MP_EMITTER,      // particle emitter render 0x7B3D20 (0x7B4B59, children too); M2 pass only from here on
    MP_STATE,        // in it: Gx state push 0x589F40 / pop 0x589F50, texture 0x44ACF0, render state 0x589E80
    MP_LOCK,         //        dynamic buffer 0x58A140 and lock 0x58A080
    MP_FILL,         //        particle vertices 0x7B3A10
    MP_UNLOCK,       //        unlock 0x58A0A0, vertex stream 0x58A7C0, index stream 0x58A800
    MP_DRAW,         //        draw 0x58A830 (Gx state flush + D3D)
    // 0.9.66 (docs/appearance.md): appearance and object create work inside server message handlers,
    // timed at their calls (site timers, with wr_counters; rare calls). All nested in `packet`.
    // Visible item change: field callback 0x5E2810 -> CGPlayer_C 0x5DEE30 (one call per changed slot).
    AP_ITEM,         // 0x5DEE30 (0x5E283D): the whole visible item change of one slot
    AP_ITEM_UI,      // in it: inventory / paper doll UI 0x4FCA20 (0x5DEE70), 0x4F60C0 (0x5DEE75), 0x4C7EE0 (0x5DEE7A)
    AP_ITEM_COMP,    //        character component (skin + armour textures) slot set: 0x478BD0 (0x5DEF3B), 0x478960 (0x5DEF81)
    AP_ITEM_WEAPON,  //        hand items 0x60BA00 (0x5DEF8F, 0x5DF046)
    AP_ITEM_47A310,  //        0x47A310 (0x5DEFEB, 0x5DF095, 0x5DF0CF), on the model 0xD8
    AP_ITEM_ATTACH,  //        item models / geosets 0x5ED700 (0x5DF0DE)
    AP_ITEM_RANGED,  //        ranged slot 0x611CF0 (0x5DF0FA), 0x5FD9E0 (0x5DF103)
    AP_ITEM_EVENT,   //        0x491A50 (0x5DF119)
    // Object create (create block of SMSG_(COMPRESSED_)UPDATE_OBJECT, 0x465D40 ..): the object, then its type's init.
    AP_CREATE_OBJ,     // 0x614E90 (0x465D79): object allocation / reuse
    AP_CREATE_REFRESH, // 0x465330 (0x465D8E): a create for an object that exists (refreshed in place)
    AP_CREATE_PLAYER,  // player init 0x5DEBE0 (0x465DBC), contains its unit init
    AP_CREATE_UNIT,    // unit init 0x5FB880 (0x465DD7)
    AP_CREATE_OTHER,   // game object 0x5F7C40 (0x465E1F), dynamic object 0x5D5420 (0x465E37), corpse 0x5D6260 (0x465E4F)
    AP_PLAYER_INIT,    // player init's own parts: 0x609210 (0x5DEC12), 0x5E08E0 (0x5DEC19), 0x5DEA50 (0x5DEC7B)
    // Unit init 0x5FB880 (players' too, from 0x5DEC09) at its calls:
    AP_INIT_60AFB0, AP_INIT_613AF0, AP_INIT_607800, AP_INIT_5FC310, AP_INIT_623800, AP_INIT_60B270,
    AP_INIT_614120, AP_INIT_6005D0, AP_INIT_5FD9E0, AP_INIT_607380,
    AP_INIT_TAIL,      // 0x60C520, 0x606FE0, 0x607710, 0x5FF130, 0x612A30 (0x5FBB21 .. 0x5FBB43)
    // SMSG_GROUP_LIST handler 0x5E6A40 at its calls:
    AP_GROUP_EVENTS,   // Lua events 0x496720 (0x5E6C19, 0x5E6CC1, 0x5E6D37)
    AP_GROUP_4E8,      // 0x4E84A0, 0x4E82D0, 0x4E8250, 0x4E86F0 (0x5E6B19, 0x5E6C4A, 0x5E6C7E, 0x5E6E52)
    AP_GROUP_4BA,      // 0x4BA5F0 (0x5E6EB4), 0x4BA550 (0x5E6EBB)
    AP_GROUP_OTHER,    // 0x491920 (0x5E6AB4), 0x458030 (0x5E6C8F), 0x55F080 (0x5E6D2B), 0x493910 (0x5E6DF7)
    // visibleitem_skipui (perf_visibleitem.cpp), no hook of its own:
    AP_ITEM_UI_SKIPPED, // calls = apItemUi calls skipped (another player's visible item change)
    // SMSG_GROUP_LIST second split: inside 0x4BA5F0 (apGroup4BA) and 0x4BA550, and the handler's lookups.
    AP_G_EVENTS,     // Lua events 0x496720 in 0x4BA5F0 (0x4BA753, 0x4BA7FD, 0x4BA83F) and 0x4BA550 (0x4BA564)
    AP_G_55F,        // 0x55F080 (0x4BA744, 0x4BA7E3, 0x4BA9C7), 0x55F870 (0x4BA64B)
    AP_G_4B5390,     // 0x4B5390 (0x4BA60D)
    AP_G_60C4F0,     // 0x60C4F0 (0x4BAA74, 0x4BAA80)
    AP_G_608A90,     // 0x608A90 (0x4BA5CB)
    AP_G_LOOKUP,     // object lookups 0x468460 (handler 0x5E6D50 0x5E6DA1, 0x4BAA18 0x4BAA64)
    AP_G_703E50,     // 0x703E50 (handler 0x5E6C66)
    // docs/m2-draw.md, "Ground effects": inside 0x6D7480 (mdCbWorld), M2 pass only.
    MW_QUERY,        // world query 0x6723B0 (0x6D74B5): the triangles under the model's box
    MW_Q_OBJECTS,    //   in it (0x6AD2C0): map object list 0x6AD330 (0x6AD2E0)
    MW_Q_OTHER,      //   and 0x6AD4E0 (0x6AD2F5)
    MW_FILL,         // vertices into the dynamic buffer: 0x6D7760 (0x6D76DF) or 0x6D7810 (0x6D76F0)
    MW_INDEX,        // 0x6D78A0 (0x6D76F7)
    MW_DRAW,         // draw 0x58A830 (0x6D7720), one per batch
    // capianim.cpp (capi_count=1, docs/hook-map.md section 7): ClassicAPI's per-frame animation-group update, counted read-only. No time.
    CAPI_WALK,       // calls = regions ClassicAPI looks up (frame+0x1B8 lists), bytes = OnLayerUpdate calls
    CAPI_HITS,       // calls = lookups found in its group map (frames + regions), bytes = groups in them
    CAPI_MAP,        // gauge: calls = map entries, bytes = entries owned by a region (turns the region walk on)
    CAPI_GROUPS,     // gauge: calls = groups in the map, bytes = of those playing
    // 1.0: no hook of its own (perf_eventcoalesce.cpp). calls = unit / bag events dropped (coalesce_*),
    // bytes = end-of-frame dispatches, time = those dispatches (the Lua handlers they ran).
    EVENT_COALESCED,
    // 1.2: no hook of its own (perf_ptrcheck.cpp, np_ptrcheck): nampower's pointer checks.
    NP_PTR_CHECK,    // nampower's VirtualQuery calls and their time, answered here or not
    NP_PTR_FAST,     // calls = those answered without VirtualQuery; no time
    COUNTER_COUNT
};

struct Slot {
    uint32_t calls;
    uint64_t bytes;
    int64_t ticks; // QueryPerformanceCounter ticks
};

struct Frame {
    int64_t ticks; // frame duration (SceneEnd to SceneEnd)
    Slot c[COUNTER_COUNT];
};

extern const char *const k_counter_names[COUNTER_COUNT];
extern volatile bool g_counting;
extern volatile DWORD g_main_tid;
// Set by the layoutqueue perf part when it detours 0x7681B0: its detour then
// feeds UI_LAYOUT_QUEUE and framestats does not hook that address itself.
extern bool g_queue_hooked;

// Start timing a counted call: 0 when not counting (or not on the main thread).
inline int64_t begin() {
    if (!g_counting || timing::threadId() != g_main_tid) return 0;
    return timing::now();
}

// The same, and in a Tracy build with tracy=1 (core/dptracy.h) a zone named
// after c, closed by end(c, t). Only for calls whose end(c, t) always follows.
inline int64_t begin(Counter c) {
    const int64_t t = begin();
    if (t && dptracy::on()) dptracy::counterBegin(c, k_counter_names[c], t);
    return t;
}

void end(Counter c, int64_t t0, uint64_t bytes = 0); // no-op when t0 == 0
// Adds to a counter: calls and bytes, plus the ticks since t0 when t0 != 0.
// Main thread with counting on only; else nothing.
void add(Counter c, uint32_t calls, uint64_t bytes = 0, int64_t t0 = 0);

// Called from the SceneEnd hook at the end of every rendered frame.
void onFrameEnd();

// 0.9.64 (netrec.cpp): with netrec or netplay set, netrec owns the detour of
// NetClient::ProcessMessage (0x537AA0) and calls this for every message, so the
// packet counter and the per-opcode tally work as before (framestats then does
// not hook that address itself).
extern bool g_packet_hooked;
uint32_t timedPacket(void *original, uint32_t client, uint32_t tick, uint32_t msg);
// Counter totals since the last reset and the frames counted; false when counting is off.
bool snapshotTotals(Frame *out, uint32_t *frames);
// Between a UI load / world change and the first in-world frame.
bool loadingScreen();
// 1.0: the last world load in ms, from the UI load's start (Player_LoadScriptFunctions) to the
// first frame drawn in the world (0: none finished yet). Benchmark runs report it (load_ms).
double lastWorldLoadMs();

// Called by the GxScenePresent detour when the client's call returns, with
// the frame start seen before the call: when onFrameEnd ran inside it (its
// EndScene is the frame boundary), the time from that boundary to now is
// counted as PRESENT in the new frame. Main thread only.
void framePresented(int64_t frame_start_before);

// Called when the in-game Lua state gets its functions (login, /reload):
// collections are skipped until the first frame drawn in the world.
void gcLoadBegin();

bool install();     // records QPC frequency; new hooks are installed on demand
void registerLua(); // DucielPerf_FrameStats / GetFrameStats / Watchdog
void applyConfig(bool counting, bool watchdog, uint32_t watchdog_ms);

// Live settings (settings.cpp).
bool countingOn();
bool setCountingOn(bool on);
bool gcDeferOn();
void setGcDefer(bool on);
bool gcLoadOn();
void setGcLoad(bool on);
// wr_counters (0.9.17, default on): the world render site timers (wr*), with the frame
// counters on. Off puts every world render call site back to the client's bytes. Live.
int wrCounters();
bool setWrCounters(bool on);
// wr_deep (0.9.20, default off): also the per-map-chunk sites (WM_CHUNK*). Live.
int wrDeep();
bool setWrDeep(bool on);
// wr_m2 (0.9.66, default off): also the per-entry sites of the M2 draw (MD_*) and, in
// perf_m2draw.cpp, the D3D call counters (D3D_*). Live.
int wrM2();
bool setWrM2(bool on);
// Set by perf_m2draw.cpp while 0x70B360 (an M2 draw pass list) runs on the main thread:
// the Gx draw internals (MD_GX_STREAMS..) are counted only then.
extern volatile bool g_m2pass;
// 0.9.20: appends `len` bytes to `path`; when the file is already `max_bytes` or more,
// it is first renamed to `old_path` (replacing it). False if it cannot be written.
bool appendReport(const char *path, const char *old_path, const char *text, size_t len, uint32_t max_bytes);
int gcDeferMb();
void setGcDeferMb(int mb);
int gcLoadMb();             // gcload_mb: most Lua memory growth per load before collecting anyway
void setGcLoadMb(int mb);   // clamped to 64-1024

// Lua garbage collector (stock Lua 5.0, full stop-the-world collections).
// Wraps one collection: times it and records the bytes freed.
namespace gc {
typedef void(__fastcall *CollectFn)(uint32_t L);
void collect(uint32_t L, CollectFn original);
// One full collection at the next allocation check, even in combat or while loading
// (gcdefer / gcload). Between in-session replay benchmark runs. False: no Lua state seen yet.
bool collectSoon();
// Lua heap (bytes) of the last collection check's state; 0 before any.
uint32_t heapBytes();
} // namespace gc

// Watchdog (watchdog.cpp)
namespace wd {
bool setEnabled(bool on, uint32_t threshold_ms);
bool enabled();
uint32_t threshold();
uint32_t reportCount();
// 0.9.65: benchmark window: frames of threshold_ms or more are reported (no 100 ms minimum),
// sampled every sample_ms from half the threshold, polled every ms. 0 = back to the normal mode.
void setBench(uint32_t threshold_ms, uint32_t sample_ms);
void captureMainThread(); // called once on the main thread
// 1.2: what the main thread is at (a replay's last step, netrec.cpp), quoted in the reports
// written during a freeze; "" for nothing. Main thread.
void setNote(const char *text);
// Module table and address names (also used by guidstats).
void refreshModuleTable();
bool isModuleAddress(uint32_t a);
void formatAddress(char *out, size_t n, uint32_t a);
// 1.0.1 (allocstats): the module of an address ("WoW.exe (Lua)" for the client's Lua code, "?" outside any).
void moduleLabel(char *out, size_t n, uint32_t a);
} // namespace wd

// Shared with the watchdog: start of the current frame and a snapshot of the
// counters of the last frame that exceeded the watchdog threshold.
extern volatile int64_t g_frame_start;
extern int64_t g_qpc_freq;
extern Frame g_slow_frame;
extern volatile uint32_t g_slow_frame_seq;
extern volatile int64_t g_slow_frame_start; // frame start of g_slow_frame
extern packetstats::FrameOps g_slow_ops;    // 0.9.48: server messages of g_slow_frame by opcode

// 0.9.65 (benchmark spikes, netrec.cpp): called at every frame end while counting, with the frame's
// counters and server messages, before they are reset (main thread). netrec may write a line into
// g_frame_note for the watchdog report of that frame (copied with g_slow_frame into g_slow_note).
typedef void (*FrameObserver)(const Frame &frame, const packetstats::FrameOps &ops);
extern FrameObserver g_frame_observer;
extern char g_frame_note[128];
extern char g_slow_note[128];
// The opcodes of `ops`, most time first, at most `max` ("SMSG_X (0x0A9) 12.3 ms/4, ..."); "" when none.
void formatOps(const packetstats::FrameOps &ops, char *out, size_t n, int max);
// 0.9.65: frame classes with their own OnLayerUpdate (UI_CLASS), totals since the last reset:
// time (inclusive), calls, and the part of it in CSimpleFrame::OnLayerUpdate (the OnUpdate script).
constexpr int UI_CLASSES = 12;
extern const char *const k_ui_class_names[UI_CLASSES];
void uiClassTotals(int64_t ticks[UI_CLASSES], uint32_t calls[UI_CLASSES], int64_t script[UI_CLASSES]);

// 0.9.48: Logs\ducielperf.log gets the server messages that took the most time
// since the last call (by total and by longest single message), then starts over.
void logPacketStats(const char *when);
// The opcodes of g_slow_ops, most time first ("SMSG_X (0x0A9) 12.3 ms/4, ..."); "" when none.
void formatSlowOps(char *out, size_t n);
// 1.2: the counters of the frame still running, as they are (no lock; for the reports written
// during a freeze, from the watchdog's thread: the main thread may be changing one of them).
void currentFrame(Frame &f, packetstats::FrameOps &ops);

} // namespace fstats
