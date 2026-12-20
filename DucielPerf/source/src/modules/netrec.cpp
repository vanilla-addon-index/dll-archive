// World packet record (netrec) and replay (netplay), 0.9.64.
// Format and rules: netrec_core.h; design, what breaks, how to measure:
// docs/netreplay.md. The DucielReplay addon (assets/addons/DucielReplay) is
// the user side: record, list, watch, benchmark.
//
//   0x537AA0  NetClient::ProcessMessage __thiscall(client, tick, CDataStore*), ret 8:
//             reads the opcode and calls client+0x74[op](client+0xD64[op], op, tick, msg).
//             Its callers: NetClient's receive method 0x537C50 (one stack CDataStore,
//             vtable 0x7FF9E4, buffer = the decrypted message, alloc -1 = not owned)
//             and 0x603DA6 (messages packed inside another message).
//   0x5379A0  NetClient::Send __thiscall(client, CDataStore*), ret 4: the world
//             socket's only way out (its one call of the socket send, 0x5B5630).
//   0x42C010  OsGetAsyncTimeMs.
//
// Both hooks are installed at startup (setting replay, on by default; framestats
// then times packets through this detour: one MinHook detour per address). They
// only pass messages on until a recording or a replay starts.
//
// Files: <WoW>\Replays\<date>.bin (recordings), Replays\bench.txt (the recording
// the benchmark replays), Replays\Results\bench_<date>.txt and bench_runs.csv,
// Replays\list.cache (1.0: what the recordings list knows of them, netrec_list.h),
// Replays\Sandbox\ (1.0: the addons' CustomData / Imports files and the combat log of the
// last replay, replaysandbox.cpp).
//
// Recording starts at a world entry (login or loading screen): from there on the
// stream holds every object, so a replay can start there. Started in the world,
// it waits for the next loading screen.
//
// Two replays:
//   watch      the whole recording (DucielReplay): pause, seek forward, speed;
//              world changes are played through. No measurement.
//   benchmark  netplay=1 in ducielperf.cfg: after the next world entry, the marked
//              window (or netplay_skip_s .. +netplay_s), frame times measured, the
//              summary written, the game ended (netplay_runs counts the runs down).
// Either way the replaying client's world is the recording's until the game ends:
// live messages are dropped and nothing is sent but pings, so nothing recorded
// goes back to the server and nothing of it is saved (the game is ended, never
// logged out).
//
// Settings (ducielperf.cfg, read at startup):
//   replay=1            install the hooks (0: none of this)
//   netrec=1            record from the start (every login); the addon also starts one
//   netplay=1           benchmark at the next world entry, netplay_wait_s after it
//   netplay_runs=0      benchmark runs left (0: no count); the last one sets netplay=0
//   netplay_s=180       window length when the recording has no marks
//   netplay_skip_s=10   window start after the recording's world entry (no marks)
//   netplay_preroll_s=5 recorded time played at its own pace before the window
//   netplay_wait_s=5    wait after the replaying client's own world entry
//   netplay_budget_ms=30 catch-up and seek: handler time per frame
//   netplay_exit=1      end the game process after the benchmark summary
//   netplay_autologin=0 benchmark queued: pass the login and character screens as Enter does
//                       (0.9.66; tools/bench-loop.ps1 relaunches the game after each run)
//   netplay_movetime=1  shift MSG_MOVE_* times like the receipt time
//   netplay_anim=1      the recorded movement flags on the followed player
//   netplay_slow_n=12   benchmark: the slowest frames reported in full (0.9.65, docs/bench-spikes.md)
//   netplay_spike_ms=16 benchmark: frames this long or longer compared with all frames
//   netplay_wd_ms=45    benchmark: watchdog report (stacks, Lua) of frames this long or longer (0: none)
//   netplay_wd_sample_ms=2  ... sampled this often
//   netplay_modsample=0 benchmark: /dperf modsample over each run's window (docs/hook-map.md section 7)
//   netplay_names=1     answer the client's name questions from the recording (else blocked:
//                       nameless raid frames), and send the group members' names (0.9.65)
//   netplay_target=1    the recorded target set on the client (target frame, its events)
//   netplay_clock=1     the game clock (GetGameTime) and Lua date() / time() at the recording's time
//   netplay_cursor=1    benchmark: the mouse cursor put at the top centre of the game window when the
//                       preroll starts and held there until the window ends (0: left where it is). The
//                       client picks what is under the cursor every frame while it is over the world
//                       (0x481190, 0.85 ms a frame in a raid) and not when it is elsewhere.
//   netplay_camera=1    benchmark: the camera (distance, angles relative to the player, their easing)
//                       put back at every run's catch-up end to the state it had there in the
//                       session's first run (1.0.1; the camera outlives a run's world rebuild)
//   netplay_fxflush=1   benchmark: the client's finished effects released when a run's world is
//                       cleared (1.0.1; those whose model left with the world were never freed)
#include "netrec.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <intrin.h>
#include <shellapi.h>
#include <time.h>

#include "../core/core.h"
#include "../core/game.h"
#include "../core/infolog.h"
#include "../core/lua.h"
#include "../core/settings.h"
#include "../core/shadowcall.h"
#include "../core/timing.h"
#include "benchspikes_core.h"
#include "capianim.h"
#include "framestats.h"
#include "camclock_core.h"
#include "netrec_core.h"
#include "netrec_list.h"
#include "netrec_status.h"
#include "netlog.h"
#include "perf.h"
#include "prologue_core.h"
#include "replayclock_core.h"
#include "replaysandbox.h"
#include "libdeflate.h"

namespace netrec {

namespace {

constexpr uintptr_t ADDR_PROCESS = 0x537AA0;
constexpr uintptr_t ADDR_SEND = 0x5379A0;
constexpr uintptr_t ADDR_OS_TIME_MS = 0x42C010;
constexpr uint32_t CDATASTORE_VTABLE = 0x7FF9E4;
constexpr uint16_t SMSG_CHAR_ENUM = 0x03B;

typedef uint32_t(__fastcall *ProcessFn)(uint32_t, int, uint32_t, uint32_t);
typedef uint32_t(__fastcall *SendFn)(uint32_t, int, uint32_t);
ProcessFn o_process;
SendFn o_send;

bool g_installed;
int g_cfg_rec, g_cfg_play, g_cfg_runs;
int g_autologin; // 0.9.66: netplay_autologin
int g_session;   // 0.9.68: netplay_session, every benchmark run in one game session
int g_cfg_modsample; // /dperf modsample over each run's window
int g_play_s, g_skip_s, g_preroll_s, g_wait_s, g_budget_ms, g_exit, g_movetime;
int g_anim; // netplay_anim: the recorded movement flags on the followed player
int g_slow_n, g_spike_ms, g_wd_ms, g_wd_sample_ms; // 0.9.65: benchmark spikes
int g_park_cursor;                                 // 0.9.65: netplay_cursor
int g_cfg_names, g_cfg_target, g_cfg_clock;        // 0.9.65: netplay_names, netplay_target, netplay_clock
// CMovement (the unit's +0x118): +0x10 position, +0x1C facing, +0x40 movement flags
// (unit +0x9E8 in 1.12.1: the struct is inline at unit +0x9A8; the client tests it
// with 0x20FF = move keys + jump, 0x200000 = swimming).
constexpr uint32_t MOVEMENT_FLAGS = 0x40;

char g_dir[MAX_PATH];    // WoW folder, trailing backslash
char g_rdir[MAX_PATH];   // <WoW>\Replays\ (trailing backslash)

uint32_t osTimeMs() { return fn<uint32_t(__cdecl *)()>(ADDR_OS_TIME_MS)(); }
inline int64_t tUs(int64_t t) { return (int64_t)((double)t * 1e6 / (double)timing::freq()); }
inline int64_t tFromUs(int64_t u) { return (int64_t)((double)u * (double)timing::freq() / 1e6); }

const char *baseName(const char *p) {
    const char *s = strrchr(p, '\\');
    return s ? s + 1 : p;
}

void ensureDirs() {
    CreateDirectoryA(g_rdir, nullptr);
    char r[MAX_PATH];
    snprintf(r, sizeof r, "%sResults", g_rdir);
    CreateDirectoryA(r, nullptr);
}

// --- Recorder: chunks written by a background thread ----------------------------------

constexpr uint32_t CHUNK = 1 << 20;
struct Chunk {
    Chunk *next;
    uint32_t used;
    uint8_t data[CHUNK];
};

enum RecState { REC_OFF, REC_ARMED, REC_ON };
const char *const k_rec_names[] = {"off", "armed", "on"};

CRITICAL_SECTION g_cs;       // the chunks
CRITICAL_SECTION g_write_cs; // a chunk taken and written (keeps the file order when a recording is closed)
Chunk *g_cur;                // being filled (main thread)
Chunk *g_queue_head, *g_queue_tail; // full chunks for the writer
HANDLE g_wake, g_file = INVALID_HANDLE_VALUE;
bool g_writer_started;
char g_rec_path[MAX_PATH];
RecState g_rec = REC_OFF;
bool g_mark_open, g_rec_failed;
int64_t g_rec_t0;
uint32_t g_rec_packets, g_rec_inputs, g_rec_serial;
uint32_t g_rec_trades;      // 1.0: TRADE records
TradeRecorder g_trade_rec;  // 1.0: the own side of a trade window last written
uint64_t g_rec_bytes;
int64_t g_last_flush;

// The live world (0.9.64): every server message also goes through a WorldTracker
// while playing (not during a replay), so a recording can start at once, anywhere,
// with the world as it is (recordingStart). Setting replay_live (on).
bool inflateZlib(const uint8_t *in, size_t n, uint8_t *out, size_t size);
WorldTracker g_live;
bool g_live_on;
int64_t g_live_t0, g_live_ticks; // tracker time, QPC ticks
uint32_t g_live_msgs;

DWORD WINAPI writerThread(void *) {
    for (;;) {
        WaitForSingleObject(g_wake, 1000);
        for (;;) {
            EnterCriticalSection(&g_write_cs);
            EnterCriticalSection(&g_cs);
            Chunk *c = g_queue_head;
            if (c) {
                g_queue_head = c->next;
                if (!g_queue_head) g_queue_tail = nullptr;
            }
            LeaveCriticalSection(&g_cs);
            if (!c) {
                LeaveCriticalSection(&g_write_cs);
                break;
            }
            DWORD w = 0;
            if (g_file != INVALID_HANDLE_VALUE && !WriteFile(g_file, c->data, c->used, &w, nullptr))
                g_rec_failed = true;
            LeaveCriticalSection(&g_write_cs);
            free(c);
        }
    }
}

// Under g_cs.
void queueCurrent() {
    if (!g_cur || !g_cur->used) return;
    g_cur->next = nullptr;
    if (g_queue_tail) g_queue_tail->next = g_cur;
    else g_queue_head = g_cur;
    g_queue_tail = g_cur;
    g_cur = nullptr;
    SetEvent(g_wake);
}

bool openRecording() {
    ensureDirs();
    SYSTEMTIME st;
    GetLocalTime(&st);
    snprintf(g_rec_path, sizeof g_rec_path, "%s%04u-%02u-%02u_%02u%02u%02u.bin", g_rdir, st.wYear, st.wMonth,
             st.wDay, st.wHour, st.wMinute, st.wSecond);
    HANDLE f = CreateFileA(g_rec_path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        LOG("netrec: cannot create %s (error %lu); not recording", g_rec_path, GetLastError());
        g_rec = REC_OFF;
        return false;
    }
    uint8_t h[HEADER_BYTES];
    writeHeader(h);
    DWORD w;
    WriteFile(f, h, sizeof h, &w, nullptr);
    EnterCriticalSection(&g_write_cs);
    g_file = f;
    LeaveCriticalSection(&g_write_cs);
    g_rec_t0 = g_last_flush = timing::now();
    g_rec_packets = g_rec_inputs = g_rec_trades = 0;
    g_trade_rec = TradeRecorder{};
    g_rec_bytes = HEADER_BYTES;
    g_rec_failed = g_mark_open = false;
    g_rec_serial++;
    if (!g_writer_started) {
        g_writer_started = true;
        g_wake = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        HANDLE t = CreateThread(nullptr, 0, &writerThread, nullptr, 0, nullptr);
        if (t) {
            SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL);
            CloseHandle(t);
        }
    }
    g_rec = REC_ON;
    LOG("netrec: recording to %s", g_rec_path);
    return true;
}

uint64_t recUs() { return (uint64_t)tUs(timing::now() - g_rec_t0); }

// Appends one record (head + up to two body parts).
void append(uint8_t type, const void *a, uint32_t an, const void *b, uint32_t bn) {
    uint32_t body = an + bn, total = HEAD_BYTES + body;
    if (total > CHUNK) return;
    EnterCriticalSection(&g_cs);
    if (g_cur && g_cur->used + total > CHUNK) queueCurrent();
    if (!g_cur) {
        g_cur = (Chunk *)malloc(sizeof(Chunk));
        if (!g_cur) {
            LeaveCriticalSection(&g_cs);
            g_rec_failed = true;
            return;
        }
        g_cur->used = 0;
    }
    uint8_t *p = g_cur->data + g_cur->used;
    writeHead(p, type, body, recUs());
    if (an) memcpy(p + HEAD_BYTES, a, an);
    if (bn) memcpy(p + HEAD_BYTES + an, b, bn);
    g_cur->used += total;
    g_rec_bytes += total;
    LeaveCriticalSection(&g_cs);
}

// A fight's start (kind 1, with its name: a boss) or end (2); 0 toggles. A start
// while a fight is open ends it first. False: an end with no fight open.
char g_mark_name[32];
bool addMark(int kind = 0, const char *name = nullptr) {
    if (kind == 0) kind = g_mark_open ? 2 : 1;
    if (kind == 2 && !g_mark_open) return false;
    if (kind == 1 && g_mark_open) addMark(2);
    uint32_t id = kind == 1 ? MARK_START : MARK_STOP;
    uint32_t n = 0;
    if (kind == 1 && name) {
        n = (uint32_t)strlen(name);
        if (n > sizeof g_mark_name - 1) n = sizeof g_mark_name - 1;
    }
    append(REC_MARK, &id, 4, name, n);
    g_mark_open = kind == 1;
    if (kind == 1) {
        memcpy(g_mark_name, name ? name : "", n);
        g_mark_name[n] = 0;
    }
    LOG("netrec: mark %s%s%s at %.1f s", kind == 1 ? "start" : "stop", kind == 1 && n ? " " : "",
        kind == 1 ? g_mark_name : "", recUs() / 1e6);
    return true;
}

netrec_list::Cache &recordingsList(); // the recordings list (below)

// Everything still in memory goes to the file, then it is closed.
void closeRecording(const char *why) {
    if (g_rec == REC_ARMED) {
        g_rec = REC_OFF;
        LOG("netrec: no longer waiting for a world entry (%s)", why);
        return;
    }
    if (g_rec != REC_ON) return;
    if (g_mark_open) addMark(2); // a fight left open ends here
    g_rec = REC_OFF;
    EnterCriticalSection(&g_write_cs); // the writer is between chunks
    EnterCriticalSection(&g_cs);
    queueCurrent();
    Chunk *c = g_queue_head;
    g_queue_head = g_queue_tail = nullptr;
    LeaveCriticalSection(&g_cs);
    while (c) {
        Chunk *n = c->next;
        DWORD w = 0;
        if (!WriteFile(g_file, c->data, c->used, &w, nullptr)) g_rec_failed = true;
        free(c);
        c = n;
    }
    CloseHandle(g_file);
    g_file = INVALID_HANDLE_VALUE;
    LeaveCriticalSection(&g_write_cs);
    LOG("netrec: recording stopped (%s): %s, %.1f s, %u messages, %u inputs, %u trade states, %.1f MB%s", why,
        g_rec_path, recUs() / 1e6, g_rec_packets, g_rec_inputs, g_rec_trades, g_rec_bytes / 1048576.0,
        g_rec_failed ? ", WRITE ERRORS" : "");
    recordingsList().list(nullptr, nullptr); // 1.0: read for the list now, in the background
}

uint16_t messageOp(uint32_t msg) {
    const uint8_t *s = (const uint8_t *)msg;
    const uint8_t *buf;
    uint32_t base, size, read;
    memcpy(&buf, s + 4, 4);
    memcpy(&base, s + 8, 4);
    memcpy(&size, s + 0x10, 4);
    memcpy(&read, s + 0x14, 4);
    if (!buf || read < base || read + 2 > size) return 0;
    return get16(buf + (read - base));
}

void recordMessage(uint32_t tick, uint32_t msg) {
    const uint8_t *s = (const uint8_t *)msg;
    const uint8_t *buf;
    uint32_t base, size, read;
    memcpy(&buf, s + 4, 4);
    memcpy(&base, s + 8, 4);
    memcpy(&size, s + 0x10, 4);
    memcpy(&read, s + 0x14, 4);
    if (!buf || read < base || read + 2 > size) return;
    uint32_t pre[2] = {tick, osTimeMs()};
    append(REC_PACKET, pre, 8, buf + (read - base), size - read);
    g_rec_packets++;
}

// A server message into the live world (main thread, outermost messages, as recorded).
void liveFeed(uint32_t tick, uint32_t msg) {
    const uint8_t *s = (const uint8_t *)msg;
    const uint8_t *buf;
    uint32_t base, size, read;
    memcpy(&buf, s + 4, 4);
    memcpy(&base, s + 8, 4);
    memcpy(&size, s + 0x10, 4);
    memcpy(&read, s + 0x14, 4);
    if (!buf || read < base || read + 2 > size) return;
    int64_t t0 = timing::now();
    Rec r;
    memset(&r, 0, sizeof r);
    r.type = REC_PACKET;
    r.us = (uint64_t)tUs(t0 - g_live_t0);
    r.tick = tick, r.osms = osTimeMs();
    r.msg = buf + (read - base), r.msg_size = size - read, r.op = get16(r.msg);
    g_live.feed(r, 0);
    g_live_msgs++;
    g_live_ticks += timing::now() - t0;
}

void recordNote(uint8_t kind, const char *text) {
    if (g_rec != REC_ON || !text) return;
    uint32_t n = (uint32_t)strlen(text);
    if (n > 200) n = 200;
    append(REC_NOTE, &kind, 1, text, n);
}

bool isEntryOp(uint16_t op) {
    return op == SMSG_TRANSFER_PENDING || op == SMSG_NEW_WORLD || op == SMSG_LOGIN_VERIFY_WORLD;
}

// 0.9.68: the unit the player controls (mind control, a possessed unit), from the live
// SMSG_CLIENT_CONTROL_UPDATE messages: recorded every frame (REC_MOVER), since the
// server never sends the controlling client that unit's movement.
ControlTracker g_ctrl;

void trackControl(uint32_t msg) {
    const uint8_t *s = (const uint8_t *)msg;
    const uint8_t *buf;
    uint32_t base, size, read;
    memcpy(&buf, s + 4, 4);
    memcpy(&base, s + 8, 4);
    memcpy(&size, s + 0x10, 4);
    memcpy(&read, s + 0x14, 4);
    if (!buf || read < base || read + 2 > size) return;
    const uint8_t *m = buf + (read - base);
    uint16_t op = get16(m);
    if (isEntryOp(op)) {
        g_ctrl.mover = 0;
        return;
    }
    uint64_t g;
    bool allow;
    if (op != SMSG_CLIENT_CONTROL_UPDATE || !controlUpdate(m, size - read, &g, &allow)) return;
    uint64_t before = g_ctrl.mover;
    g_ctrl.update(g, allow, wow::getPlayerGUID());
    if (g_ctrl.mover != before) LOG("netrec: controlled unit %016llX", (unsigned long long)g_ctrl.mover);
}

FrameRec currentFrame() {
    FrameRec f;
    memset(&f, 0, sizeof f);
    bool world = wow::isInGame();
    f.flags = (uint8_t)((world ? FRAME_IN_WORLD : 0) | (fstats::loadingScreen() ? FRAME_LOADING : 0));
    if (!world) return f;
    f.player = wow::getPlayerGUID();
    f.map = wow::getMapId();
    uint32_t obj = wow::getObjectByGUID(f.player);
    if (!obj) return f;
    uint32_t m = rd<uint32_t>(obj + addr::UNIT_MOVEMENT_OFFSET);
    if (wow::isValidPtr(m)) {
        f.x = rd<float>(m + addr::MOVEMENT_POS_X);
        f.y = rd<float>(m + addr::MOVEMENT_POS_Y);
        f.z = rd<float>(m + addr::MOVEMENT_POS_Z);
        f.facing = rd<float>(m + 0x1C);
        f.move_flags = rd<uint32_t>(m + MOVEMENT_FLAGS);
    }
    uint32_t d = rd<uint32_t>(obj + addr::OBJECT_DATA_OFFSET);
    if (wow::isValidPtr(d)) f.target = rd<uint64_t>(d + 0x10 * 4); // UNIT_FIELD_TARGET
    return f;
}

// The controlled unit's position, before the frame it belongs to (the replay attaches a
// MOVER to the FRAME after it).
void recordMover() {
    if (!g_ctrl.mover) return;
    uint32_t obj = wow::getObjectByGUID(g_ctrl.mover);
    if (!obj) return;
    uint32_t m = rd<uint32_t>(obj + addr::UNIT_MOVEMENT_OFFSET);
    if (!wow::isValidPtr(m)) return;
    MoverRec v;
    v.guid = g_ctrl.mover;
    v.x = rd<float>(m + addr::MOVEMENT_POS_X);
    v.y = rd<float>(m + addr::MOVEMENT_POS_Y);
    v.z = rd<float>(m + addr::MOVEMENT_POS_Z);
    v.facing = rd<float>(m + 0x1C);
    v.move_flags = rd<uint32_t>(m + MOVEMENT_FLAGS);
    uint8_t body[MOVER_BODY];
    writeMoverBody(body, v);
    append(REC_MOVER, body, MOVER_BODY, nullptr, 0);
}

// 1.0: the recording player's own side of a trade window (netrec_core.h "Trades"): the
// client keeps it itself, the server never sends it. Recorded when it changes, written
// back into the client in a replay. g_trade_ok: the client code that keeps it is the
// one these addresses were read from (another DLL may have changed it).
constexpr uintptr_t TRADE_TRADER = 0xB71728;       // u64, 0: no window
constexpr uintptr_t TRADE_OWN_ITEMS = 0xB716D0;    // u64 x 7
constexpr uintptr_t TRADE_OWN_MONEY = 0xC4BE70;    // u32
constexpr uintptr_t TRADE_OWN_ACCEPTED = 0xB71730; // u32
constexpr uintptr_t TRADE_TARGET_ACCEPTED = 0xB71734;
constexpr uintptr_t TRADE_OWN_MONEY_SHOWN = 0xB71740; // what PLAYER_TRADE_MONEY last told the UI
constexpr uintptr_t FN_SIGNAL_EVENT = 0x703E50;       // __fastcall(id)
constexpr uintptr_t FN_SIGNAL_EVENT_ARGS = 0x703F50;  // cdecl(id, format, ...)
constexpr uintptr_t FMT_D = 0x835154, FMT_DD = 0x82E284; // "%d", "%d%d"
constexpr uint32_t EVENT_PLAYER_MONEY = 0xC8, EVENT_TRADE_ACCEPT_UPDATE = 0x142,
                   EVENT_TRADE_PLAYER_ITEM_CHANGED = 0x144, EVENT_PLAYER_TRADE_MONEY = 0x146;
bool g_trade_ok;
uint32_t g_trades_applied; // TRADE records written into the client (log)

bool tradeLayoutOk() {
    struct Site {
        uintptr_t at;
        uint8_t bytes[16];
        size_t n;
    } const sites[] = {
        // 0x4BF549 (OPEN_WINDOW): mov [0xB71728], ecx
        {0x4BF549, {0x89, 0x0D, 0x28, 0x17, 0xB7, 0x00}, 6},
        // 0x4BFAC1 (own slot set): mov [esi*8+0xB716D0], edi ... push "%d"; push 0x144
        {0x4BFAC1, {0x89, 0x3C, 0xF5, 0xD0, 0x16, 0xB7, 0x00}, 7},
        {0x4BFAE5, {0x68, 0x54, 0x51, 0x83, 0x00, 0x68, 0x44, 0x01, 0x00, 0x00, 0xE8}, 11},
        // 0x4BF249 (own accept): mov eax, [0xB71734]; push eax; push esi; push "%d%d"; push 0x142
        {0x4BF249, {0xA1, 0x34, 0x17, 0xB7, 0x00, 0x50, 0x56, 0x68, 0x84, 0xE2, 0x82, 0x00, 0x68, 0x42, 0x01, 0x00}, 16},
        // 0x5D45B1 (own money): mov [0xC4BE70], edi
        {0x5D45B1, {0x89, 0x3D, 0x70, 0xBE, 0xC4, 0x00}, 6},
        // 0x4BF4A1: mov ecx, 0x146 (PLAYER_TRADE_MONEY); mov [0xB71740], eax
        {0x4BF4A1, {0xB9, 0x46, 0x01, 0x00, 0x00, 0xA3, 0x40, 0x17, 0xB7, 0x00}, 10},
    };
    for (const auto &s : sites)
        if (memcmp((const void *)s.at, s.bytes, s.n) != 0) return false;
    return true;
}

TradeRec clientTrade() {
    TradeRec t;
    t.trader = rd<uint64_t>(TRADE_TRADER);
    for (int i = 0; i < TRADE_SLOTS; i++) t.items[i] = rd<uint64_t>(TRADE_OWN_ITEMS + 8 * i);
    t.money = rd<uint32_t>(TRADE_OWN_MONEY);
    t.accepted = rd<uint32_t>(TRADE_OWN_ACCEPTED);
    return t;
}

void recordTrade() {
    if (!g_trade_ok) return;
    TradeRec t = clientTrade();
    if (!g_trade_rec.update(t)) return;
    uint8_t body[TRADE_BODY];
    writeTradeBody(body, t);
    append(REC_TRADE, body, TRADE_BODY, nullptr, 0);
    g_rec_trades++;
}

void recordFrame() {
    recordTrade(); // 1.0: before the frame, as the MOVER record
    recordMover();
    uint8_t body[FRAME_BODY_V2];
    writeFrameBody(body, currentFrame());
    append(REC_FRAME, body, FRAME_BODY_V2, nullptr, 0);
    int64_t now = timing::now();
    if (tUs(now - g_last_flush) > 1000000) { // a second's worth goes to disk even in quiet times
        g_last_flush = now;
        EnterCriticalSection(&g_cs);
        queueCurrent();
        LeaveCriticalSection(&g_cs);
    }
}

// A recording from now: a world entry where the player stands, the live world as it
// is, then on (recordingStart, netrec_core.h). False when the live world is not
// known (no world entry seen since the game started, replay_live=0) or the game is
// not in the world: the recording then waits for the next world entry.
bool startRecordingNow() {
    if (!g_live_on || !g_live.have_entry || !wow::isInGame() || fstats::loadingScreen()) return false;
    FrameRec f = currentFrame();
    if (!(f.flags & FRAME_IN_WORLD) || !f.player) return false;
    int64_t t0 = timing::now();
    uint32_t osms = osTimeMs();
    uint32_t tick = g_live.last_tick + (osms - g_live.last_osms); // the handlers' clock, now
    std::vector<WorldMsg> start = recordingStart(g_live, f.map, f.x, f.y, f.z, f.facing, tick, osms);
    if (!openRecording()) return false;
    size_t bytes = 0;
    for (const auto &m : start) {
        uint32_t pre[2] = {m.tick, m.osms};
        append(REC_PACKET, pre, 8, m.bytes.data(), (uint32_t)m.bytes.size());
        g_rec_packets++;
        bytes += m.bytes.size();
    }
    recordFrame();
    LOG("netrec: recording from now: %u objects, %u moves, %u messages (%.0f KB) for the world in %.1f ms; live world "
        "so far: %u messages, %.1f ms",
        (unsigned)g_live.objs.size(), (unsigned)g_live.moves.size(), (unsigned)start.size(), bytes / 1024.0,
        timing::ms(timing::now() - t0), g_live_msgs, timing::ms(g_live_ticks));
    return true;
}

// --- Replay ----------------------------------------------------------------------------------

enum State { IDLE, WAITING, FEEDING_ENTRY, PLAYING, DONE, FAILED };
const char *const k_state_names[] = {"idle", "waiting", "entry", "playing", "done", "failed"};

State g_state = IDLE;
uint32_t g_replays;    // replays started in this game process
bool g_starting;       // from the click to the replay playing: step() also writes to the info log
bool g_watch;          // watch replay (DucielReplay) rather than the benchmark
bool g_replaying;      // live world messages dropped, sends blocked
bool g_feeding;        // a recorded message is going through the detour
uint32_t g_client;     // NetClient, from the live messages
int g_depth;
char g_msg[256];
char g_play_path[MAX_PATH];
HANDLE g_map_file = INVALID_HANDLE_VALUE, g_mapping;
const uint8_t *g_data;
size_t g_size;
Plan g_plan;
FileInfo g_info;
Reader g_rd, g_frames;
Rec g_pending;      // next packet record not yet fed
bool g_have_pending;
Rec g_fr_prev, g_fr_next;
FrameRec g_fp_prev, g_fp_next;
MoverRec g_mv_prev, g_mv_next; // 0.9.68: the controlled unit of those frames (guid 0: none)
bool g_have_fr_prev, g_have_fr_next;
uint32_t g_cur_move_flags;
uint64_t g_fed_us;  // recorded time fed so far
int64_t g_wait_until;
uint32_t g_fed, g_dropped_live, g_blocked, g_skipped;
uint32_t g_world_frames; // in-world frames since the client's own world entry
uint8_t *g_scratch;      // a writable copy of the message being fed
// The replay clock: recorded time = g_rec0 + (now - g_wall0) * g_speed while it runs.
int64_t g_wall0;
uint64_t g_rec0;
double g_speed = 1;
bool g_paused;
bool g_seeking;       // feeding as fast as the budget allows up to g_seek_us
uint64_t g_seek_us;
bool g_caught_up;
// 0.9.64: after a SMSG_NEW_WORLD the client loads the map and answers
// MSG_MOVE_WORLDPORT_ACK; only then does a server send the player's create
// block, and the client stays out of the world until that block comes.
volatile bool g_worldport_ack;
bool g_wait_ack;
bool g_snap_ready; // a save state waits for the entry's world port ack (feedSnapshot)
// 0.9.64: a world change inside a watch replay. The client loads the new map in a
// callback its SMSG_NEW_WORLD handler schedules (0x401B00 -> 0x4200A0 -> 0x401BC0);
// that load draws loading-screen frames itself, so SceneEnd (and replayFrame) is
// called again from inside it. Nothing is fed and the player is not moved then.
typedef uint32_t(__fastcall *WorldLoadFn)(uint32_t, uint32_t); // ret, no stack arguments
WorldLoadFn o_world_load;
constexpr uintptr_t ADDR_WORLD_LOAD = 0x401BC0;
int g_world_load_depth;
bool g_in_replay_frame;
uint32_t g_nested_frames; // replay frames skipped while inside the world load or a feed
uint64_t g_after_entry_us; // watch: where the recording is in the world again after a world change
int64_t g_entry_t;         // when the world entry was fed
uint32_t g_sends_logged;
bool g_bench_changed; // Replays\bench.txt rewritten
int g_seek_budget_ms; // netplay_seek_budget_ms: watch replay seeks and rewinds
uint64_t g_feed_us;   // the record being fed (its recorded time)
uint64_t g_rewind_to; // FEEDING_ENTRY of a rewind: where to go after the entry
bool g_rewinding;
// 1.2: a rewind's save state being read, a slice per frame (rewindFrame); the replay
// stands still meanwhile (clockUs).
SnapshotBuild *g_build;
int64_t g_build_t;
uint32_t g_build_frames;
double g_build_ms; // the reading's own time (the frames' slices)
uint32_t g_rewinds, g_seek_skipped;
// 0.9.68: leaving a watch replay (DucielReplay's "Leave"): the client logs out to the
// character screen; only the logout messages pass (leaveSend, leaveReceive); the
// SavedVariables save of that logout is skipped (the addons hold the replayed world).
bool g_leaving;
bool g_skip_sv;
typedef void(__cdecl *SaveVarsFn)();
SaveVarsFn o_save_vars;
constexpr uintptr_t ADDR_SAVE_VARIABLES = 0x51F650; // every addon's SavedVariables (from 0x490BD0, leaving the world)

// The client's clock during a watch replay (0.9.64). OsGetAsyncTimeMs (0x42B790,
// called through the 0x42C010 thunk from 332 places) is the one source of game
// time: frame time, GetTime, cooldowns, aura durations, cast bars, animations,
// splines. While the replay plays, it follows the replay clock (virtual = recorded
// ms + a constant): paused, everything time-based stops; at x2 it runs at x2; a seek
// moves it with each fed message, so timers are right after it. While a map loads
// it runs at real speed, and it never goes back, from one replay to the next either
// (1.2, replayclock_core.h: the game froze). Off in a benchmark.
typedef uint64_t(__cdecl *OsTimeFn)();
OsTimeFn o_ostime;
constexpr uintptr_t ADDR_OS_TIME_REAL = 0x42B790;
replayclock::Clock g_virt;
// 1.3.1: the connection's ping keeps the PC's clock (replayclock_core.h, "The connection's ping").
typedef void(__fastcall *PingTimerFn)(uint32_t client, int);
typedef void(__fastcall *PongFn)(uint32_t client, int, uint32_t store);
PingTimerFn o_ping_timer;
PongFn o_pong;
constexpr uintptr_t ADDR_PING_TIMER = 0x537FF0; // sends CMSG_PING when it is time; network thread
constexpr uintptr_t ADDR_PONG = 0x537D60;       // SMSG_PONG: notes the latency; network thread
constexpr uint32_t CLIENT_LAST_PING = 0x1A64;
replayclock::PingThreads g_ping;
bool g_in_camera;      // the camera update has its own clock: it can be moved while paused
camclock::Clock g_camclock;

// Freecam (0.9.64): an offset added to the camera after the client's update
// (0x511BC0, __fastcall(0, camera), called once per world update at 0x483094),
// moved with keys; the camera keeps orbiting with the mouse, and the map loads
// around it.
typedef void(__fastcall *CameraFn)(uint32_t, uint32_t);
CameraFn o_camera;
constexpr uintptr_t ADDR_CAMERA_UPDATE = 0x511BC0;
bool g_freecam, g_freecam_keys;
bool g_fc_placed;   // g_fc_pos and the angles set from the camera
float g_fc_pos[3], g_fc_fwd[3] = {1, 0, 0};
float g_fc_yaw, g_fc_pitch;          // the freecam's own view
float g_fc_cyaw, g_fc_cpitch;        // the client camera's view last frame
bool g_fc_matrix_ok = true;          // the camera matrix is as expected (else the client's angle stays)
int g_fc_layout = -1;                // the client's matrix: 1 forward = first row, 0 = first column, -1 not known yet
float g_fc_written[3];               // the forward axis the freecam wrote last frame
// The player's movement keys (from its bindings, set by the addon): forward,
// back, left, right, up; down is Ctrl.
enum { FC_FWD, FC_BACK, FC_LEFT, FC_RIGHT, FC_UP, FC_DIRS };
constexpr int FC_KEYS = 8;
uint8_t g_fc_keys[FC_DIRS][FC_KEYS];
int64_t g_fc_last;
HWND g_hwnd;
WNDPROC g_old_wndproc;
bool g_wnd_unicode;
// Window measurement (benchmark).
bool g_measuring;
int64_t g_last_frame_t;
FrameHist g_hist;
fstats::Frame g_tot0, g_tot1;
uint32_t g_frames0, g_frames1;
bool g_counting0;
// 1.0: CPU over the window, read at its start and end only (nothing per frame): the main
// thread's cycles (QueryThreadCycleTime, TSC ticks while it runs: not the time it waits for
// the GPU or is preempted), the process's CPU time (worker threads too), the whole system's
// busy time (other programs: a disturbed run), and the frames the game window was not in front.
struct CpuMark {
    ULONG64 thread_cycles;
    uint64_t tsc;
    int64_t qpc;
    uint64_t proc_100ns, sys_busy_100ns;
    bool ok;
};
CpuMark g_cpu0, g_cpu1;
uint32_t g_bg_frames;
int g_run_in_proc; // benchmark runs started in this game process (1 = its first: cold)
inline uint64_t ft64(const FILETIME &f) { return (uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime; }
void cpuMark(CpuMark &m) {
    FILETIME c, e, k, u, si, sk, su;
    m.ok = QueryThreadCycleTime(GetCurrentThread(), &m.thread_cycles) != 0;
    m.tsc = __rdtsc();
    m.qpc = timing::now();
    m.proc_100ns = GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u) ? ft64(k) + ft64(u) : 0;
    m.sys_busy_100ns = GetSystemTimes(&si, &sk, &su) ? ft64(sk) + ft64(su) - ft64(si) : 0; // kernel includes idle
    m.ok = m.ok && m.proc_100ns && m.sys_busy_100ns;
}
struct CpuWindow {
    double main_ms, proc_ms, other_pct; // per frame, per frame, % of all cores used by other processes
    bool ok;
};
CpuWindow cpuWindow(uint32_t frames) {
    CpuWindow w = {0, 0, 0, false};
    if (!g_cpu0.ok || !g_cpu1.ok || !frames) return w;
    double secs = (double)(g_cpu1.qpc - g_cpu0.qpc) / (double)timing::freq();
    if (secs <= 0) return w;
    double tsc_hz = (double)(g_cpu1.tsc - g_cpu0.tsc) / secs; // the rate thread cycles are counted at
    if (tsc_hz <= 0) return w;
    w.main_ms = (double)(g_cpu1.thread_cycles - g_cpu0.thread_cycles) / tsc_hz * 1000.0 / frames;
    double proc_s = (double)(g_cpu1.proc_100ns - g_cpu0.proc_100ns) / 1e7;
    double sys_s = (double)(g_cpu1.sys_busy_100ns - g_cpu0.sys_busy_100ns) / 1e7;
    w.proc_ms = proc_s * 1000.0 / frames;
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    double cores = si.dwNumberOfProcessors ? si.dwNumberOfProcessors : 1;
    double other = (sys_s - proc_s) / (secs * cores) * 100.0;
    w.other_pct = other > 0 ? other : 0;
    w.ok = true;
    return w;
}

// Inputs and marks met while feeding, for the addon.
struct Event {
    uint32_t seq;
    uint64_t us;
    uint8_t kind; // InputKind, or EV_MARK
    uint32_t id;
    uint64_t guid;
    uint8_t bag, slot;
};
constexpr uint8_t EV_MARK = 100;
constexpr int EVENTS = 128;
Event g_events[EVENTS];
uint32_t g_event_seq;

void pushEvent(const Event &e) {
    Event &d = g_events[g_event_seq % EVENTS];
    d = e;
    d.seq = ++g_event_seq;
}

// 1.2: a step of a replay. Logs\ducielperf.log is replaced at every launch, so while a replay
// starts its steps also go to Logs\ducielperf_info.log (one write per line, with the process id:
// they outlive a game that is killed), and the freeze watchdog's reports quote the last one.
void step(const char *fmt, ...) {
    char text[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    LOG("netplay: %s", text);
    if (g_starting) infolog::event("replay: %s", text);
    fstats::wd::setNote(text);
}

void endProcess(const char *why) {
    LOG("netplay: ending the game process (%s)", why);
    log_close();
    TerminateProcess(GetCurrentProcess(), 0);
}

void fail(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_msg, sizeof g_msg, fmt, ap);
    va_end(ap);
    g_starting = true; // always in the info log
    step("failed: %s", g_msg);
    g_starting = false;
    g_state = FAILED;
    g_virt.letGo(); // the client's clock at real speed again
    if (g_replaying && !g_watch && g_exit) endProcess("benchmark failed; the world is half replayed");
}

// The message goes through the same detour as a live one (framestats times it).
uint32_t __fastcall processDetour(uint32_t client, int edx, uint32_t tick, uint32_t msg);

constexpr uint32_t SCRATCH = 0x40000;

// Feeds the n bytes already in g_scratch (opcode first).
void feedScratch(uint32_t n, uint32_t tick) {
    if (!g_client) return;
    struct {
        uint32_t vtbl;
        uint8_t *buf;
        uint32_t base, alloc, size, read;
    } store = {CDATASTORE_VTABLE, g_scratch, 0, 0xFFFFFFFF, n, 0};
    g_feeding = true;
    processDetour(g_client, 0, tick, (uint32_t)(uintptr_t)&store);
    g_feeding = false;
}

void feedMessage(const uint8_t *m, uint32_t n, uint32_t tick) {
    if (n > SCRATCH) return;
    memcpy(g_scratch, m, n);
    feedScratch(n, tick);
}

// --- Names, clock, target (0.9.65, netrec_core.h "Names and the game clock") ----------------

std::unordered_map<uint64_t, std::vector<uint8_t>> g_names; // the recording's name responses, first per GUID
std::unordered_map<uint64_t, std::string> g_member_names;   // names in the recording's group lists
std::unordered_set<uint64_t> g_names_fed, g_names_none;
std::vector<uint64_t> g_name_wait; // asked by the client, or group members, not answered yet
uint32_t g_names_recorded, g_names_built;
struct ClockMsg {
    uint64_t us;
    uint32_t packed;
    uint8_t speed[4];
};
std::vector<ClockMsg> g_clocks; // the recording's SMSG_LOGIN_SETTIMESPEED
time_t g_rec_epoch;                // the recording's start, from its file name (local time)
bool g_have_wall;
uint64_t g_target_applied;
void registerReplayClock(); // Lua date() / time() (below)
bool g_target_set;

// Every name response, group list member and game clock of the recording (once per replay).
void indexRecording() {
    g_names.clear(), g_member_names.clear(), g_names_fed.clear(), g_names_none.clear(), g_name_wait.clear();
    g_clocks.clear();
    g_names_recorded = g_names_built = 0;
    g_target_applied = 0, g_target_set = false;
    int64_t t0 = timing::now();
    Reader r;
    if (!r.open(g_data, g_size)) return;
    Rec x;
    std::vector<std::pair<uint64_t, std::string>> ms;
    uint32_t lists = 0;
    while (r.next(x)) {
        if (x.type != REC_PACKET) continue;
        if (x.op == SMSG_NAME_QUERY_RESPONSE) {
            uint64_t g = nameResponseGuid(x.msg, x.msg_size);
            if (g && !g_names.count(g)) g_names[g].assign(x.msg, x.msg + x.msg_size);
        } else if (x.op == SMSG_GROUP_LIST && groupMembers(x.msg, x.msg_size, ms)) {
            lists++;
            for (const auto &m : ms) g_member_names[m.first] = m.second;
        } else if (x.op == SMSG_LOGIN_SETTIMESPEED && x.msg_size >= 10) {
            ClockMsg c;
            c.us = x.us, c.packed = get32(x.msg + 2);
            memcpy(c.speed, x.msg + 6, 4);
            g_clocks.push_back(c);
        }
    }
    // The recording's start: its file name is the local date and time it was opened.
    int Y, M, D, h, m, sec;
    g_have_wall = sscanf(baseName(g_play_path), "%4d-%2d-%2d_%2d%2d%2d", &Y, &M, &D, &h, &m, &sec) == 6;
    if (g_have_wall) {
        struct tm tm;
        memset(&tm, 0, sizeof tm);
        tm.tm_year = Y - 1900, tm.tm_mon = M - 1, tm.tm_mday = D, tm.tm_hour = h, tm.tm_min = m, tm.tm_sec = sec;
        tm.tm_isdst = -1;
        g_rec_epoch = mktime(&tm);
        g_have_wall = g_rec_epoch != (time_t)-1;
    }
    LOG("netplay: recording indexed in %.0f ms: %u name responses, %u group members (%u group lists), %u game clock "
        "messages; start %s",
        timing::ms(timing::now() - t0), (unsigned)g_names.size(), (unsigned)g_member_names.size(), lists,
        (unsigned)g_clocks.size(), g_have_wall ? "from the file name" : "unknown (file renamed?)");
}

// The client gets the name of `g` (once): the recording's answer, else one built from the
// group list's name and the player's object. False: not possible yet (no object).
bool feedName(uint64_t g) {
    if (!g || g_names_fed.count(g) || g_names_none.count(g)) return true;
    auto it = g_names.find(g);
    if (it != g_names.end()) {
        feedMessage(it->second.data(), (uint32_t)it->second.size(), osTimeMs());
        g_names_fed.insert(g);
        g_names_recorded++;
        return true;
    }
    auto m = g_member_names.find(g);
    if (m == g_member_names.end()) {
        g_names_none.insert(g); // the recording never names it: the client keeps asking in vain
        return true;
    }
    uint32_t d = wow::getDescriptor(wow::getObjectByGUID(g));
    if (!d) return false;
    uint32_t b0 = rd<uint32_t>(d + 0x24 * 4); // UNIT_FIELD_BYTES_0: race, class, gender, power type
    uint32_t race = b0 & 0xFF, cls = (b0 >> 8) & 0xFF, gender = (b0 >> 16) & 0xFF;
    if (!race || !cls) return false;
    std::vector<uint8_t> msg = nameResponse(g, m->second, race, gender, cls);
    feedMessage(msg.data(), (uint32_t)msg.size(), osTimeMs());
    g_names_fed.insert(g);
    g_names_built++;
    return true;
}

void waitName(uint64_t g) {
    if (!g || g_names_fed.count(g) || g_names_none.count(g) || g_name_wait.size() >= 1024) return;
    for (uint64_t w : g_name_wait)
        if (w == g) return;
    g_name_wait.push_back(g);
}

// Once per replay frame: the names asked for since (not from inside a send or a message).
void answerNames() {
    if (!g_cfg_names || g_name_wait.empty()) return;
    size_t k = 0;
    for (size_t i = 0; i < g_name_wait.size(); i++)
        if (!feedName(g_name_wait[i])) g_name_wait[k++] = g_name_wait[i]; // its object is not there yet
    g_name_wait.resize(k);
}

// The game clock at recording time `at`: the nearest SMSG_LOGIN_SETTIMESPEED of the
// recording (the last before, else the first after), moved to `at`.
void feedClock(uint64_t at) {
    if (!g_cfg_clock || g_clocks.empty()) return;
    const ClockMsg *c = &g_clocks[0];
    for (const auto &x : g_clocks)
        if (x.us <= at) c = &x;
    uint8_t m[10] = {(uint8_t)SMSG_LOGIN_SETTIMESPEED, (uint8_t)(SMSG_LOGIN_SETTIMESPEED >> 8)};
    put32(m + 2, shiftGameTime(c->packed, ((int64_t)at - (int64_t)c->us) / 1000000));
    memcpy(m + 6, c->speed, 4);
    feedMessage(m, sizeof m, osTimeMs());
}

// The recorded player's target on the client (CGGameUI target 0x493540, __stdcall(lo, hi);
// 0 clears it; what it sends is blocked). Set when it changes and its unit exists.
constexpr uintptr_t FN_SET_TARGET = 0x493540;
void applyTarget(uint64_t t) {
    if (!g_cfg_target || (g_target_set && t == g_target_applied)) return;
    if (t && !wow::getObjectByGUID(t)) return; // not created yet: next frame
    fn<void(__stdcall *)(uint32_t, uint32_t)>(FN_SET_TARGET)((uint32_t)t, (uint32_t)(t >> 32));
    g_target_applied = t, g_target_set = true;
}

// SMSG_LOOT_RESPONSE opens the loot window only for the object the client asked to loot
// (CMSG_LOOT), kept in the active player at +0x1D28 (handler 0x5EB900: another GUID, or
// none, is answered with CMSG_LOOT_RELEASE and no window, except pickpocket, fishing
// and disenchant loot). In a replay nothing was asked: the recorded response's object
// is set there before it is fed, as if the recorded player had asked.
constexpr uint32_t PLAYER_LOOT_GUID = 0x1D28;
void lootRequested(uint64_t g) {
    uint32_t me = g ? wow::getObjectByGUID(wow::getPlayerGUID()) : 0;
    if (me) *(uint64_t *)(uintptr_t)(me + PLAYER_LOOT_GUID) = g;
}

// A TRADE record of the replay (1.0): the recorded own side into the client, as its own
// functions write it (0x4BFA70 an item, 0x5D4500 the money, 0x4BF230 "accepted"), with
// their UI events, but without what they send (blocked anyway) or check (the cursor,
// the bags of the character replaying: the items are the recorded player's).
void applyTrade(const TradeRec &rec) {
    if (!g_trade_ok || !g_replaying) return;
    TradeRec cur = clientTrade();
    TradeChanges c = tradeChanges(cur, rec);
    if (!c.count) return;
    auto signalArgs = fn<void(__cdecl *)(uint32_t, uint32_t, ...)>(FN_SIGNAL_EVENT_ARGS);
    auto signal = fn<void(__fastcall *)(uint32_t)>(FN_SIGNAL_EVENT);
    for (int i = 0; i < TRADE_SLOTS; i++) {
        if (!c.slot[i]) continue;
        wr<uint64_t>(TRADE_OWN_ITEMS + 8 * i, rec.items[i]);
        signalArgs(EVENT_TRADE_PLAYER_ITEM_CHANGED, FMT_D, i + 1);
    }
    if (c.money) {
        wr<uint32_t>(TRADE_OWN_MONEY, rec.money);
        wr<uint32_t>(TRADE_OWN_MONEY_SHOWN, rec.money);
        signal(EVENT_PLAYER_TRADE_MONEY);
        signal(EVENT_PLAYER_MONEY);
    }
    if (c.accepted) {
        wr<uint32_t>(TRADE_OWN_ACCEPTED, rec.accepted);
        signalArgs(EVENT_TRADE_ACCEPT_UPDATE, FMT_DD, rec.accepted, rd<uint32_t>(TRADE_TARGET_ACCEPTED));
    }
    g_trades_applied++;
    LOG("netplay: trade with %016llX, own side at %.1f s: %d change(s), %u in this game", (unsigned long long)rec.trader,
        g_fed_us / 1e6, c.count, g_trades_applied);
}

// A recorded message, with its receipt time (and movement time) as if it came now.
// A login (LOGIN_VERIFY_WORLD) goes in as SMSG_NEW_WORLD: same body (map, position,
// facing), and it is the message that loads a world in play.
// delta: the recorded clock to the client's (default: the message is received now).
// A save state passes one delta for all its messages, so a move recorded a minute
// before the state's moment is received a minute ago (its path is where it was).
void feedRecord(const Rec &r, const uint32_t *fixed_delta = nullptr) {
    if (skipInReplay(r.op) || r.op == SMSG_CHAR_ENUM) {
        g_skipped++;
        return;
    }
    if (r.msg_size > SCRATCH) return;
    if (g_cfg_names && r.op == SMSG_GROUP_LIST) { // 0.9.65: the members' names first (before g_scratch is used)
        static std::vector<std::pair<uint64_t, std::string>> ms;
        if (groupMembers(r.msg, r.msg_size, ms))
            for (const auto &m : ms)
                if (!feedName(m.first)) waitName(m.first);
    }
    uint32_t delta = fixed_delta ? *fixed_delta : osTimeMs() - r.osms;
    // Too big for the client (a recording of 0.9.64's first save states): in parts.
    if (r.op == SMSG_UPDATE_OBJECT && (r.msg_size > UPDATE_MAX_BYTES || get32(r.msg + 2) > UPDATE_MAX_BLOCKS)) {
        static std::vector<std::vector<uint8_t>> parts;
        if (splitUpdate(r.msg, r.msg_size, parts)) {
            for (const auto &part : parts) {
                memcpy(g_scratch, part.data(), part.size());
                feedScratch((uint32_t)part.size(), r.tick + delta);
            }
            g_fed++;
            return;
        }
    }
    if (r.op == SMSG_LOOT_RESPONSE) lootRequested(lootResponseGuid(r.msg, r.msg_size)); // 0.9.68
    memcpy(g_scratch, r.msg, r.msg_size);
    if (r.op == SMSG_LOGIN_VERIFY_WORLD) g_scratch[0] = (uint8_t)SMSG_NEW_WORLD, g_scratch[1] = 0;
    if (g_movetime && isMoveMessage(r.op)) shiftMoveTime(g_scratch, r.msg_size, delta);
    feedScratch(r.msg_size, r.tick + delta);
    g_fed++;
}

bool nextPacket() {
    g_have_pending = false;
    Rec r;
    while (g_rd.next(r)) {
        if (r.type == REC_PACKET) {
            g_pending = r;
            g_have_pending = true;
            return true;
        }
        Event e;
        memset(&e, 0, sizeof e);
        e.us = r.us;
        if (r.type == REC_INPUT) {
            Input in = parseInput(r.body, r.size);
            if (!in.kind) continue;
            e.kind = in.kind, e.id = in.id, e.guid = in.guid, e.bag = in.bag, e.slot = in.slot;
            pushEvent(e);
        } else if (r.type == REC_MARK && r.size >= 4) {
            e.kind = EV_MARK, e.id = get32(r.body);
            pushEvent(e);
        } else if (r.type == REC_TRADE && r.size >= TRADE_BODY) {
            // 1.0: right after the message before it (the record follows what made the
            // window open: SMSG_TRADE_STATUS 2 was before it, the answers to it after).
            applyTrade(readTradeBody(r.body));
        }
    }
    return false;
}

void advanceFrames(uint64_t us) {
    Rec r;
    while (!g_have_fr_next || g_fr_next.us <= us) {
        if (g_have_fr_next) {
            g_fr_prev = g_fr_next, g_fp_prev = g_fp_next, g_mv_prev = g_mv_next, g_have_fr_prev = true;
            g_have_fr_next = false;
        }
        bool found = false;
        MoverRec mv;
        mv.guid = 0;
        while (g_frames.next(r)) {
            if (r.type == REC_MOVER && r.size >= MOVER_BODY) { // written just before its frame
                mv = readMoverBody(r.body);
            } else if (r.type == REC_FRAME && r.size >= FRAME_BODY) {
                g_fr_next = r, g_fp_next = readFrameBody(r.body, r.size), g_mv_next = mv, g_have_fr_next = true;
                found = true;
                break;
            }
        }
        if (!found) break;
    }
}

void writePos(uint32_t obj, const FrameRec &f, bool still, bool facing = true) {
    if (!obj) return;
    uint32_t m = rd<uint32_t>(obj + addr::UNIT_MOVEMENT_OFFSET);
    if (!wow::isValidPtr(m)) return;
    *(float *)(uintptr_t)(m + addr::MOVEMENT_POS_X) = f.x;
    *(float *)(uintptr_t)(m + addr::MOVEMENT_POS_Y) = f.y;
    *(float *)(uintptr_t)(m + addr::MOVEMENT_POS_Z) = f.z;
    if (facing) *(float *)(uintptr_t)(m + 0x1C) = f.facing;
    if (g_anim) *(uint32_t *)(uintptr_t)(m + MOVEMENT_FLAGS) = still ? 0 : f.move_flags; // walk / jump animations
}

// The camera follows the active player: put it where the recorded player was.
// still (paused): the position of that time, standing.
void followRecorded(uint64_t us, bool still = false) {
    if (g_wait_ack || g_world_load_depth) return; // the client loads a map: nobody moves it
    advanceFrames(us);
    if (!g_have_fr_prev) return;
    FrameRec f = g_have_fr_next ? interpolate(g_fp_prev, g_fr_prev.us, g_fp_next, g_fr_next.us, us) : g_fp_prev;
    g_cur_move_flags = still ? 0 : f.move_flags;
    if (!(f.flags & FRAME_IN_WORLD) || f.map != wow::getMapId()) return;
    uint64_t me = wow::getPlayerGUID();
    // Freecam: the active player's facing is left to the mouse (the camera's yaw goes with it).
    writePos(wow::getObjectByGUID(me), f, still, !g_freecam);
    if (f.player && f.player != me) writePos(wow::getObjectByGUID(f.player), f, still); // the recorded player's model
    // 0.9.68: the unit the recorded player controlled (mind control, a possessed unit).
    MoverRec mv = g_have_fr_next ? interpolateMover(g_mv_prev, g_fr_prev.us, g_mv_next, g_fr_next.us, us) : g_mv_prev;
    if (mv.guid && mv.guid != me && mv.guid != f.player) {
        FrameRec u = f;
        u.x = mv.x, u.y = mv.y, u.z = mv.z, u.facing = mv.facing, u.move_flags = mv.move_flags;
        writePos(wow::getObjectByGUID(mv.guid), u, still);
    }
    applyTarget(f.target); // 0.9.65
}

// The character logged in when the replay started. Its object is the one the client
// made as its own player; once the replay's create (UPDATEFLAG_SELF) made the recorded
// player the active one, the client no longer knows that object as its own, and a
// destroyed one goes to its reuse list as any other player's. A later player create
// that reuses it gets no object (it is freed as an ordinary pooled player but was not
// from the pool): the create handler then reads a null object (0x465D79 -> 0x614E90,
// a rewind's save state, 2026-11-27). It is never destroyed.
uint64_t g_live_guid;

// Every world object the live server sent, gone (the replayed stream sends its own),
// but the active player, the logged-in character and `keep`: objects the replay
// creates again right after. A create for an object the client has refreshes it in
// place (fields and position), as the server's creates do; destroyed and created
// again in the same moment, hundreds of them went through the client's object reuse
// at once.
void clearLiveObjects(const std::unordered_set<uint64_t> *keep = nullptr) {
    uint32_t om = rd<uint32_t>(addr::OBJECT_MANAGER_PTR);
    if (!om) return;
    uint64_t me = wow::getPlayerGUID();
    static uint64_t guids[8192];
    int n = 0, kept = 0;
    for (uint32_t cur = rd<uint32_t>(om + addr::OBJECT_LIST_OFFSET); cur != 0 && (cur & 1) == 0 && n < 8192;
         cur = rd<uint32_t>(cur + 0x3C)) {
        if (!wow::isValidPtr(cur)) break;
        uint32_t type = rd<uint32_t>(cur + addr::OBJECT_TYPE_OFFSET);
        if (type < 3 || type > 7) continue; // items and containers: the player's own bags
        uint64_t g = rd<uint64_t>(cur + addr::OBJECT_GUID_OFFSET);
        if (!g || g == me || g == g_live_guid) continue;
        if (keep && keep->count(g)) {
            kept++;
            continue;
        }
        guids[n++] = g;
    }
    uint8_t m[10] = {(uint8_t)(SMSG_DESTROY_OBJECT & 0xFF), (uint8_t)(SMSG_DESTROY_OBJECT >> 8)};
    for (int i = 0; i < n; i++) {
        put64(m + 2, guids[i]);
        feedMessage(m, sizeof m, osTimeMs());
    }
    step("%d live objects removed, %d kept (the replay creates them again)", n, kept);
}

// --- Same camera and effect lists every benchmark run (1.0.1) --------------------------------
// The 5 and 8-9 Dec nights: in one game session (netplay_session=1) the frame time went round
// a cycle of the run's number (Firemaw: ~24 runs, +-1.4 ms around 7.2 ms), in what is drawn,
// not in the UI: the camera is the world frame's and outlives the run's rebuild (camstate,
// netrec_core.h). netplay_camera=1: at the catch-up's end of every benchmark run (the preroll
// and the window follow), the camera goes back to the state it had there in the session's
// first run. Its state is logged there and at the window's start and end, and goes to the run's
// summary and bench_runs.csv. Watch replays are left alone.
// netplay_fxflush=1: the client's finished effects (fxlists) are released when a run's world
// is cleared: those whose model left with the world stayed there for good and wuModelLists
// walked them every frame.
int g_cfg_camera = 1, g_cfg_fxflush = 1;
camstate::State g_cam_ref, g_cam_start, g_cam_end;
bool g_cam_ref_set, g_cam_reset; // g_cam_reset: this run's camera was put back to g_cam_ref
float g_cam_moved;               // how far it was from g_cam_ref before (yards / radians)
uint32_t g_fx_dropped, g_fx_end_finished;

uint32_t cameraObject() {
    uint32_t wf = rd<uint32_t>(0xB4B2BC); // CGWorldFrame
    if (!wow::isValidPtr(wf)) return 0;
    uint32_t cam = rd<uint32_t>(wf + 0x65B8);
    return wow::isValidPtr(cam) ? cam : 0;
}

bool cameraState(camstate::State &s) {
    uint32_t cam = cameraObject();
    if (!cam) {
        memset(&s, 0, sizeof s);
        return false;
    }
    s = camstate::capture((const uint8_t *)(uintptr_t)cam);
    return s.ok;
}

void logCamera(const char *when, camstate::State *out = nullptr) {
    camstate::State s;
    bool ok = cameraState(s);
    if (out) *out = s;
    if (!cameraObject()) {
        LOG("netplay: camera %s: no camera", when);
        return;
    }
    char b[256];
    camstate::format(s, b, sizeof b);
    uint32_t me = wow::getObjectByGUID(wow::getPlayerGUID());
    uint32_t mv = me ? rd<uint32_t>(me + addr::UNIT_MOVEMENT_OFFSET) : 0;
    float facing = wow::isValidPtr(mv) ? rd<float>(mv + 0x1C) : 0;
    LOG("netplay: camera %s (run %d): %s; player facing %.1f deg%s", when, g_run_in_proc, b, facing * 57.2957795f,
        ok ? "" : " (camera fields not as expected)");
}

// The catch-up's end of a benchmark run (the preroll starts).
void benchCamera() {
    camstate::State now;
    logCamera("at the catch-up's end", &now);
    g_cam_reset = false;
    g_cam_moved = 0;
    if (!now.ok) return;
    if (!g_cam_ref_set) {
        g_cam_ref = now, g_cam_ref_set = true;
        LOG("netplay: camera reference of this session taken (run %d)%s", g_run_in_proc,
            g_cfg_camera ? "" : "; netplay_camera=0: not put back between runs");
    }
    g_cam_moved = camstate::maxDiff(now, g_cam_ref);
    if (!g_cfg_camera) return;
    uint32_t cam = cameraObject();
    if (!cam) return;
    camstate::restore((uint8_t *)(uintptr_t)cam, g_cam_ref);
    g_cam_reset = true;
    LOG("netplay: camera put back to the session's reference (it was %.3f away, yards or radians)", g_cam_moved);
}

bool fxValid(uint32_t a) { return wow::isValidPtr(a); }
uint32_t fxRd(uint32_t a) { return wow::isValidPtr(a) ? rd<uint32_t>(a) : 0; }
void fxCount(uint32_t n[4]) {
    n[0] = fxlists::count(fxRd(fxlists::TIMED), fxlists::EFFECT_NEXT, fxRd, fxValid);
    n[1] = fxlists::count(fxRd(fxlists::FINISHED), fxlists::EFFECT_NEXT, fxRd, fxValid);
    n[2] = fxlists::count(fxRd(fxlists::VISUALS_A), fxlists::VISUAL_NEXT, fxRd, fxValid);
    n[3] = fxlists::count(fxRd(fxlists::VISUALS_B), fxlists::VISUAL_NEXT, fxRd, fxValid);
}
void logFx(const char *when, uint32_t *finished = nullptr) {
    uint32_t n[4];
    fxCount(n);
    if (finished) *finished = n[1];
    LOG("netplay: effect lists %s (run %d): timed %u, finished %u, spell visuals %u + %u", when, g_run_in_proc, n[0],
        n[1], n[2], n[3]);
}

// After a benchmark run's world was cleared (clearLiveObjects): its finished effects released,
// as the client's own frame update does once their model is done (0x61F6D5: unlink, release).
void benchFx() {
    logFx("before the run's world is rebuilt");
    g_fx_dropped = 0;
    if (!g_cfg_fxflush) return;
    typedef void(__fastcall * EffectFn)(uint32_t, uint32_t); // __thiscall(effect)
    EffectFn unlink = (EffectFn)0x6203A0, release = (EffectFn)0x6210E0;
    g_fx_dropped = fxlists::dropAll(fxlists::FINISHED, fxRd, fxValid, [&](uint32_t e) {
        unlink(e, 0);
        release(e, 0);
    });
    LOG("netplay: %u finished effects released (netplay_fxflush=1)", g_fx_dropped);
}

void unmap() {
    if (g_data) UnmapViewOfFile(g_data);
    if (g_mapping) CloseHandle(g_mapping);
    if (g_map_file != INVALID_HANDLE_VALUE) CloseHandle(g_map_file);
    g_data = nullptr, g_mapping = nullptr, g_map_file = INVALID_HANDLE_VALUE;
}

// A file name of the Replays folder (or a full path) as a full path.
void replayPath(const char *name, char *out, size_t n) {
    if (strchr(name, ':') || name[0] == '\\') snprintf(out, n, "%s", name);
    else snprintf(out, n, "%s%s", g_rdir, name);
}

// The newest Replays\*.bin (dated names sort by time).
bool newestRecording(char *out, size_t n) {
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s*.bin", g_rdir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    char best[MAX_PATH] = "";
    do {
        if (strcmp(fd.cFileName, best) > 0) strcpy(best, fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    if (!best[0]) return false;
    snprintf(out, n, "%s%s", g_rdir, best);
    return true;
}

// Replays\bench.txt names the benchmark's recording; else the newest one.
int g_bench_fight; // which marked fight (bench.txt, second line; 0 = the first)
BenchWindow g_bench_win; // the second line, a fight or "@start-end" (seconds, DucielReplay's clock)
// 0.9.68: bench.txt's third line, "key=a,b": a setting switched live before each run.
// 1.0: or "variants: base | k=v | k=v k2=w", several sets of live settings; the runs
// go through them in balanced cycles (netrec_core.h variantForRun: a b b a, not a b a b).
// Fourth line (1.0), optional: "tag=<name>", copied to bench_runs.csv (the campaign's
// experiment name).
Variants g_vars;
char g_bench_line3[4096]; // up to 16 variants of 16 keys, written in full
char g_tag[256]; // a login-mode campaign tag holds the variant (<segment>.<experiment>#k=v k2=w)

bool benchRecording(char *out, size_t n) {
    char p[MAX_PATH], name[MAX_PATH] = "", fight[64] = "";
    static char line[4096]; // the variants line (bench-campaign.ps1 writes each variant in full)
    line[0] = 0;
    snprintf(p, sizeof p, "%sbench.txt", g_rdir);
    g_bench_fight = 0;
    g_bench_win = BenchWindow{};
    g_vars.n = 0;
    g_bench_line3[0] = g_tag[0] = 0;
    if (FILE *f = fopen(p, "r")) {
        if (fgets(name, sizeof name, f)) name[strcspn(name, "\r\n")] = 0;
        if (fgets(fight, sizeof fight, f)) {
            fight[strcspn(fight, "\r\n")] = 0;
            if (!parseBenchWindow(fight, g_bench_win)) { // a number, read as atoi did
                LOG("netplay: bench.txt second line not understood (a fight number or @start-end): %s", fight);
                g_bench_win = BenchWindow{};
                g_bench_win.fight = atoi(fight);
            }
            g_bench_fight = g_bench_win.fight;
        }
        if (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            if (parseVariants(line, g_vars)) snprintf(g_bench_line3, sizeof g_bench_line3, "%s", line);
            else if (line[0]) LOG("netplay: bench.txt third line not understood, no variants: %s", line);
        }
        if (fgets(line, sizeof line, f) && strncmp(line, "tag=", 4) == 0) {
            line[strcspn(line, "\r\n")] = 0;
            snprintf(g_tag, sizeof g_tag, "%s", line + 4);
            for (char *c = g_tag; *c; c++)
                if (*c == ',' || *c == '"') *c = '_'; // a CSV field
        }
        fclose(f);
    }
    if (g_bench_fight < 0) g_bench_fight = 0;
    if (name[0]) {
        replayPath(name, out, n);
        if (GetFileAttributesA(out) != INVALID_FILE_ATTRIBUTES) return true;
    }
    return newestRecording(out, n);
}

void rebase(int64_t now, uint64_t us) {
    g_rec0 = us;
    g_wall0 = now;
}

// Recorded time now: frozen while paused, seeking, reading a rewind's save state or
// waiting for the client's map.
uint64_t clockUs(int64_t now) {
    if (g_paused || g_seeking || g_build || g_wait_ack) return g_rec0;
    double d = (double)tUs(now - g_wall0) * g_speed;
    return g_rec0 + (uint64_t)(d > 0 ? d : 0);
}

void seekTo(int64_t now, uint64_t us) {
    rebase(now, clockUs(now));
    g_seeking = true;
    g_seek_us = us;
}

// --- The client's clock in a watch replay ------------------------------------------------------

// The replay clock in ms: while seeking, the time of the message being fed.
int64_t recMs() { return (int64_t)((g_seeking ? g_feed_us : clockUs(timing::now())) / 1000); }

// From here on the client's clock follows the replay clock, without a jump.
void virtFollow() { g_virt.follow(recMs()); }
// Real speed (a map loading, the replay over).
void virtFree() { g_virt.letGo(); }

uint64_t __cdecl osTimeDetour() {
    uint64_t real = o_ostime();
    if (!g_virt.on) return real;
    if (g_ping.in(timing::threadId())) return real; // 1.3.1: pings are the real connection's
    // Other threads get the main thread's last time (32-bit read: atomic).
    if (timing::threadId() != fstats::g_main_tid) return g_virt.last;
    if (g_in_camera) return g_camclock.now((uint32_t)real); // moves while the world is paused
    return g_virt.now((uint32_t)real, &recMs);
}

void __fastcall pingTimerDetour(uint32_t client, int edx) {
    if (g_virt.on) {
        uint32_t *last = (uint32_t *)(uintptr_t)(client + CLIENT_LAST_PING);
        const uint32_t v = replayclock::lastPing(*last, (uint32_t)o_ostime());
        if (v != *last) *last = v;
    }
    g_ping.tid[replayclock::PingThreads::TIMER] = timing::threadId();
    o_ping_timer(client, edx);
    g_ping.tid[replayclock::PingThreads::TIMER] = 0;
}
void __fastcall pongDetour(uint32_t client, int edx, uint32_t store) {
    g_ping.tid[replayclock::PingThreads::PONG] = timing::threadId();
    o_pong(client, edx, store);
    g_ping.tid[replayclock::PingThreads::PONG] = 0;
}

// Both or none: a ping sent on one clock and its answer timed on the other would give an absurd
// latency.
void installPingClock() {
    static const uint8_t k_timer[] = {0x56, 0x8B, 0xF1, 0xE8, 0x18, 0x40, 0xEF, 0xFF, 0x8B, 0x96, 0x64, 0x1A, 0x00, 0x00};
    static const uint8_t k_pong[] = {0x55, 0x8B, 0xEC, 0x51, 0x56, 0x8B, 0xF1, 0x57, 0x8D, 0xBE, 0xC0, 0x1A, 0x00, 0x00};
    if (!o_ostime) return;
    if (prologue::checkClient(ADDR_PING_TIMER, k_timer, sizeof k_timer) == prologue::CHANGED ||
        prologue::checkClient(ADDR_PONG, k_pong, sizeof k_pong) == prologue::CHANGED) {
        LOG("netrec: the client's ping code is not the expected one: quick jumps in a replay can end in a disconnection");
        return;
    }
    if (!hook(ADDR_PING_TIMER, &pingTimerDetour, &o_ping_timer, "Ping timer (netplay clock)")) return;
    if (!hook(ADDR_PONG, &pongDetour, &o_pong, "SMSG_PONG (netplay clock)")) hook_remove(ADDR_PING_TIMER);
}

void virtStart() {
    if (!o_ostime) return;
    uint32_t real = (uint32_t)o_ostime();
    g_virt.start(real);
    step("the client's clock is %d ms ahead of the PC's (kept)", g_virt.aheadMs(real));
}

// The next in-world frame after `us` (where a recording is in a world again after
// an entry), or us.
uint64_t nextWorldFrame(uint64_t us) {
    Reader r = g_rd;
    Rec x;
    while (r.next(x)) {
        if (x.type == REC_FRAME && x.us > us && x.size >= FRAME_BODY && (x.body[36] & FRAME_IN_WORLD) &&
            !(x.body[36] & FRAME_LOADING))
            return x.us;
    }
    return us;
}

// Save states, below. created: also every object created from the state's entry up
// to created_until (what the replay from there creates again).
bool buildSnapshot(uint64_t at, std::unordered_set<uint64_t> *created = nullptr, uint64_t created_until = 0);
void createdUpTo(size_t pos, uint64_t until, std::unordered_set<uint64_t> &out);

// One benchmark run used (netplay_runs - 1; the last one sets netplay=0).
void consumeRun() {
    if (g_cfg_runs <= 0) return;
    g_cfg_runs--;
    config_set_int("netplay_runs", g_cfg_runs);
    if (g_cfg_runs == 0) config_set_int("netplay", 0);
    LOG("netplay: benchmark run, %d left after this one", g_cfg_runs);
}

// The variant for this run (after consumeRun), from the runs left (variantForRun).
// Every key any variant touched goes back to the value the game had before the first
// run, then this variant's keys are set: each variant is "the start values + its own".
char g_variant[1024];
bool g_variant_ok = true; // false: a key could not be set live (the run is not that variant)
int g_variant_idx = -1;
struct Touched {
    char key[48];
    int was;
};
Touched g_touched[VARIANTS_MAX * VARIANT_KEYS];
int g_touched_n;
// Back to the values before the first run (between variants, and at the end of in-session runs).
void restoreVariant() {
    for (int i = 0; i < g_touched_n; i++) settings_applyLive(g_touched[i].key, g_touched[i].was, nullptr);
    g_touched_n = 0;
}
void applyVariant() {
    g_variant[0] = 0;
    g_variant_ok = true;
    g_variant_idx = -1;
    if (g_vars.n < 2) return;
    restoreVariant();
    g_variant_idx = variantForRun(g_cfg_runs, g_vars.n);
    const Variant &v = g_vars.v[g_variant_idx];
    formatVariant(v, g_variant, sizeof g_variant);
    for (int i = 0; i < v.n; i++) {
        int was;
        if (settings_applyLive(v.key[i], v.val[i], &was)) {
            bool seen = false;
            for (int j = 0; j < g_touched_n; j++) seen = seen || strcmp(g_touched[j].key, v.key[i]) == 0;
            if (!seen && g_touched_n < (int)(sizeof g_touched / sizeof g_touched[0])) {
                snprintf(g_touched[g_touched_n].key, sizeof g_touched[0].key, "%s", v.key[i]);
                g_touched[g_touched_n++].was = was;
            }
        } else {
            g_variant_ok = false;
            LOG("netplay: %s=%d cannot be set live (not a live setting, or its code was not installed at "
                "startup: start the game with it on)",
                v.key[i], v.val[i]);
        }
    }
    LOG("netplay: run with variant %d of %d: %s%s", g_variant_idx + 1, g_vars.n, g_variant,
        g_variant_ok ? "" : " (NOT applied in full)");
}

// The benchmark's world at the catch-up's end (the window start minus the preroll):
// from a save state when that is more than 20 s after the entry, the same state every
// run and a few seconds wherever the fight is in the recording, instead of everything
// from the entry played fast. keep: the live objects the replay's first seconds create again.
void benchStart(std::unordered_set<uint64_t> &keep) {
    g_snap_ready = false;
    uint64_t keep_until = (g_plan.realtime_us > g_plan.entry_us ? g_plan.realtime_us : g_plan.entry_us) + 10000000;
    if (g_plan.realtime_us > g_plan.entry_us + 20000000 && buildSnapshot(g_plan.realtime_us, &keep, keep_until))
        LOG("netplay: benchmark starts from a save state at %.1f s", g_plan.realtime_us / 1e6);
    else
        createdUpTo(g_plan.entry_pos, keep_until, keep);
}

bool startReplay(const char *name, bool watch) {
    if (g_state != IDLE && g_state != WAITING) {
        snprintf(g_msg, sizeof g_msg, "a replay already ran in this session (restart the game)");
        return false;
    }
    if (g_rec != REC_OFF) {
        snprintf(g_msg, sizeof g_msg, "a recording is on: stop it first (replay and record are not mixed)");
        return false;
    }
    if (!wow::isInGame() || !g_client) {
        snprintf(g_msg, sizeof g_msg, "enter the world first");
        return false;
    }
    if (name && name[0]) replayPath(name, g_play_path, sizeof g_play_path);
    else if (!(watch ? newestRecording(g_play_path, sizeof g_play_path)
                     : benchRecording(g_play_path, sizeof g_play_path))) {
        snprintf(g_msg, sizeof g_msg, "no recording in %s", g_rdir);
        return false;
    }
    g_map_file = CreateFileA(g_play_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_map_file == INVALID_HANDLE_VALUE) {
        snprintf(g_msg, sizeof g_msg, "cannot open %s", g_play_path);
        return false;
    }
    LARGE_INTEGER sz;
    GetFileSizeEx(g_map_file, &sz);
    g_size = (size_t)sz.QuadPart;
    g_mapping = CreateFileMappingA(g_map_file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    g_data = g_mapping ? (const uint8_t *)MapViewOfFile(g_mapping, FILE_MAP_READ, 0, 0, 0) : nullptr;
    if (!g_data) {
        snprintf(g_msg, sizeof g_msg, "cannot map %s (%.0f MB)", g_play_path, g_size / 1048576.0);
        unmap();
        return false;
    }
    g_plan = watch ? makePlan(g_data, g_size, 0, 0, 0, true)
                   : makePlan(g_data, g_size, (uint64_t)g_skip_s * 1000000, (uint64_t)g_play_s * 1000000,
                              (uint64_t)g_preroll_s * 1000000, false, g_bench_fight,
                              g_bench_win.timed ? (uint64_t)(g_bench_win.start_s * 1e6) : 0,
                              g_bench_win.timed ? (uint64_t)(g_bench_win.end_s * 1e6) : 0);
    if (!g_plan.ok) {
        snprintf(g_msg, sizeof g_msg, "%s: %s", baseName(g_play_path), g_plan.error);
        unmap();
        return false;
    }
    g_info = scanFile(g_data, g_size);
    indexRecording(); // 0.9.65: names, group members, game clocks
    if (!g_scratch) g_scratch = (uint8_t *)malloc(SCRATCH);
    if (!g_hist.bucket) g_hist.bucket = (uint32_t *)calloc(FrameHist::BUCKETS + 1, 4);
    if (!g_scratch || !g_hist.bucket) {
        snprintf(g_msg, sizeof g_msg, "out of memory");
        unmap();
        return false;
    }
    g_watch = watch;
    g_rd.data = g_frames.data = g_data;
    g_rd.size = g_frames.size = g_size;
    g_rd.pos = g_frames.pos = g_plan.entry_pos;
    g_have_fr_prev = g_have_fr_next = false;
    LOG("netplay: %s %s (%.1f MB): entry 0x%03X at %.1f s, catch-up to %.1f s, %s %.1f-%.1f s",
        watch ? "watching" : "benchmark", g_play_path, g_size / 1048576.0, g_plan.entry_op, g_plan.entry_us / 1e6,
        g_plan.realtime_us / 1e6, watch ? "played" : "window", g_plan.start_us / 1e6, g_plan.end_us / 1e6);
    std::unordered_set<uint64_t> keep; // live objects the replay's first seconds create again
    if (watch) {
        g_snap_ready = false;
        createdUpTo(g_plan.entry_pos,
                    (g_plan.realtime_us > g_plan.entry_us ? g_plan.realtime_us : g_plan.entry_us) + 10000000, keep);
    } else {
        benchStart(keep);
        applyVariant(); // 0.9.68
        g_run_in_proc++; // 1.0
    }
    g_starting = true;
    step("%s %s (%.1f MB), number %u in this game; entry at %.1f s, played from %.1f s", watch ? "watching" : "benchmark of",
         baseName(g_play_path), g_size / 1048576.0, ++g_replays, g_plan.entry_us / 1e6, g_plan.realtime_us / 1e6);
    g_live_guid = wow::getPlayerGUID(); // before the replay's player becomes the active one
    g_replaying = true; // from here on: no live message, nothing sent
    replaysandbox::setReplaying(true); // 1.0: the addons' files go to the sandbox (replaysandbox.cpp)
    registerReplayClock(); // 0.9.65: Lua date() / time() at the recording's time
    if (watch) virtStart();
    clearLiveObjects(&keep);
    if (!watch) benchFx(); // 1.0.1
    g_state = FEEDING_ENTRY;
    snprintf(g_msg, sizeof g_msg, "%s %s", watch ? "watching" : "benchmark of", baseName(g_play_path));
    return true;
}

// --- Benchmark spikes (0.9.65, docs/bench-spikes.md) ------------------------------------------
// While the window is measured, framestats calls spikeObserver at every frame end with the
// frame's counters and server messages: the slowest frames are kept in full (with the
// replay time, the messages fed and the frame's slowest scripts), and the frames of
// netplay_spike_ms or more are summed, to compare with all frames.

constexpr int SLOW_MAX = 32, SLOW_FNS = 8;
struct SlowFrame {
    double ms;
    uint64_t us;            // recording time at the frame's end
    uint32_t index, fed;    // frame of the window, messages fed in it
    fstats::Frame f;
    packetstats::FrameOps ops, prev_ops; // this frame's messages, the frame before's
    perf::ScriptFrameFn fn[SLOW_FNS];
    int nfn;
    double script_ms;
};
SlowFrame *g_slowf;                       // SLOW_MAX
benchspikes::Slowest<SLOW_MAX> g_slowest;
fstats::Frame g_spk;                      // sum over the spike frames
uint32_t g_spk_n;
double g_spk_ms;
packetstats::Totals g_spk_tot;            // their messages by opcode
constexpr int OWNERS_MAX = 256;
int64_t g_spk_owner[OWNERS_MAX];          // their script time by owner index
packetstats::FrameOps g_prev_ops;
uint32_t g_obs_frames, g_obs_fed;         // frames seen in the window, g_fed at the last frame end
uint64_t g_frame_us;                      // recording time used by this frame's replay
bool g_obs_skip;                          // the frame the window starts in
bool g_scripts_on;                        // scripttime per frame running
int64_t g_cls0_t[fstats::UI_CLASSES], g_cls0_s[fstats::UI_CLASSES];
uint32_t g_cls0_c[fstats::UI_CLASSES];
const char *g_own0_names[OWNERS_MAX];
int64_t g_own0_t[OWNERS_MAX];
uint32_t g_own0_c[OWNERS_MAX];
int g_own0_n;
POINT g_cursor, g_cursor_end; // the cursor in the game window's client area at the window start and end
RECT g_client_rect;
bool g_cursor_ok, g_cursor_end_ok, g_cursor_parked;
BOOL CALLBACK findGameWindow(HWND h, LPARAM);

bool cursorInClient(POINT *p) {
    if (!g_hwnd) EnumWindows(&findGameWindow, 0);
    return g_hwnd && GetCursorPos(p) && ScreenToClient(g_hwnd, p) && GetClientRect(g_hwnd, &g_client_rect);
}

// netplay_cursor: the same spot every run, top centre of the client area (2 px down): mostly
// sky or far terrain, no unit under it, rarely a UI frame.
bool parkPoint(POINT *p) {
    if (!g_hwnd) EnumWindows(&findGameWindow, 0);
    RECT r;
    if (!g_hwnd || !GetClientRect(g_hwnd, &r)) return false;
    *p = POINT{r.right / 2, 2};
    return ClientToScreen(g_hwnd, p) != 0;
}

uint32_t g_cursor_held, g_cursor_held_window; // frames the cursor was put back (all, in the window)

void parkCursor() {
    g_cursor_parked = false;
    g_cursor_held = g_cursor_held_window = 0;
    if (!g_park_cursor) return;
    POINT p;
    if (parkPoint(&p) && SetCursorPos(p.x, p.y)) g_cursor_parked = true;
    LOG("netplay: cursor %s at the top centre of the game window and held there (netplay_cursor=1)",
        g_cursor_parked ? "put" : "could not be put");
}

// 0.9.65: every frame from the preroll to the window's end. The world pick under the
// cursor costs 0.85 ms a frame over the world and nothing elsewhere: a cursor moved to
// another screen during a run made it 4% faster.
void holdCursor() {
    if (!g_cursor_parked) return;
    POINT p, c;
    if (!parkPoint(&p) || !GetCursorPos(&c) || (c.x == p.x && c.y == p.y)) return;
    SetCursorPos(p.x, p.y);
    g_cursor_held++;
    if (g_measuring) g_cursor_held_window++;
}

void spikeObserver(const fstats::Frame &f, const packetstats::FrameOps &ops) {
    if (!g_measuring) {
        g_prev_ops = ops;
        return;
    }
    uint32_t fed = g_fed - g_obs_fed;
    g_obs_fed = g_fed;
    if (g_obs_skip) { // counted before the window started
        g_obs_skip = false;
        g_prev_ops = ops;
        if (g_scripts_on) perf::scriptFrameClear();
        return;
    }
    uint32_t index = g_obs_frames++;
    double ms = timing::ms(f.ticks);
    snprintf(fstats::g_frame_note, sizeof fstats::g_frame_note,
             "netplay: %s at %.3f s of the recording (window +%.3f s), frame %u of the window, %u messages fed",
             baseName(g_play_path), g_frame_us / 1e6, ((int64_t)g_frame_us - (int64_t)g_plan.start_us) / 1e6, index,
             fed);
    if (ms >= g_spike_ms) {
        g_spk_n++;
        g_spk_ms += ms;
        g_spk.ticks += f.ticks;
        for (int i = 0; i < fstats::COUNTER_COUNT; i++) {
            g_spk.c[i].calls += f.c[i].calls;
            g_spk.c[i].bytes += f.c[i].bytes;
            g_spk.c[i].ticks += f.c[i].ticks;
        }
        if (g_spk_tot.op) {
            for (uint32_t i = 0; i < ops.n; i++) {
                packetstats::Op &o = g_spk_tot.op[packetstats::slot(ops.op[i])];
                o.calls += ops.calls[i];
                o.ticks += ops.ticks[i];
                if (ops.ticks[i] > o.max) o.max = ops.ticks[i];
                g_spk_tot.calls += ops.calls[i];
                g_spk_tot.ticks += ops.ticks[i];
            }
        }
        if (g_scripts_on) perf::scriptFrameOwners(g_spk_owner, OWNERS_MAX);
    }
    int slot = g_slowf ? g_slowest.offer(ms) : -1;
    if (slot >= 0) {
        SlowFrame &x = g_slowf[slot];
        x.ms = ms, x.us = g_frame_us, x.index = index, x.fed = fed;
        x.f = f;
        x.ops = ops;
        x.prev_ops = g_prev_ops;
        x.nfn = SLOW_FNS;
        x.script_ms = g_scripts_on ? perf::scriptFrameTop(x.fn, &x.nfn) : (x.nfn = 0, 0.0);
    }
    g_prev_ops = ops;
    if (g_scripts_on) perf::scriptFrameClear();
}

void spikesBegin() {
    if (!g_slowf) g_slowf = (SlowFrame *)calloc(SLOW_MAX, sizeof(SlowFrame));
    if (!g_spk_tot.op) g_spk_tot.op = (packetstats::Op *)calloc(packetstats::OPS, sizeof(packetstats::Op));
    else g_spk_tot.clear();
    int n = g_slow_n < 0 ? 0 : g_slow_n > SLOW_MAX ? SLOW_MAX : g_slow_n;
    g_slowest.clear();
    g_slowest.cap = n; // netplay_slow_n=0: none kept
    memset(&g_spk, 0, sizeof g_spk);
    g_spk_n = 0, g_spk_ms = 0;
    memset(g_spk_owner, 0, sizeof g_spk_owner);
    g_obs_frames = 0, g_obs_fed = g_fed, g_obs_skip = true;
    g_scripts_on = perf::scriptFrameTiming(true);
    fstats::uiClassTotals(g_cls0_t, g_cls0_c, g_cls0_s);
    g_own0_n = perf::scriptOwners(g_own0_names, g_own0_t, g_own0_c, OWNERS_MAX);
    fstats::g_frame_observer = &spikeObserver;
    if (g_wd_ms > 0 && fstats::wd::enabled()) fstats::wd::setBench((uint32_t)g_wd_ms, (uint32_t)g_wd_sample_ms);
    g_cursor_ok = cursorInClient(&g_cursor);
}

void spikesEnd() {
    g_cursor_end_ok = cursorInClient(&g_cursor_end);
    fstats::g_frame_observer = nullptr;
    if (g_wd_ms > 0 && fstats::wd::enabled()) fstats::wd::setBench(0, 0);
    perf::scriptFrameTiming(false);
}

void putOps(FILE *f, const char *title, const packetstats::FrameOps &ops) {
    char buf[1024];
    fstats::formatOps(ops, buf, sizeof buf, 10);
    fprintf(f, "      %s: %s\n", title, buf[0] ? buf : "none");
}

// The spike part of the summary; also one line per value in bench_parts.csv.
void writeSpikes(FILE *f, FILE *parts, const char *row, uint32_t frames) {
    auto ms = [](int64_t t) { return timing::ms(t); };
    auto part = [&](const char *kind, const char *name, double v, double calls) {
        if (parts) fprintf(parts, "%s,%s,\"%s\",%.4f,%.2f\n", row, kind, name, v, calls);
    };
    const fstats::Frame &a0 = g_tot0, &a1 = g_tot1;
    auto per = [&](int i) { return frames ? ms(a1.c[i].ticks - a0.c[i].ticks) / frames : 0.0; };
    auto callsPer = [&](int i) { return frames ? (double)(a1.c[i].calls - a0.c[i].calls) / frames : 0.0; };
    if (parts && frames)
        for (int i = 0; i < fstats::COUNTER_COUNT; i++)
            if (per(i) >= 0.0005 || callsPer(i) >= 0.05) part("counter", fstats::k_counter_names[i], per(i), callsPer(i));

    // uiUpdate's parts.
    if (f && frames) {
        fprintf(f, "\nuiUpdate %.3f ms/frame = first layout pass %.3f + tail (0x765799: ClassicAPI, second layout pass) "
                   "%.3f + 0x7660D0 %.3f + the rest %.3f (frames destroyed, every frame's OnLayerUpdate: OnUpdate "
                   "scripts %.3f, frame classes' own update below)\n",
                per(fstats::UI_UPDATE), per(fstats::UI_UPD_LAYOUT1), per(fstats::UI_UPD_TAIL), per(fstats::UI_UPD_FINAL),
                per(fstats::UI_UPD_LOOP), per(fstats::UI_ONUPDATE));
        if (!a1.c[fstats::UI_UPD_TAIL].calls && !a1.c[fstats::UI_UPD_LAYOUT1].calls)
            fprintf(f, "  (uiUpdate's call sites not timed: wr_counters=0, or see Logs\\ducielperf.log)\n");
    }
    // Frame classes with their own OnLayerUpdate.
    {
        int64_t t[fstats::UI_CLASSES], sc[fstats::UI_CLASSES];
        uint32_t c[fstats::UI_CLASSES];
        fstats::uiClassTotals(t, c, sc);
        if (f && frames) fprintf(f, "frame classes' OnLayerUpdate (ms/frame with their OnUpdate script, of it the script, calls/frame):\n");
        for (int i = 0; i < fstats::UI_CLASSES; i++) {
            uint32_t calls = c[i] - g_cls0_c[i];
            if (!calls || !frames) continue;
            double v = ms(t[i] - g_cls0_t[i]) / frames, s = ms(sc[i] - g_cls0_s[i]) / frames;
            if (f) fprintf(f, "  %-22s %7.3f ms  script %7.3f ms  %7.1f calls\n", fstats::k_ui_class_names[i], v, s,
                           (double)calls / frames);
            part("uiclass", fstats::k_ui_class_names[i], v, (double)calls / frames);
        }
    }
    // Script time by addon over the window.
    {
        static const char *names[OWNERS_MAX];
        static int64_t t[OWNERS_MAX];
        static uint32_t c[OWNERS_MAX];
        int n = perf::scriptOwners(names, t, c, OWNERS_MAX);
        int order[OWNERS_MAX];
        int k = 0;
        for (int i = 0; i < n; i++) {
            int64_t d = t[i] - (i < g_own0_n ? g_own0_t[i] : 0);
            int j = k++;
            while (j > 0) {
                int p = order[j - 1];
                if (t[p] - (p < g_own0_n ? g_own0_t[p] : 0) >= d) break;
                order[j] = p;
                j--;
            }
            order[j] = i;
        }
        if (f && frames && n) fprintf(f, "script time by addon (scripttime: every frame script, exclusive; ms/frame, runs/frame):\n");
        if (f && !n) fprintf(f, "script time by addon: scripttime is off (scripttime=1 in ducielperf.cfg)\n");
        for (int r = 0; r < k && frames; r++) {
            int i = order[r];
            double v = ms(t[i] - (i < g_own0_n ? g_own0_t[i] : 0)) / frames;
            double calls = (double)(c[i] - (i < g_own0_n ? g_own0_c[i] : 0)) / frames;
            if (v < 0.0005 && calls < 0.01) continue;
            if (f && r < 30) fprintf(f, "  %-28s %7.3f ms %8.2f runs\n", names[i], v, calls);
            part("addon", names[i], v, calls);
        }
        if (g_spk_n && f && n) {
            fprintf(f, "script time by addon in the frames of %d ms or more (ms per such frame):\n", g_spk_ms > 0 ? g_spike_ms : 0);
            int o2[OWNERS_MAX], k2 = 0;
            for (int i = 0; i < n && i < OWNERS_MAX; i++) {
                if (!g_spk_owner[i]) continue;
                int j = k2++;
                while (j > 0 && g_spk_owner[o2[j - 1]] < g_spk_owner[i]) o2[j] = o2[j - 1], j--;
                o2[j] = i;
            }
            for (int r = 0; r < k2 && r < 12; r++)
                fprintf(f, "  %-28s %7.3f ms\n", names[o2[r]], ms(g_spk_owner[o2[r]]) / g_spk_n);
        }
    }
    if (f && g_cursor_ok)
        fprintf(f, "cursor: %ld,%ld at the window start, %ld,%ld at its end, in the game window's %ldx%ld client area%s\n",
                g_cursor.x, g_cursor.y, g_cursor_end_ok ? g_cursor_end.x : -1L, g_cursor_end_ok ? g_cursor_end.y : -1L,
                g_client_rect.right, g_client_rect.bottom,
                g_cursor_parked ? " (held there by netplay_cursor)" : " (where it was: netplay_cursor=0 or not put)");
    if (f && g_cursor_parked)
        fprintf(f, "cursor moved away and put back in %u frames of the window (%u in all)%s\n", g_cursor_held_window,
                g_cursor_held, g_cursor_held_window ? ": the mouse was touched, this run is not like the others" : "");

    // Frames over the spike threshold vs all frames.
    if (f && frames) {
        fprintf(f, "\nframes of %d ms or more: %u of %u (%.2f%%), %.2f ms on average; per such frame vs per frame "
                   "(counters with 0.05 ms or more extra):\n",
                g_spike_ms, g_spk_n, g_obs_frames, g_obs_frames ? 100.0 * g_spk_n / g_obs_frames : 0.0,
                g_spk_n ? g_spk_ms / g_spk_n : 0.0);
        int order[fstats::COUNTER_COUNT];
        double ex[fstats::COUNTER_COUNT];
        int k = 0;
        for (int i = 0; i < fstats::COUNTER_COUNT && g_spk_n; i++) {
            ex[i] = benchspikes::excess(ms(g_spk.c[i].ticks), g_spk_n, ms(a1.c[i].ticks - a0.c[i].ticks), frames);
            if (ex[i] < 0.05) continue;
            int j = k++;
            while (j > 0 && ex[order[j - 1]] < ex[i]) order[j] = order[j - 1], j--;
            order[j] = i;
        }
        for (int r = 0; r < k; r++) {
            int i = order[r];
            double sv = ms(g_spk.c[i].ticks) / g_spk_n;
            fprintf(f, "  %-16s %8.3f ms vs %8.3f  (+%.3f)  calls %8.1f vs %8.1f\n", fstats::k_counter_names[i], sv,
                    per(i), ex[i], (double)g_spk.c[i].calls / g_spk_n, callsPer(i));
            part("spike", fstats::k_counter_names[i], sv, (double)g_spk.c[i].calls / g_spk_n);
        }
        if (g_spk_n && g_spk_tot.op && g_spk_tot.calls) {
            uint32_t top[12];
            int n = g_spk_tot.top(top, 12, false);
            fprintf(f, "  server messages in them (most time first; ms and messages per such frame, longest one):\n");
            for (int i = 0; i < n; i++) {
                const packetstats::Op &o = g_spk_tot.op[top[i]];
                const char *nm = packetstats::name(top[i]);
                char lbl[64];
                if (nm) snprintf(lbl, sizeof lbl, "%s (0x%03X)", nm, top[i]);
                else snprintf(lbl, sizeof lbl, "0x%03X", top[i]);
                fprintf(f, "    %-40s %7.3f ms %7.2f msgs  longest %6.2f ms\n", lbl, ms(o.ticks) / g_spk_n,
                        (double)o.calls / g_spk_n, ms(o.max));
            }
        }
    }
    // The slowest frames in full.
    if (!g_slowf || !g_slowest.n) return;
    int order[SLOW_MAX];
    int n = g_slowest.sorted(order);
    if (f) fprintf(f, "\nslowest %d frames (counters of 0.3 ms or more; messages fed at this frame's end and the frame "
                      "before; slowest scripts, exclusive):\n", n);
    for (int r = 0; r < n; r++) {
        const SlowFrame &x = g_slowf[order[r]];
        char nm[32];
        snprintf(nm, sizeof nm, "#%d", r + 1);
        part("slow_ms", nm, x.ms, x.us / 1e6);
        if (!f) continue;
        fprintf(f, "  #%d  %.2f ms at %.3f s of the recording (window +%.3f s), frame %u, %u messages fed\n", r + 1, x.ms,
                x.us / 1e6, ((int64_t)x.us - (int64_t)g_plan.start_us) / 1e6, x.index, x.fed);
        int ord[fstats::COUNTER_COUNT], k = 0;
        for (int i = 0; i < fstats::COUNTER_COUNT; i++) {
            if (ms(x.f.c[i].ticks) < 0.3 && !(i == fstats::GC && x.f.c[i].calls)) continue;
            int j = k++;
            while (j > 0 && x.f.c[ord[j - 1]].ticks < x.f.c[i].ticks) ord[j] = ord[j - 1], j--;
            ord[j] = i;
        }
        fprintf(f, "      counters:");
        for (int q = 0; q < k; q++) {
            const fstats::Slot &sl = x.f.c[ord[q]];
            fprintf(f, " %s %.2f/%u", fstats::k_counter_names[ord[q]], ms(sl.ticks), sl.calls);
            if (ord[q] == fstats::MODEL_PROCESS || ord[q] == fstats::TEXTURE_LOAD || ord[q] == fstats::GC ||
                ord[q] == fstats::WR_M2_ANIMATE)
                fprintf(f, "(%llu)", (unsigned long long)sl.bytes);
            fprintf(f, ";");
        }
        fprintf(f, "\n");
        putOps(f, "messages", x.ops);
        putOps(f, "messages the frame before", x.prev_ops);
        if (x.nfn || x.script_ms > 0) {
            fprintf(f, "      scripts %.2f ms in all:", x.script_ms);
            for (int i = 0; i < x.nfn; i++)
                if (x.fn[i].ms >= 0.05)
                    fprintf(f, "%s %.2f ms/%u %s %s", i ? "," : "", x.fn[i].ms, x.fn[i].calls, x.fn[i].owner, x.fn[i].key);
            fprintf(f, "\n");
        }
    }
}

// A CSV written before a column was added gets the new header line (its old rows
// just have the last fields empty).
void addCsvColumn(const char *path, const char *header) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    std::string all;
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) all.append(buf, n);
    fclose(f);
    size_t eol = all.find('\n');
    if (eol == std::string::npos || all.compare(0, eol + 1, header) == 0) return;
    if (all.compare(0, 5, "date,") != 0) return; // not ours
    std::string tmp = std::string(path) + ".tmp";
    FILE *o = fopen(tmp.c_str(), "wb");
    if (!o) return;
    size_t rest = all.size() - eol - 1;
    bool ok = fputs(header, o) >= 0 && fwrite(all.data() + eol + 1, 1, rest, o) == rest;
    ok = fclose(o) == 0 && ok;
    if (!ok || !MoveFileExA(tmp.c_str(), path, MOVEFILE_REPLACE_EXISTING)) DeleteFileA(tmp.c_str());
}

void writeSummary() {
    ensureDirs();
    SYSTEMTIME st;
    GetLocalTime(&st);
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%sResults\\bench_%04u-%02u-%02u_%02u%02u%02u.txt", g_rdir, st.wYear, st.wMonth,
             st.wDay, st.wHour, st.wMinute, st.wSecond);
    FILE *f = fopen(path, "w");
    double secs = (g_plan.end_us - g_plan.start_us) / 1e6;
    double avg = g_hist.avg();
    double var = g_hist.frames ? g_hist.sum_sq / g_hist.frames - avg * avg : 0;
    double sd = var > 0 ? sqrt(var) : 0;
    const char *file = baseName(g_play_path);
    if (f) {
        fprintf(f, "netplay %s, window %.1f-%.1f s (%.1f s of the recording)%s%s\n", file, g_plan.start_us / 1e6,
                g_plan.end_us / 1e6, secs, g_variant[0] ? ", with " : "", g_variant);
        fprintf(f, "fed %u messages (%u skipped), %u live messages dropped, %u sends blocked\n", g_fed, g_skipped,
                g_dropped_live, g_blocked);
        // Lua call/return hook (ClassicAPI's scriptProfile=1 sets one): ~10x the cost of every
        // Lua call, so results with and without it do not compare (docs/luavm-callpath.md).
        if (lua_State L = lua::getContext()) {
            uint8_t mask = *(volatile uint8_t *)((uintptr_t)L + 0x30);
            fprintf(f, "Lua hook: %s\n", mask & 3 ? "call/return hook set (script profiling on)" : "none");
        }
        fprintf(f, "frames %u, avg %.3f ms (%.1f fps), sd %.3f, p50 %.2f, p95 %.2f, p99 %.2f, max %.2f ms\n",
                g_hist.frames, avg, avg > 0 ? 1000 / avg : 0, sd, g_hist.percentile(0.5), g_hist.percentile(0.95),
                g_hist.percentile(0.99), g_hist.max_ms);
        CpuWindow cw = cpuWindow(g_hist.frames);
        if (cw.ok)
            fprintf(f, "CPU per frame: main thread %.3f ms, whole process %.3f ms; other programs %.1f%% of the "
                       "cores%s\n",
                    cw.main_ms, cw.proc_ms, cw.other_pct,
                    cw.other_pct >= 5 ? " (busy: this run may be disturbed)" : "");
        fprintf(f, "run %d of this game process (%s), %d run(s) left after it, game window not in front in %u "
                   "frames%s; last world load %.0f ms\n",
                g_run_in_proc, g_run_in_proc == 1 ? "cold" : "warm", g_cfg_runs, g_bg_frames,
                g_bg_frames ? " (not like the others)" : "", fstats::lastWorldLoadMs());
        { // 1.0.1: the camera and the client's effect lists (netplay_camera, netplay_fxflush)
            char a[256], b[256];
            camstate::format(g_cam_start, a, sizeof a);
            camstate::format(g_cam_end, b, sizeof b);
            fprintf(f, "camera at the window start: %s\ncamera at the window end: %s\n", a, b);
            fprintf(f, "camera %s (%.3f from it before, yards or radians)\n",
                    g_cam_reset ? "put back to the session's reference at the catch-up's end"
                                : g_cfg_camera ? "NOT put back (no camera or no reference)" : "left as it was (netplay_camera=0)",
                    g_cam_moved);
            fprintf(f, "finished effects: %u released at the run's start%s, %u at the window end\n", g_fx_dropped,
                    g_cfg_fxflush ? "" : " (netplay_fxflush=0)", g_fx_end_finished);
        }
        if (!g_variant_ok) fprintf(f, "VARIANT NOT APPLIED IN FULL: %s (see Logs\\ducielperf.log)\n", g_variant);
        uint32_t frames = g_frames1 - g_frames0;
        if (g_counting0 && frames) {
            fprintf(f, "counters over the window (ms/frame, calls/frame), as /dperf wr:\n");
            for (int i = 0; i < fstats::COUNTER_COUNT; i++) {
                double ms = timing::ms(g_tot1.c[i].ticks - g_tot0.c[i].ticks) / frames;
                double calls = (double)(g_tot1.c[i].calls - g_tot0.c[i].calls) / frames;
                if (ms >= 0.005 || calls >= 0.05)
                    fprintf(f, "  %-16s %8.3f ms %10.1f calls\n", fstats::k_counter_names[i], ms, calls);
            }
        } else {
            fprintf(f, "(frame counters off: framestats=1 adds the /dperf wr parts)\n");
        }
    }
    {   // 0.9.65: spikes, uiUpdate parts, addons; bench_parts.csv (one line per value, every run)
        char pp[MAX_PATH], row[160];
        snprintf(pp, sizeof pp, "%sResults\\bench_parts.csv", g_rdir);
        bool fresh_parts = GetFileAttributesA(pp) == INVALID_FILE_ATTRIBUTES;
        FILE *parts = fopen(pp, "a");
        if (parts && fresh_parts) fprintf(parts, "date,file,kind,name,ms_per_frame,calls_per_frame\n");
        snprintf(row, sizeof row, "%04u-%02u-%02u %02u:%02u:%02u,%s", st.wYear, st.wMonth, st.wDay, st.wHour,
                 st.wMinute, st.wSecond, baseName(g_play_path));
        uint32_t frames = g_counting0 ? g_frames1 - g_frames0 : 0;
        writeSpikes(f, parts, row, frames);
        if (parts) fclose(parts);
    }
    if (f) fclose(f);
    char csv[MAX_PATH];
    snprintf(csv, sizeof csv, "%sResults\\bench_runs.csv", g_rdir);
    // 1.0: the columns after variant (docs/bench-campaign.md); older rows leave them empty.
    const char *header = "date,file,window_s,frames,avg_ms,sd_ms,p50_ms,p95_ms,p99_ms,max_ms,fed,packet_ms,"
                         "world_render_ms,ui_onupdate_ms,present_ms,ui_update_ms,variant,version,tag,run_in_proc,"
                         "runs_left,variant_ok,main_cpu_ms,proc_cpu_ms,other_cpu_pct,bg_frames,cursor_fixes,"
                         "lua_hook,gc_ms,load_ms,window_start_s,cam_yaw_deg,cam_pitch_deg,cam_dist,cam_moved,"
                         "cam_reset,fx_finished,fx_released\n";
    bool fresh = GetFileAttributesA(csv) == INVALID_FILE_ATTRIBUTES;
    if (!fresh) addCsvColumn(csv, header); // 0.9.68: the variant column, to a file of older runs
    FILE *c = fopen(csv, "a");
    if (c) {
        if (fresh) fputs(header, c);
        uint32_t frames = g_frames1 - g_frames0;
        auto per = [&](int i) {
            return g_counting0 && frames ? timing::ms(g_tot1.c[i].ticks - g_tot0.c[i].ticks) / frames : 0.0;
        };
        CpuWindow cw = cpuWindow(g_hist.frames);
        int hook = -1;
        if (lua_State L = lua::getContext()) hook = (*(volatile uint8_t *)((uintptr_t)L + 0x30) & 3) ? 1 : 0;
        char cam[96] = ",,"; // 1.0.1: at the window start, empty without a camera
        const camstate::State &cs = g_cam_start;
        if (cs.ok)
            snprintf(cam, sizeof cam, "%.2f,%.2f,%.2f", (cs.v[camstate::YAW] + cs.v[camstate::YAW_OFS]) * 57.2957795,
                     (cs.v[camstate::PITCH] + cs.v[camstate::PITCH_OFS]) * 57.2957795, cs.v[camstate::DIST]);
        fprintf(c,
                "%04u-%02u-%02u %02u:%02u:%02u,%s,%.1f,%u,%.3f,%.3f,%.2f,%.2f,%.2f,%.2f,%u,%.3f,%.3f,%.3f,%.3f,%.3f,%s,"
                "%s,%s,%d,%d,%d,%.4f,%.4f,%.2f,%u,%u,%d,%.4f,%.0f,%.1f,%s,%.4f,%d,%u,%u\n",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, file, secs, g_hist.frames, avg, sd,
                g_hist.percentile(0.5), g_hist.percentile(0.95), g_hist.percentile(0.99), g_hist.max_ms, g_fed,
                per(fstats::PACKET), per(fstats::WORLD_RENDER), per(fstats::UI_ONUPDATE), per(fstats::PRESENT),
                per(fstats::UI_UPDATE), g_variant, DP_VERSION, g_tag, g_run_in_proc, g_cfg_runs, g_variant_ok ? 1 : 0,
                cw.ok ? cw.main_ms : 0.0, cw.ok ? cw.proc_ms : 0.0, cw.ok ? cw.other_pct : -1.0, g_bg_frames,
                g_cursor_held_window, hook, per(fstats::GC), fstats::lastWorldLoadMs(),
                g_plan.world_us != ~0ull && g_plan.start_us > g_plan.world_us ? (g_plan.start_us - g_plan.world_us) / 1e6
                                                                               : 0.0,
                cam, g_cam_moved, g_cam_reset ? 1 : 0, g_fx_end_finished, g_fx_dropped);
        fclose(c);
    }
    LOG("netplay: done, %u frames avg %.3f ms p95 %.2f ms, Lua heap %.0f MB; summary %s", g_hist.frames, avg,
        g_hist.percentile(0.95), fstats::gc::heapBytes() / 1048576.0, path);
    snprintf(g_msg, sizeof g_msg, "done: %u frames, avg %.2f ms, p95 %.2f ms (Replays\\Results\\bench_runs.csv)",
             g_hist.frames, avg, g_hist.percentile(0.95));
    shadow::logSummary("benchmark run"); // diff check totals of the targets in check mode
    shadowtargets::logStats("benchmark run");
}

void beginWindow(int64_t now) {
    g_measuring = true;
    g_last_frame_t = now;
    memset(g_hist.bucket, 0, (FrameHist::BUCKETS + 1) * 4);
    g_hist.frames = 0, g_hist.sum_ms = g_hist.sum_sq = g_hist.max_ms = 0;
    g_counting0 = fstats::snapshotTotals(&g_tot0, &g_frames0);
    g_bg_frames = 0;
    spikesBegin();
    logCamera("at the window's start", &g_cam_start); // 1.0.1
    cpuMark(g_cpu0); // 1.0: last, nearest the first measured frame
    capianim::resetCbTime(); // capi_cbtime
    LOG("netplay: window starts (%u messages fed), Lua heap %.0f MB", g_fed, fstats::gc::heapBytes() / 1048576.0);
    if (g_cfg_modsample) { // main-thread time by module over the window (Logs\ducielperf_reports.log)
        double secs = (double)(g_plan.end_us - g_plan.start_us) / 1e6;
        const char *why = perf::moduleSampleStart(secs, "replay benchmark window");
        LOG("netplay: modsample over the window (%.0f s): %s", secs, why ? why : "started");
    }
}

void restartBench();

void endWindow() {
    cpuMark(g_cpu1); // 1.0: first, nearest the last measured frame
    g_measuring = false;
    bool counting = fstats::snapshotTotals(&g_tot1, &g_frames1);
    g_counting0 = g_counting0 && counting;
    spikesEnd();
    logCamera("at the window's end", &g_cam_end); // 1.0.1
    logFx("at the window's end", &g_fx_end_finished);
    if (g_cfg_modsample) perf::moduleSampleStart(0, nullptr); // the sample ends with the window
    capianim::flushCbTime(); // DucielPerf.lua's EventRegistry timing (capi_cbtime=1) to the reports log
    writeSummary();
    if (g_session && g_cfg_runs > 0) return restartBench(); // 0.9.68: the next run in this session
    restoreVariant();
    g_state = DONE;
    unmap();
    if (g_exit) endProcess("benchmark done, netplay_exit=1");
}

// Feeds the pending packet; a world entry stops the clock until the client's map is loaded.
void feedPending(int64_t now) {
    uint16_t op = g_pending.op;
    if (op == SMSG_NEW_WORLD || op == SMSG_LOGIN_VERIFY_WORLD) {
        g_worldport_ack = false;
        g_wait_ack = true;
        g_entry_t = now;
        g_after_entry_us = nextWorldFrame(g_pending.us);
        virtFree(); // the map loads at real speed
    }
    g_feed_us = g_pending.us;
    feedRecord(g_pending);
    g_fed_us = g_pending.us;
    nextPacket();
}

// Watch replay: back to `target`, from the recording's world entry (packets change
// the world and cannot be undone): every object goes, the entry is fed again (a
// loading screen), then the recording is played fast up to target.
// --- Save states (WorldTracker, netrec_core.h) -----------------------------------------------

bool inflateZlib(const uint8_t *in, size_t n, uint8_t *out, size_t size) {
    static libdeflate_decompressor *d = libdeflate_alloc_decompressor(); // main thread only
    size_t got = 0;
    return d && libdeflate_zlib_decompress(d, in, n, out, size, &got) == LIBDEFLATE_SUCCESS && got == size;
}

std::vector<WorldMsg> g_snap;  // the save state to feed after the entry's ack
uint32_t g_snap_osms;          // the recording client's clock at the state's moment
constexpr uint64_t LONG_JUMP_US = 120000000; // further ahead than this: rebuilt from a save state
size_t g_snap_resume_pos;      // the first record after it
uint64_t g_snap_at;
constexpr uint64_t SNAP_LEAD_US = 3000000; // the last seconds before a target are played, not rebuilt

// The save state a build read (SnapshotBuild ok, snap) becomes the one to feed after the
// entry's ack; the entry it belongs to is fed first. ms: the reading's time, for the log.
void takeSnapshot(SnapshotBuild &b, double ms, const char *how) {
    g_snap.swap(b.msgs);
    b.msgs.clear();
    g_snap_osms = b.osms;
    g_snap_resume_pos = b.resume_pos;
    g_snap_at = b.at;
    g_snap_ready = true;
    size_t bytes = 0;
    for (const auto &m : g_snap) bytes += m.bytes.size();
    LOG("netplay: save state at %.1f s: %u objects, %u moves, %u client state messages, %u parse errors; %u messages "
        "(%.0f KB), built in %.1f ms%s from %u records",
        b.at / 1e6, b.objects, b.moves, b.state, b.errors, (unsigned)g_snap.size(), bytes / 1024.0, ms, how,
        b.records);
    g_rd.pos = g_frames.pos = b.entry_pos;
}

// The world at `at`, from the recording (no client involved): the last world entry
// before it, and the messages that rebuild what it held. False when the recording
// has no entry before `at` or did not parse. All at once (a benchmark's start: the
// game is loading); a watch replay's rewind reads it over frames (rewindFrame).
bool buildSnapshot(uint64_t at, std::unordered_set<uint64_t> *created, uint64_t created_until) {
    int64_t t0 = timing::now();
    SnapshotBuild *b = new SnapshotBuild;
    b->start(g_data, g_size, g_plan.entry_pos, &inflateZlib, true, at, created ? created_until : 0);
    b->step(UINT32_MAX);
    bool ok = b->ok;
    if (ok) {
        if (created) created->swap(b->created);
        takeSnapshot(*b, timing::ms(timing::now() - t0), "");
    }
    delete b;
    return ok;
}

// Every object the recording creates from the record at `pos` up to `until`.
void createdUpTo(size_t pos, uint64_t until, std::unordered_set<uint64_t> &out) {
    out.clear();
    WorldTracker w;
    w.inflate = &inflateZlib;
    w.created = &out;
    Reader r;
    r.data = g_data, r.size = g_size, r.pos = pos;
    Rec x;
    while (r.next(x) && x.us <= until) w.feed(x, pos);
}

// After the entry's world port ack: the save state, then the recording from there on.
void feedSnapshot(int64_t now) {
    Rec r;
    memset(&r, 0, sizeof r);
    r.type = REC_PACKET;
    uint32_t delta = osTimeMs() - g_snap_osms; // the state's moment is now
    for (const auto &m : g_snap) {
        r.us = m.us, r.tick = m.tick, r.osms = m.osms;
        r.msg = m.bytes.data(), r.msg_size = (uint32_t)m.bytes.size(), r.op = get16(m.bytes.data());
        feedRecord(r, &delta);
    }
    g_feed_us = g_snap_at;
    LOG("netplay: save state fed (%u messages) in %.1f ms", (unsigned)g_snap.size(), timing::ms(timing::now() - now));
    g_snap.clear();
    g_snap.shrink_to_fit();
    g_snap_ready = false;
    g_rd.pos = g_frames.pos = g_snap_resume_pos;
    g_have_fr_prev = g_have_fr_next = false;
    nextPacket();
    g_fed_us = g_snap_at;
    g_after_entry_us = g_snap_at;
}

void dropBuild() {
    delete g_build;
    g_build = nullptr;
}

// Watch replay: to `target`, rebuilt from the recording (packets change the world
// and cannot be undone): every object goes, then the last world entry before the
// target is fed (a loading screen), then a save state of the world a few seconds
// before the target, then the recording is played fast up to it. Without a save
// state (target close to the start), everything from the entry is played fast.
// 1.2: the click only starts reading the recording (SnapshotBuild); the replay
// stands still while rewindFrame reads it a slice per frame, then clears the world
// and feeds the entry. A rewind clicked during the reading starts it again.
void rewindTo(int64_t now, uint64_t target) {
    virtFree();
    rebase(now, clockUs(now)); // the bar stays where it was while the state is read
    g_seeking = g_wait_ack = false;
    g_snap_ready = false;
    uint64_t at = target > g_plan.entry_us + SNAP_LEAD_US ? target - SNAP_LEAD_US : 0;
    bool snap = at > g_plan.entry_us + 20000000;
    if (!g_build) g_build = new SnapshotBuild;
    g_build->start(g_data, g_size, g_plan.entry_pos, &inflateZlib, snap, at, target);
    g_build_t = now;
    g_build_frames = 0, g_build_ms = 0;
    g_rewind_to = target;
    g_seek_us = target; // DucielReplay: "rewinding to" it
    g_rewinding = true;
    LOG("netplay: rewind to %.1f s (%s)", target / 1e6, snap ? "from a save state" : "from the start");
}

// A rewind's reading, a slice per frame within the seek budget; once read, the world goes
// and the entry is fed (FEEDING_ENTRY, the next frame). True when the frame is spent.
bool rewindFrame(int64_t now) {
    if (!g_build) return false;
    int64_t budget = tFromUs((int64_t)g_seek_budget_ms * 1000);
    while (!g_build->step(64) && timing::now() - now <= budget) {
    }
    g_build_frames++;
    g_build_ms += timing::ms(timing::now() - now);
    if (!g_build->done) return true;
    SnapshotBuild &b = *g_build;
    if (b.snap && !b.ok) { // no world entry before `at`: everything from the entry is played fast
        LOG("netplay: rewind: no save state at %.1f s, played from the entry", b.at / 1e6);
        b.start(g_data, g_size, g_plan.entry_pos, &inflateZlib, false, 0, g_rewind_to);
        return true;
    }
    g_rd.pos = g_frames.pos = g_plan.entry_pos;
    g_have_fr_prev = g_have_fr_next = g_have_pending = false;
    char how[64];
    snprintf(how, sizeof how, " over %u frames (%.0f ms)", g_build_frames, timing::ms(timing::now() - g_build_t));
    if (b.snap) takeSnapshot(b, g_build_ms, how);
    else
        LOG("netplay: rewind read from the entry in %.1f ms%s", g_build_ms, how);
    clearLiveObjects(&b.created); // what the rebuilt world creates again stays
    dropBuild();
    g_rewinds++;
    rebase(now, g_plan.entry_us);
    g_state = FEEDING_ENTRY;
    return true;
}

// 0.9.68 (netplay_session=1): the next benchmark run in this game session. The world is
// rebuilt as for the first run (the entry, the same save state, the preroll), so every run
// replays the same messages; but the game is warm now (models, textures, shaders loaded,
// a bigger Lua heap): for A/B of live settings, not for builds or first-time spikes.
void restartBench() {
    consumeRun();
    // The replayed fight keeps the raid in combat from one run to the next, so gcdefer never
    // sees it end and the garbage of every run piled up to the client's 500 MB Lua limit.
    // One full collection here, during the reload: each run starts from the same clean heap.
    if (!fstats::gc::collectSoon()) LOG("netplay: no Lua state seen yet, no collection between runs");
    g_fed = g_skipped = g_dropped_live = g_blocked = 0;
    g_caught_up = g_seeking = g_wait_ack = g_paused = false;
    g_have_fr_prev = g_have_fr_next = g_have_pending = false;
    g_rd.pos = g_frames.pos = g_plan.entry_pos;
    g_rewind_to = 0;
    g_target_set = false;
    std::unordered_set<uint64_t> keep;
    benchStart(keep);
    clearLiveObjects(&keep);
    benchFx(); // 1.0.1: what the run before left in the finished effects list
    applyVariant();
    g_run_in_proc++; // 1.0
    g_state = FEEDING_ENTRY;
    snprintf(g_msg, sizeof g_msg, "benchmark of %s: next run in this session (%d left after it)",
             baseName(g_play_path), g_cfg_runs);
    LOG("netplay: %s", g_msg);
}

// 0.9.68: Escape stops a benchmark. The cursor is held on the game window during a run,
// so the replay bar cannot be clicked: Escape (the game window in front) turns the
// benchmark off (netplay=0, the runs left dropped) and ends the game, as after a run.
void benchEscape() {
    if (g_watch || !g_hwnd || GetForegroundWindow() != g_hwnd || !(GetAsyncKeyState(VK_ESCAPE) & 0x8000)) return;
    g_cfg_play = 0, g_cfg_runs = 0;
    config_set_int("netplay", 0), config_set_int("netplay_runs", 0);
    restoreVariant();
    endProcess("benchmark stopped with Escape; turned off (netplay=0)");
}

void replayFrame() {
    int64_t now = timing::now();
    benchEscape();
    if (g_measuring) {
        g_hist.add(timing::ms(now - g_last_frame_t));
        g_last_frame_t = now;
        if (g_hwnd && GetForegroundWindow() != g_hwnd) g_bg_frames++; // 1.0: another window in front
    }
    if (rewindFrame(now)) return; // 1.2
    if (g_state == FEEDING_ENTRY) {
        if (!nextPacket()) return fail("recording ends at its entry");
        rebase(now, g_pending.us);
        step("feeding the world entry (0x%03X)", g_pending.op);
        feedPending(now); // TRANSFER_PENDING first when the recording has one: then its NEW_WORLD
        seekTo(now, g_rewind_to > g_plan.realtime_us ? g_rewind_to : g_plan.realtime_us);
        g_rewind_to = 0;
        g_state = PLAYING;
        return;
    }
    if (g_state != PLAYING) return;

    if (g_wait_ack) {
        if (!g_worldport_ack) {
            if (timing::ms(now - g_entry_t) > 60000)
                return fail("no world port ack 60 s after a world entry (map not loaded?)");
            return;
        }
        g_wait_ack = false;
        if (g_snap_ready) feedSnapshot(now); // a rewind: the world as it was, then on from there
        // Not "in world": the client gets there only with the player's create block,
        // which comes after the ack in the recording. Played fast up to where the
        // recording was in the world again (the recorded loading screen).
        if (!g_seeking || g_seek_us < g_after_entry_us) seekTo(now, g_after_entry_us);
        virtFollow(); // the client's clock follows the replay again
    }

    answerNames(); // 0.9.65
    if (g_seeking) {
        // Watch replays seek with a larger budget (the game is only showing progress),
        // and skip what only shows something (combat log, chat, spell visuals) up to
        // the last SEEK_KEEP_US before the target.
        int64_t budget = tFromUs((int64_t)(g_watch ? g_seek_budget_ms : g_budget_ms) * 1000);
        while (g_have_pending && g_pending.us < g_seek_us && g_pending.us < g_plan.end_us) {
            uint16_t op = g_pending.op;
            if (g_watch && g_pending.us + SEEK_KEEP_US < g_seek_us && skipWhenSeeking(op)) {
                g_seek_skipped++;
                g_fed_us = g_pending.us;
                nextPacket();
                continue;
            }
            feedPending(now);
            if (g_wait_ack || op == SMSG_TRANSFER_PENDING) break;
            if (timing::now() - now > budget) break;
        }
        followRecorded(g_fed_us);
        if (g_wait_ack) return;
        if (!g_have_pending || g_pending.us >= g_seek_us || g_pending.us >= g_plan.end_us) {
            g_seeking = false;
            if (g_rewinding) {
                g_rewinding = false;
                LOG("netplay: rewound (%u messages fed in all, %u skipped while seeking)", g_fed, g_seek_skipped);
            }
            rebase(timing::now(), g_seek_us > g_rec0 ? g_seek_us : g_rec0);
            feedClock(g_rec0); // 0.9.65: the game clock at the recording's time (catch-up and seeks play fast)
            if (!g_caught_up) {
                g_caught_up = true;
                if (!g_watch) benchCamera(); // 1.0.1: the same camera every run, before the preroll
                if (!g_watch) parkCursor(); // 0.9.65: before the preroll
                step("caught up (%u messages), playing from %.1f s", g_fed, g_rec0 / 1e6);
                g_starting = false;
            }
        }
        return;
    }

    bool world = wow::isInGame() && !fstats::loadingScreen();
    if (!g_watch && !world) {
        if (g_measuring) return fail("a loading screen during the window (world change in the recording?)");
        rebase(now, clockUs(now)); // before the window (the entry's loading screen): the clock waits
        return;
    }
    uint64_t us = clockUs(now);
    g_frame_us = us; // 0.9.65: for the frame's spike record
    if (!g_paused) {
        while (g_have_pending && g_pending.us <= us && g_pending.us < g_plan.end_us) {
            feedPending(now);
            if (g_wait_ack) {
                rebase(now, g_fed_us); // the clock waits at the world entry
                return;
            }
        }
    }
    followRecorded(us, g_paused);
    if (!g_watch && g_caught_up) holdCursor(); // 0.9.65
    if (!g_watch) {
        if (!g_measuring && us >= g_plan.start_us) beginWindow(timing::now());
        if (us >= g_plan.end_us || !g_have_pending) {
            if (!g_measuring) beginWindow(timing::now());
            endWindow();
        }
        return;
    }
    if (us >= g_plan.end_us || (!g_have_pending && !g_paused)) {
        virtFree();
        g_state = DONE;
        snprintf(g_msg, sizeof g_msg, "replay ended (%u messages); close the game to play again", g_fed);
        LOG("netplay: watch replay ended at %.1f s", us / 1e6);
    }
}

// --- Leaving a watch replay (0.9.68) ---------------------------------------------------------
// The replay stops where it is and the client logs out (the addon calls Logout() next):
// the server answers the logout request as for any logout, the client leaves the world
// (its object manager, the addons' Lua state) and shows the character screen, and the
// next world entry is an ordinary live one. The logout's SavedVariables save is skipped:
// the addons hold the replayed world (and what they changed before the replay is lost,
// as with "Close game").

void setFreecam(bool on);

void __cdecl saveVarsDetour() {
    if (g_skip_sv) {
        g_skip_sv = false;
        // The files are not written, but the addons are marked unloaded as the save
        // does (0x51FA03), so the next world entry loads them again.
        int n = clearAddonLoadedFlags(
            0xBE1B6C, 0xBE1B64, [](uint32_t a) { return *(const uint32_t *)(uintptr_t)a; },
            [](uint32_t a) { *(uint8_t *)(uintptr_t)a = 0; });
        LOG("netplay: SavedVariables not written (leaving a replay); %d addons marked unloaded", n);
        return;
    }
    o_save_vars();
}

bool beginLeave() {
    if (!o_save_vars) {
        snprintf(g_msg, sizeof g_msg, "cannot leave: the SavedVariables hook is not installed (close the game)");
        return false;
    }
    if (g_wait_ack || g_world_load_depth || g_state == FEEDING_ENTRY) {
        snprintf(g_msg, sizeof g_msg, "loading the map, wait a moment");
        return false;
    }
    if (!g_leaving) {
        setFreecam(false);
        virtFree(); // the client's clock at real speed again (it never goes back)
        dropBuild(); // 1.2: a rewind being read is dropped
        g_paused = g_seeking = g_rewinding = false;
        g_state = DONE;
        g_leaving = g_skip_sv = true;
        g_starting = true; // the leave's steps too, up to finishLeave
        step("leaving at %.1f s: logging out to the character screen", g_fed_us / 1e6);
    }
    snprintf(g_msg, sizeof g_msg,
             "leaving the replay: logging out to the character screen (nothing of the replay is saved)");
    return true;
}

// The client is out of the world: SMSG_LOGOUT_COMPLETE handled, or the connection lost. Back to live play.
void finishLeave(const char *why = "replay left: back at the character screen") {
    g_leaving = g_replaying = g_watch = false;
    replaysandbox::setReplaying(false);
    g_state = IDLE;
    unmap();
    g_plan.ok = false;
    g_fed = g_skipped = g_dropped_live = g_blocked = g_sends_logged = g_rewinds = g_seek_skipped = 0;
    g_speed = 1;
    g_paused = g_seeking = g_caught_up = g_rewinding = g_wait_ack = g_snap_ready = false;
    dropBuild();
    g_have_fr_prev = g_have_fr_next = g_have_pending = false;
    g_rewind_to = 0, g_cur_move_flags = 0, g_target_set = false;
    g_snap.clear();
    g_live.reset(); // the live world is the next world entry's
    g_live.have_entry = false;
    snprintf(g_msg, sizeof g_msg, "%s", why);
    step("%s; live play from the next world entry", why);
    g_starting = false;
    fstats::wd::setNote("");
}

// 1.3.1: the world is left during a watch replay and not by *Leave*: the connection was lost (the
// server's logout messages are dropped in a replay). Up to 1.3 the replay went on behind the login
// screen and dropped the server's messages, those of a new login too. As after *Leave*, nothing of
// the replay is saved.
void worldLeftInReplay() {
    if (!g_replaying || !g_watch) return; // *Leave*: finishLeave has run, at SMSG_LOGOUT_COMPLETE
    if (g_in_replay_frame || g_feeding) { // never seen: the world is left from the main loop's events
        LOG("netplay: world left while the replay feeds a message");
        g_state = DONE;
        return;
    }
    if (g_freecam) setFreecam(false);
    virtFree();
    g_skip_sv = o_save_vars != nullptr;
    g_starting = true;
    finishLeave("replay ended: the connection to the server was lost");
}

// --- Detours ------------------------------------------------------------------------------

uint32_t __fastcall processDetour(uint32_t client, int edx, uint32_t tick, uint32_t msg) {
    bool main = timing::threadId() == fstats::g_main_tid || !fstats::g_main_tid;
    // 1.0.1: the network journal (netlog.cpp): live messages, not the replay's own.
    if (netlog::g_on && msg && !g_feeding)
        netlog::onReceive(msg, g_depth > 0, g_depth == 0 && main && g_replaying && !(g_leaving && leaveReceive(messageOp(msg))));
    if (g_depth == 0 && main && !g_feeding) {
        g_client = client;
        if (g_replaying) {
            uint16_t op = msg ? messageOp(msg) : 0;
            if (!g_leaving || !leaveReceive(op)) {
                g_dropped_live++;
                return 1;
            }
            // 0.9.68: a logout message while leaving a replay. SMSG_LOGOUT_COMPLETE ends
            // the leave before the client handles it: its handler goes to the character
            // screen, which asks for the character list (CMSG_CHAR_ENUM) at once, and
            // that request (and its answer) must pass, or the screen stays on
            // "Retrieving character list".
            if (op == SMSG_LOGOUT_COMPLETE) finishLeave();
            g_depth++;
            uint32_t r = fstats::timedPacket((void *)o_process, client, tick, msg);
            g_depth--;
            return r;
        }
        if (msg) trackControl(msg); // 0.9.68
        if (g_live_on && msg) liveFeed(tick, msg);
        if (g_rec == REC_ARMED && msg && isEntryOp(messageOp(msg))) openRecording(); // starts with the entry
        if (g_rec == REC_ON && msg) recordMessage(tick, msg);
    }
    g_depth++;
    uint32_t r = fstats::timedPacket((void *)o_process, client, tick, msg);
    g_depth--;
    return r;
}

uint32_t __fastcall sendDetour(uint32_t client, int edx, uint32_t store) {
    if (netlog::g_on && store) { // 1.0.1: the network journal; a replay blocks all but pings and the leave
        uint32_t op = netlog::sendOp(store);
        netlog::onSend(store, g_replaying && op != CMSG_PING && !(g_leaving && leaveSend(op)));
    }
    if ((g_replaying || g_rec == REC_ON) && store) {
        const uint8_t *buf = *(const uint8_t **)(uintptr_t)(store + 4);
        uint32_t size = *(const uint32_t *)(uintptr_t)(store + 0x10);
        uint32_t op = buf && size >= 4 ? get32(buf) : 0;
        if (g_replaying) {
            if (op == MSG_MOVE_WORLDPORT_ACK && !g_worldport_ack) {
                g_worldport_ack = true;
                step("world port ack from the client (map loaded), %u messages fed", g_fed);
            }
            if (op == CMSG_NAME_QUERY && size >= 12 && g_cfg_names) waitName(get64(buf + 4)); // answered next frame
            if (g_leaving && leaveSend(op)) {
                LOG("netplay: leaving the replay: 0x%03X sent", op);
                return o_send(client, edx, store);
            }
            if (op != CMSG_PING) {
                if (g_sends_logged < 24) g_sends_logged++, LOG("netplay: send 0x%03X (%u bytes) blocked", op, size);
                g_blocked++;
                return 0;
            }
        } else if (recordInput(op)) {
            append(REC_INPUT, buf, size < INPUT_MAX_BYTES ? size : INPUT_MAX_BYTES, nullptr, 0);
            g_rec_inputs++;
        }
    }
    return o_send(client, edx, store);
}

// --- Freecam ------------------------------------------------------------------------------------

// First person: the camera stands at its own point, moved with the player's movement
// keys (its bindings: forward, back, strafe or turn left / right, jump = up; Ctrl =
// down; Shift faster), and looks where the mouse turns it. While the freecam is on
// (and nothing is typed) those keys do not reach the game.

// A binding's key name (GetBindingKey) as a virtual key, 0 for what is not handled
// (modified keys, mouse buttons).
uint8_t keyNameToVk(const char *s, size_t n) {
    char k[16];
    if (n == 0 || n >= sizeof k) return 0;
    memcpy(k, s, n);
    k[n] = 0;
    if (n == 1 && ((k[0] >= 'A' && k[0] <= 'Z') || (k[0] >= '0' && k[0] <= '9'))) return (uint8_t)k[0];
    if (strchr(k, '-')) return 0; // SHIFT-W and the like
    struct {
        const char *name;
        uint8_t vk;
    } const names[] = {{"SPACE", VK_SPACE},   {"UP", VK_UP},        {"DOWN", VK_DOWN},     {"LEFT", VK_LEFT},
                       {"RIGHT", VK_RIGHT},   {"HOME", VK_HOME},    {"END", VK_END},       {"INSERT", VK_INSERT},
                       {"DELETE", VK_DELETE}, {"PAGEUP", VK_PRIOR}, {"PAGEDOWN", VK_NEXT}, {"TAB", VK_TAB}};
    for (const auto &e : names)
        if (strcmp(k, e.name) == 0) return e.vk;
    if (strncmp(k, "NUMPAD", 6) == 0 && k[6] >= '0' && k[6] <= '9' && !k[7]) return (uint8_t)(VK_NUMPAD0 + k[6] - '0');
    return 0;
}

// "F:Z,UP;B:S,DOWN;L:Q,A,LEFT;R:D,RIGHT;U:SPACE" (the addon, from the bindings).
void setFreecamKeys(const char *spec) {
    memset(g_fc_keys, 0, sizeof g_fc_keys);
    for (const char *p = spec; p && *p;) {
        const char *end = strchr(p, ';');
        if (!end) end = p + strlen(p);
        int dir = -1;
        if (end - p >= 2 && p[1] == ':') {
            switch (p[0]) {
            case 'F': dir = FC_FWD; break;
            case 'B': dir = FC_BACK; break;
            case 'L': dir = FC_LEFT; break;
            case 'R': dir = FC_RIGHT; break;
            case 'U': dir = FC_UP; break;
            }
        }
        if (dir >= 0) {
            int n = 0;
            for (const char *q = p + 2; q < end && n < FC_KEYS;) {
                const char *c = q;
                while (c < end && *c != ',') c++;
                uint8_t vk = keyNameToVk(q, (size_t)(c - q));
                if (vk) g_fc_keys[dir][n++] = vk;
                q = c < end ? c + 1 : end;
            }
        }
        p = *end ? end + 1 : end;
    }
    // Defaults where the bindings gave nothing; Space is always up.
    const uint8_t defaults[FC_DIRS] = {'W', 'S', 'A', 'D', VK_SPACE};
    for (int d = 0; d < FC_DIRS; d++)
        if (!g_fc_keys[d][0]) g_fc_keys[d][0] = defaults[d];
    for (int i = 0; i < FC_KEYS; i++)
        if (!g_fc_keys[FC_UP][i] || g_fc_keys[FC_UP][i] == VK_SPACE) {
            g_fc_keys[FC_UP][i] = VK_SPACE;
            break;
        }
}

bool freecamKey(WPARAM vk) {
    if (vk == VK_CONTROL || vk == VK_SPACE) return true;
    for (int d = 0; d < FC_DIRS; d++)
        for (int i = 0; i < FC_KEYS && g_fc_keys[d][i]; i++)
            if (g_fc_keys[d][i] == vk) return true;
    return false;
}

LRESULT CALLBACK freecamWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    // Releases always reach the game: a key already down when the freecam came on would stay down for it.
    if (g_freecam && g_freecam_keys && m == WM_KEYDOWN && freecamKey(w)) return 0;
    return g_wnd_unicode ? CallWindowProcW(g_old_wndproc, h, m, w, l) : CallWindowProcA(g_old_wndproc, h, m, w, l);
}

BOOL CALLBACK findGameWindow(HWND h, LPARAM) {
    DWORD pid = 0;
    DWORD tid = GetWindowThreadProcessId(h, &pid);
    if (pid == GetCurrentProcessId() && tid == fstats::g_main_tid && IsWindowVisible(h) && !GetParent(h)) {
        g_hwnd = h;
        return FALSE;
    }
    return TRUE;
}

void subclassWindow() {
    if (g_old_wndproc) return;
    if (!g_hwnd) EnumWindows(&findGameWindow, 0);
    if (!g_hwnd) {
        LOG("netplay: freecam: the game window was not found; its keys also reach the game");
        return;
    }
    g_wnd_unicode = IsWindowUnicode(g_hwnd) != 0;
    g_old_wndproc = (WNDPROC)(g_wnd_unicode ? SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, (LONG_PTR)&freecamWndProc)
                                            : SetWindowLongPtrA(g_hwnd, GWLP_WNDPROC, (LONG_PTR)&freecamWndProc));
}

bool keyDown(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
bool dirDown(int d) {
    for (int i = 0; i < FC_KEYS && g_fc_keys[d][i]; i++)
        if (keyDown(g_fc_keys[d][i])) return true;
    return false;
}

// Writes the freecam's angle into the camera's 3x3 matrix (camera +0x14; +0x38 near
// clip and +0x3C far clip follow it, as 0x511BC0 writes them), in the client's own
// layout (setViewMatrix, netrec_core.h). If the matrix does not match the client's
// view, nothing is written: the client's angle stays.
void writeViewMatrix(uint32_t cam, float cyaw, float cpitch) {
    float *m = (float *)(uintptr_t)(cam + 0x14);
    float dr = 0, dc = 0;
    bool ok = setViewMatrix(m, cyaw, cpitch, g_fc_yaw, g_fc_pitch, &dr, &dc);
    if (!ok && g_fc_matrix_ok)
        LOG("netplay: freecam: the camera matrix is not as expected (%.2f, %.2f); the view keeps the client's angle", dr,
            dc);
    g_fc_matrix_ok = ok;
}

void __fastcall cameraDetour(uint32_t ecx, uint32_t cam) {
    // From the first watch replay on, after it too: the client's clock keeps the replay's offset.
    uint8_t *c = wow::isValidPtr(cam) ? (uint8_t *)(uintptr_t)cam : nullptr;
    bool own = g_virt.on;
    uint32_t real = own ? (uint32_t)o_ostime() : 0;
    if (own) g_camclock.begin(c, g_virt.now(real, &recMs), real);
    g_in_camera = own;
    o_camera(ecx, cam);
    g_in_camera = false;
    real = own ? (uint32_t)o_ostime() : 0;
    if (own) g_camclock.end(c, g_virt.now(real, &recMs), real);
    if (!g_freecam || !g_replaying || !wow::isValidPtr(cam)) {
        g_fc_last = 0;
        return;
    }
    float *p = (float *)(uintptr_t)(cam + 8);
    // The client's view direction. From its own matrix once its layout is known (the
    // forward axis: first row or first column, found against the camera-to-player
    // line while the camera is well away from the player). Not from that line itself:
    // when the client's camera hits the ground or a wall it comes close to the player,
    // and the line swings (a right-button look up then flipped the freecam's view).
    float cyaw = g_fc_cyaw, cpitch = g_fc_cpitch;
    const float *m = (const float *)(uintptr_t)(cam + 0x14);
    uint32_t me = wow::getObjectByGUID(wow::getPlayerGUID());
    uint32_t mv = me ? rd<uint32_t>(me + addr::UNIT_MOVEMENT_OFFSET) : 0;
    float line[3] = {0, 0, 0}, line_len = 0;
    if (wow::isValidPtr(mv)) {
        line[0] = rd<float>(mv + addr::MOVEMENT_POS_X) - p[0];
        line[1] = rd<float>(mv + addr::MOVEMENT_POS_Y) - p[1];
        line[2] = rd<float>(mv + addr::MOVEMENT_POS_Z) + 1.5f - p[2];
        line_len = sqrtf(dot3(line, line));
    }
    if (g_fc_layout < 0 && line_len > 3.0f) {
        float n[3] = {line[0] / line_len, line[1] / line_len, line[2] / line_len};
        float row0[3] = {m[0], m[1], m[2]}, col0[3] = {m[0], m[3], m[6]};
        if (dot3(row0, n) > 0.97f) g_fc_layout = 1;
        else if (dot3(col0, n) > 0.97f) g_fc_layout = 0;
        if (g_fc_layout >= 0) LOG("netplay: freecam: camera matrix forward = first %s", g_fc_layout ? "row" : "column");
    }
    float fwd[3];
    bool have = false;
    if (g_fc_layout >= 0) {
        fwd[0] = m[0], fwd[1] = g_fc_layout ? m[1] : m[3], fwd[2] = g_fc_layout ? m[2] : m[6];
        have = fabsf(dot3(fwd, fwd) - 1.0f) < 0.05f;
        // The client did not rebuild its matrix this frame (it still holds the freecam's):
        // its view is then only known from the line.
        if (have && fabsf(fwd[0] - g_fc_written[0]) < 1e-6f && fabsf(fwd[1] - g_fc_written[1]) < 1e-6f &&
            fabsf(fwd[2] - g_fc_written[2]) < 1e-6f)
            have = false;
    }
    if (!have && line_len > 0.3f) {
        fwd[0] = line[0] / line_len, fwd[1] = line[1] / line_len, fwd[2] = line[2] / line_len;
        have = true;
    }
    if (have) {
        cyaw = atan2f(fwd[1], fwd[0]);
        cpitch = asinf(fwd[2] > 1 ? 1 : fwd[2] < -1 ? -1 : fwd[2]);
    }
    if (!g_fc_placed) { // starts where the view was, looking the same way
        for (int i = 0; i < 3; i++) g_fc_pos[i] = p[i];
        g_fc_yaw = cyaw, g_fc_pitch = cpitch;
        g_fc_placed = true;
    } else if (keyDown(VK_LBUTTON) || keyDown(VK_RBUTTON)) {
        // Turned with the mouse: the client's camera turned by the same amount. Only
        // while a button is held: the client's own swings back (button released,
        // the camera following a moving character) are not the freecam's. A turn of
        // more than 0.6 rad (35 degrees) in one frame is no mouse move: skipped.
        float dy = wrapAngle(cyaw - g_fc_cyaw), dp = cpitch - g_fc_cpitch;
        if (fabsf(dy) < 0.6f && fabsf(dp) < 0.6f) {
            g_fc_yaw = wrapAngle(g_fc_yaw + dy);
            g_fc_pitch += dp;
        }
        if (g_fc_pitch > 1.5f) g_fc_pitch = 1.5f;
        if (g_fc_pitch < -1.5f) g_fc_pitch = -1.5f;
    }
    g_fc_cyaw = cyaw, g_fc_cpitch = cpitch;
    float f[3], r[3], u[3];
    viewAxes(g_fc_yaw, g_fc_pitch, f, r, u);
    for (int i = 0; i < 3; i++) g_fc_fwd[i] = f[i];
    int64_t now = timing::now();
    double dt = g_fc_last ? tUs(now - g_fc_last) / 1e6 : 0;
    if (dt > 0.1) dt = 0.1;
    g_fc_last = now;
    if (g_freecam_keys && g_hwnd && GetForegroundWindow() == g_hwnd) {
        float fw = (dirDown(FC_FWD) ? 1.0f : 0) - (dirDown(FC_BACK) ? 1.0f : 0);
        float s = (dirDown(FC_RIGHT) ? 1.0f : 0) - (dirDown(FC_LEFT) ? 1.0f : 0);
        float up = (dirDown(FC_UP) ? 1.0f : 0) - (keyDown(VK_CONTROL) ? 1.0f : 0);
        float speed = (float)((keyDown(VK_SHIFT) ? 60.0 : 15.0) * dt); // yards
        g_fc_pos[0] += (f[0] * fw + r[0] * s) * speed;
        g_fc_pos[1] += (f[1] * fw + r[1] * s) * speed;
        g_fc_pos[2] += (f[2] * fw + up) * speed;
    }
    for (int i = 0; i < 3; i++) p[i] = g_fc_pos[i];
    writeViewMatrix(cam, cyaw, cpitch);
    for (int i = 0; i < 3; i++) g_fc_written[i] = f[i];
}

void setFreecam(bool on) {
    if (on) subclassWindow();
    g_freecam = on;
    g_fc_placed = false;
    g_fc_last = 0;
}

// --- The recordings list (1.0: netrec_list.h, files read by a background thread) ---------

netrec_list::Cache g_list;
bool g_list_init;
netrec_list::Cache &recordingsList() {
    if (!g_list_init) g_list_init = true, g_list.init(g_rdir);
    return g_list;
}

// --- Lua ------------------------------------------------------------------------------------

void setNum(lua_State L, const char *k, double v) {
    lua::pushstring(L, k);
    lua::pushnumber(L, v);
    lua::settable(L, -3);
}
void setStr(lua_State L, const char *k, const char *v) {
    lua::pushstring(L, k);
    lua::pushstring(L, v ? v : "");
    lua::settable(L, -3);
}
void setBool(lua_State L, const char *k, bool v) {
    lua::pushstring(L, k);
    lua::pushboolean(L, v);
    lua::settable(L, -3);
}
void guidString(uint64_t g, char *out, size_t n) {
    snprintf(out, n, "0x%08X%08X", (uint32_t)(g >> 32), (uint32_t)g);
}

int returnResult(lua_State L, bool ok) {
    if (ok) lua::pushnumber(L, 1);
    else lua::pushnil(L);
    lua::pushstring(L, g_msg);
    return 2;
}

// Times shown to the user: seconds from the replay's start (watch: the first
// in-world frame; benchmark: the window).
uint64_t shownBase() { return g_plan.start_us; }

// DucielReplay_Status([t]) -> table: t filled when given (1.0: the addon's poll reuses one
// table, no garbage), else a new one. The fields: netrec_status.h.
int __fastcall luaStatus(lua_State L) {
    netrec_status::View v;
    memset(&v, 0, sizeof v);
    v.rec = k_rec_names[g_rec];
    v.recFile = g_rec == REC_ON ? baseName(g_rec_path) : "";
    v.recSecs = g_rec == REC_ON ? recUs() / 1e6 : 0;
    v.recMB = g_rec == REC_ON ? g_rec_bytes / 1048576.0 : 0;
    v.recInputs = g_rec_inputs;
    v.recSerial = g_rec_serial;
    v.recFailed = g_rec_failed;
    v.markOpen = g_mark_open;
    v.markName = g_mark_open ? g_mark_name : "";
    v.recEvery = g_cfg_rec != 0;
    v.live = g_live_on && g_live.have_entry;
    v.liveObjects = (double)g_live.objs.size();
    v.liveMs = timing::ms(g_live_ticks);
    v.play = k_state_names[g_state];
    v.replaying = g_replaying;
    v.watch = g_watch;
    v.msg = g_msg;
    v.playFile = g_replaying ? baseName(g_play_path) : "";
    double marks[FileInfo::MAX_MARKS];
    if (g_plan.ok) {
        uint64_t base = shownBase();
        uint64_t cur = g_state == PLAYING ? (g_seeking ? g_fed_us : clockUs(timing::now())) : g_fed_us;
        v.plan = true;
        v.t = cur > base ? (cur - base) / 1e6 : -(double)(base - cur) / 1e6;
        v.len = (g_plan.end_us - base) / 1e6;
        v.seekTo = g_seek_us > base ? (g_seek_us - base) / 1e6 : 0;
        for (uint32_t i = 0; i < g_info.mark_count && i < (uint32_t)FileInfo::MAX_MARKS; i++) {
            if (g_info.mark_us[i] < base || g_info.mark_us[i] > g_plan.end_us) continue;
            marks[v.n_marks++] = (g_info.mark_us[i] - base) / 1e6;
        }
        v.marks = marks;
    }
    v.paused = g_paused;
    v.speed = g_speed;
    v.seeking = g_seeking;
    v.loadingMap = g_wait_ack || g_state == FEEDING_ENTRY;
    v.rewinding = g_rewinding;
    v.leaving = g_leaving; // 0.9.68
    v.rewinds = g_rewinds;
    v.freecam = g_freecam;
    v.clockFollows = g_virt.on && g_virt.following;
    v.moveFlags = g_cur_move_flags;
    v.fed = g_fed;
    v.bench = g_cfg_play;
    v.benchRuns = g_cfg_runs;
    v.benchFight = g_bench_fight + 1;
    static char bench[MAX_PATH];
    static bool bench_known;
    if (!bench_known || g_bench_changed) { // not from disk on every poll
        bench_known = true, g_bench_changed = false;
        if (!benchRecording(bench, sizeof bench)) bench[0] = 0;
    }
    v.benchFile = bench[0] ? baseName(bench) : nullptr;
    v.benchSession = g_session != 0; // 0.9.68: all runs in one game session
    v.benchAB = g_vars.n >= 2 ? g_bench_line3 : nullptr;
    v.variant = g_variant[0] ? g_variant : nullptr;
    v.eventSeq = g_event_seq;
    v.listSeq = g_list_init ? g_list.seq() : 0; // 1.0: + 1 each time a recording was read for the list
    netrec_status::push(L, v);
    return 1;
}

const char *const k_input_names[] = {"",       "cast", "cancelcast", "cancelaura", "target",
                                     "attack", "stopattack", "item", "use", "pet"};

// DucielReplay_Events(sinceSeq) -> { {seq, t, kind, id, guid, bag, slot}, ... }, lastSeq
int __fastcall luaEvents(lua_State L) {
    uint32_t since = lua::isnumber(L, 1) ? (uint32_t)lua::tonumber(L, 1) : 0;
    if (g_event_seq > EVENTS && since < g_event_seq - EVENTS) since = g_event_seq - EVENTS;
    lua::newtable(L);
    int k = 0;
    uint64_t base = shownBase();
    for (uint32_t s = since + 1; s <= g_event_seq; s++) {
        const Event &e = g_events[(s - 1) % EVENTS];
        if (e.seq != s) continue;
        lua::pushnumber(L, ++k);
        lua::newtable(L);
        setNum(L, "seq", e.seq);
        setNum(L, "t", e.us > base ? (e.us - base) / 1e6 : 0);
        setStr(L, "kind", e.kind == EV_MARK ? (e.id == MARK_START ? "markstart" : "markstop")
                          : e.kind < sizeof k_input_names / sizeof k_input_names[0] ? k_input_names[e.kind] : "");
        setNum(L, "id", e.id);
        if (e.guid) {
            char g[24];
            guidString(e.guid, g, sizeof g);
            setStr(L, "guid", g);
        }
        if (e.kind == IN_ITEM) setNum(L, "bag", e.bag), setNum(L, "slot", e.slot);
        lua::settable(L, -3);
    }
    lua::pushnumber(L, g_event_seq);
    return 2;
}

// DucielReplay_List() -> { {file, size, secs, marks, inputs, entries, character, zone, recording,
// pending}, ... } newest first. 1.0: no file is read here (netrec_list.h): a recording not
// known yet is listed with pending = true (and playable = false) while a background thread
// reads it; Status().listSeq moves when one was read.
int __fastcall luaList(lua_State L) {
    ensureDirs();
    static std::vector<netrec_list::Item> items;
    const char *recording = g_rec == REC_ON ? baseName(g_rec_path) : "";
    int n = recordingsList().list(&items, recording[0] ? recording : nullptr);
    lua::newtable(L);
    int k = 0;
    for (int i = 0; i < n; i++) {
        const netrec_list::Item &it = items[i];
        bool live = strcmp(it.name, recording) == 0;
        bool pending = !live && it.state == netrec_list::PENDING;
        if (!live && !pending && (it.state != netrec_list::READY || !it.info.ok)) continue; // not a recording
        const FileInfo &fi = it.info;
        lua::pushnumber(L, ++k);
        lua::newtable(L);
        setStr(L, "file", it.name);
        setNum(L, "size", (double)it.size);
        setBool(L, "recording", live);
        if (pending) {
            setBool(L, "pending", true);
            setBool(L, "playable", false);
            setNum(L, "secs", 0);
            setNum(L, "marks", 0);
            setStr(L, "character", "");
            setStr(L, "zone", "");
        } else if (!live) {
            uint64_t from = fi.world_us != ~0ull ? fi.world_us : 0;
            setNum(L, "secs", fi.last_us > from ? (fi.last_us - from) / 1e6 : 0);
            setNum(L, "marks", fi.mark_count);
            // fights = { {t, len, name}, ... } (times from the first in-world frame)
            lua::pushstring(L, "fights");
            lua::newtable(L);
            int nf = 0;
            uint32_t marks = fi.mark_count < (uint32_t)FileInfo::MAX_MARKS ? fi.mark_count : FileInfo::MAX_MARKS;
            for (uint32_t k = 0; k < marks; k++) {
                if (fi.mark_id[k] != MARK_START) continue;
                uint64_t end = fi.last_us;
                for (uint32_t j = k + 1; j < marks; j++)
                    if (fi.mark_id[j] == MARK_STOP || fi.mark_id[j] == MARK_START) {
                        end = fi.mark_us[j];
                        break;
                    }
                lua::pushnumber(L, ++nf);
                lua::newtable(L);
                setNum(L, "t", fi.mark_us[k] > from ? (fi.mark_us[k] - from) / 1e6 : 0);
                setNum(L, "len", end > fi.mark_us[k] ? (end - fi.mark_us[k]) / 1e6 : 0);
                setStr(L, "name", fi.mark_name[k]);
                lua::settable(L, -3);
            }
            lua::settable(L, -3);
            setNum(L, "inputs", fi.inputs);
            setNum(L, "entries", fi.entries);
            setBool(L, "playable", fi.entry_us != ~0ull && fi.world_us != ~0ull);
            setStr(L, "character", fi.character);
            setStr(L, "zone", fi.zone);
        }
        lua::settable(L, -3);
    }
    return 1;
}

// DucielReplay_Record("start" | "stop" | "mark" | "every", [on]) -> ok, message
int __fastcall luaRecord(lua_State L) {
    const char *cmd = lua::isstring(L, 1) ? lua::tostring(L, 1) : "";
    if (strcmp(cmd, "note") == 0) { // (kind, text): the addon's character and zone
        if (lua::isnumber(L, 2) && lua::isstring(L, 3)) recordNote((uint8_t)lua::tonumber(L, 2), lua::tostring(L, 3));
        g_msg[0] = 0;
        return returnResult(L, g_rec == REC_ON);
    }
    if (strcmp(cmd, "every") == 0) {
        g_cfg_rec = lua::toboolean(L, 2) ? 1 : 0;
        bool ok = config_set_int("netrec", g_cfg_rec);
        snprintf(g_msg, sizeof g_msg, g_cfg_rec ? "every login will be recorded" : "logins are no longer recorded");
        return returnResult(L, ok);
    }
    if (g_replaying) {
        snprintf(g_msg, sizeof g_msg, "a replay is running: nothing is recorded");
        return returnResult(L, false);
    }
    if (strcmp(cmd, "start") == 0) {
        if (g_rec != REC_OFF) {
            snprintf(g_msg, sizeof g_msg, g_rec == REC_ON ? "already recording" : "already waiting for a loading screen");
            return returnResult(L, false);
        }
        if (startRecordingNow()) {
            snprintf(g_msg, sizeof g_msg, "recording from now: Replays\\%s", baseName(g_rec_path));
            return returnResult(L, true);
        }
        g_rec = REC_ARMED;
        LOG("netrec: waiting for a world entry to record");
        snprintf(g_msg, sizeof g_msg,
                 "recording starts at your next loading screen (instance, portal, hearthstone, or log out and in)");
        return returnResult(L, true);
    }
    if (strcmp(cmd, "stop") == 0) {
        bool was = g_rec == REC_ON;
        if (g_rec == REC_OFF) {
            snprintf(g_msg, sizeof g_msg, "not recording");
            return returnResult(L, false);
        }
        closeRecording("stopped in game");
        snprintf(g_msg, sizeof g_msg, was ? "recording saved: Replays\\%s" : "recording cancelled",
                 baseName(g_rec_path));
        return returnResult(L, true);
    }
    if (strcmp(cmd, "mark") == 0) {
        if (g_rec != REC_ON) {
            snprintf(g_msg, sizeof g_msg, "not recording yet");
            return returnResult(L, false);
        }
        const char *how = lua::isstring(L, 2) ? lua::tostring(L, 2) : "";
        int kind = strcmp(how, "start") == 0 ? 1 : strcmp(how, "stop") == 0 ? 2 : 0;
        const char *name = lua::isstring(L, 3) ? lua::tostring(L, 3) : nullptr;
        if (!addMark(kind, name)) {
            snprintf(g_msg, sizeof g_msg, "no fight to end");
            return returnResult(L, false);
        }
        if (g_mark_open) snprintf(g_msg, sizeof g_msg, "fight start%s%s", g_mark_name[0] ? ": " : "", g_mark_name);
        else snprintf(g_msg, sizeof g_msg, "fight end");
        return returnResult(L, true);
    }
    snprintf(g_msg, sizeof g_msg, "unknown command");
    return returnResult(L, false);
}

// DucielReplay_RealTime() -> seconds: the addon's clock (GetTime and OnUpdate's
// elapsed stop while a watch replay is paused).
int __fastcall luaRealTime(lua_State L) {
    lua::pushnumber(L, tUs(timing::now()) / 1e6);
    return 1;
}

// --- Lua date() and time() at the recording's time (0.9.65, netplay_clock) ------------------
// Addons' clocks (pfUI's panel clock, chat timestamps) read the Windows clock through
// date() / time(). While a replay runs these two globals are replaced: the time is the
// recording's start (its file name) plus the replay's position, so it stops with a
// pause and follows a seek. The Lua 5.0 behaviour otherwise (formats, "!", "*t", time{...}).
time_t replayEpoch() {
    if (!g_have_wall || !g_replaying) return time(nullptr);
    return g_rec_epoch + (time_t)(clockUs(timing::now()) / 1000000);
}

int __fastcall luaReplayDate(lua_State L) {
    const char *f = lua::gettop(L) >= 1 && lua::isstring(L, 1) ? lua::tostring(L, 1) : "%c";
    time_t t = lua::gettop(L) >= 2 && lua::type(L, 2) == lua::TNUMBER ? (time_t)lua::tonumber(L, 2) : replayEpoch();
    struct tm *tm;
    if (*f == '!') tm = gmtime(&t), f++;
    else tm = localtime(&t);
    if (!tm) {
        lua::pushnil(L);
    } else if (strcmp(f, "*t") == 0) {
        lua::newtable(L);
        lua::setField(L, "sec", tm->tm_sec);
        lua::setField(L, "min", tm->tm_min);
        lua::setField(L, "hour", tm->tm_hour);
        lua::setField(L, "day", tm->tm_mday);
        lua::setField(L, "month", tm->tm_mon + 1);
        lua::setField(L, "year", tm->tm_year + 1900);
        lua::setField(L, "wday", tm->tm_wday + 1);
        lua::setField(L, "yday", tm->tm_yday + 1);
        lua::pushstring(L, "isdst");
        lua::pushboolean(L, tm->tm_isdst > 0);
        lua::settable(L, -3);
    } else {
        char b[512];
        size_t n = strftime(b, sizeof b, f, tm);
        b[n < sizeof b ? n : sizeof b - 1] = 0;
        lua::pushstring(L, b);
    }
    return 1;
}

int fieldInt(lua_State L, const char *k, int def) {
    lua::pushstring(L, k);
    lua::gettable(L, 1);
    int v = lua::type(L, -1) == lua::TNUMBER ? (int)lua::tonumber(L, -1) : def;
    lua::pop(L, 1);
    return v;
}

int __fastcall luaReplayTime(lua_State L) {
    if (lua::type(L, 1) != lua::TTABLE) {
        lua::pushnumber(L, (double)replayEpoch());
        return 1;
    }
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    tm.tm_sec = fieldInt(L, "sec", 0);
    tm.tm_min = fieldInt(L, "min", 0);
    tm.tm_hour = fieldInt(L, "hour", 12);
    tm.tm_mday = fieldInt(L, "day", 1);
    tm.tm_mon = fieldInt(L, "month", 1) - 1;
    tm.tm_year = fieldInt(L, "year", 1970) - 1900;
    lua::pushstring(L, "isdst");
    lua::gettable(L, 1);
    tm.tm_isdst = lua::type(L, -1) == lua::TNIL ? -1 : lua::toboolean(L, -1) ? 1 : 0;
    lua::pop(L, 1);
    time_t t = mktime(&tm);
    if (t == (time_t)-1) lua::pushnil(L);
    else lua::pushnumber(L, (double)t);
    return 1;
}

void registerReplayClock() {
    if (!g_cfg_clock || !g_have_wall) return;
    lua::registerFunction("date", &luaReplayDate);
    lua::registerFunction("time", &luaReplayTime);
}

// DucielReplay_Delete(file) -> ok, message: a recording of the Replays folder to the
// Recycle Bin (not the one being recorded or played).
int __fastcall luaDelete(lua_State L) {
    const char *name = lua::isstring(L, 1) ? lua::tostring(L, 1) : "";
    size_t n = strlen(name);
    if (n < 5 || n > 100 || strpbrk(name, "\\/:") || strcmp(name + n - 4, ".bin") != 0 || name[0] == '.') {
        snprintf(g_msg, sizeof g_msg, "not a recording name");
        return returnResult(L, false);
    }
    if ((g_rec == REC_ON && strcmp(baseName(g_rec_path), name) == 0) ||
        (g_replaying && strcmp(baseName(g_play_path), name) == 0)) {
        snprintf(g_msg, sizeof g_msg, "%s is in use (being recorded or played)", name);
        return returnResult(L, false);
    }
    char from[MAX_PATH + 2];
    memset(from, 0, sizeof from); // the list ends with two zeros
    replayPath(name, from, MAX_PATH);
    SHFILEOPSTRUCTA op;
    memset(&op, 0, sizeof op);
    op.wFunc = FO_DELETE;
    op.pFrom = from;
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    int r = SHFileOperationA(&op);
    bool ok = r == 0 && !op.fAnyOperationsAborted && GetFileAttributesA(from) == INVALID_FILE_ATTRIBUTES;
    if (ok) {
        g_bench_changed = true; // bench.txt may name it: the newest is used then
        LOG("netrec: %s moved to the Recycle Bin", from);
        snprintf(g_msg, sizeof g_msg, "%s moved to the Recycle Bin", name);
    } else {
        snprintf(g_msg, sizeof g_msg, "could not delete %s (error %d)", name, r);
    }
    return returnResult(L, ok);
}

// DucielReplay_Play(file) -> ok, message (watch replay)
int __fastcall luaPlay(lua_State L) {
    return returnResult(L, startReplay(lua::isstring(L, 1) ? lua::tostring(L, 1) : nullptr, true));
}

// DucielReplay_Control("pause" | "resume" | "seek" s | "speed" x | "close") -> ok, message
int __fastcall luaControl(lua_State L) {
    const char *cmd = lua::isstring(L, 1) ? lua::tostring(L, 1) : "";
    int64_t now = timing::now();
    if (strcmp(cmd, "close") == 0) {
        if (!g_replaying) {
            snprintf(g_msg, sizeof g_msg, "no replay running");
            return returnResult(L, false);
        }
        endProcess("closed from DucielReplay");
    }
    if (strcmp(cmd, "leave") == 0) { // 0.9.68: the addon calls Logout() after it
        if (!g_replaying || !g_watch) {
            snprintf(g_msg, sizeof g_msg, g_replaying ? "a benchmark closes the game at its end" : "no replay running");
            return returnResult(L, false);
        }
        return returnResult(L, beginLeave());
    }
    if (!g_replaying || !g_watch || (g_state != PLAYING && g_state != DONE)) {
        snprintf(g_msg, sizeof g_msg, g_state == FEEDING_ENTRY ? "loading the map, wait a moment" : "no replay to control");
        return returnResult(L, false);
    }
    if (strcmp(cmd, "freecam") == 0) { // (on, keys: "F:Z,UP;B:S;L:Q;R:D;U:SPACE" from the bindings)
        if (lua::isstring(L, 3)) setFreecamKeys(lua::tostring(L, 3));
        else if (!g_fc_keys[FC_FWD][0]) setFreecamKeys("");
        setFreecam(lua::toboolean(L, 2));
        snprintf(g_msg, sizeof g_msg,
                 g_freecam ? "freecam on: your movement keys move the camera, Space up, Ctrl down, Shift faster; "
                             "the mouse turns it"
                           : "freecam off");
        return returnResult(L, true);
    }
    if (strcmp(cmd, "freecamkeys") == 0) { // the addon: false while something is typed
        g_freecam_keys = lua::toboolean(L, 2);
        g_msg[0] = 0;
        return returnResult(L, true);
    }
    if (strcmp(cmd, "seek") == 0 && lua::isnumber(L, 2)) {
        double s = lua::tonumber(L, 2);
        uint64_t target = shownBase() + (uint64_t)(s > 0 ? s * 1e6 : 0);
        if (target > g_plan.end_us) target = g_plan.end_us;
        uint64_t cur = g_state == DONE ? g_plan.end_us : g_seeking ? g_seek_us : clockUs(now);
        // A seek while a rewind is read starts the rewind again, to the new target.
        if (target >= cur && g_state == PLAYING && !g_build && target - cur < LONG_JUMP_US) {
            seekTo(now, target);
            snprintf(g_msg, sizeof g_msg, "going to %.0f s", (target - shownBase()) / 1e6);
            return returnResult(L, true);
        }
        if (g_wait_ack) {
            snprintf(g_msg, sizeof g_msg, "loading the map, wait a moment");
            return returnResult(L, false);
        }
        rewindTo(now, target);
        snprintf(g_msg, sizeof g_msg, "going to %.0f s (a loading screen, then the world as it was)",
                 (target - shownBase()) / 1e6);
        return returnResult(L, true);
    }
    if (g_state != PLAYING) {
        snprintf(g_msg, sizeof g_msg, "the replay has ended: go back with the time bar, or close the game");
        return returnResult(L, false);
    }
    if (strcmp(cmd, "pause") == 0 || strcmp(cmd, "resume") == 0) {
        bool pause = strcmp(cmd, "pause") == 0;
        if (pause != g_paused) {
            rebase(now, clockUs(now));
            g_paused = pause;
        }
        snprintf(g_msg, sizeof g_msg, pause ? "paused" : "playing");
        return returnResult(L, true);
    }
    if (strcmp(cmd, "speed") == 0 && lua::isnumber(L, 2)) {
        double x = lua::tonumber(L, 2);
        if (x < 0.25) x = 0.25;
        if (x > 8) x = 8;
        rebase(now, clockUs(now));
        g_speed = x;
        snprintf(g_msg, sizeof g_msg, "speed x%g", x);
        return returnResult(L, true);
    }
    snprintf(g_msg, sizeof g_msg, "unknown command");
    return returnResult(L, false);
}

// DucielReplay_Bench(file, runs) -> ok, message: runs > 0 benchmarks the file at the
// next runs logins (netplay=1); 0 turns it off.
int __fastcall luaBench(lua_State L) {
    int runs = lua::isnumber(L, 2) ? (int)lua::tonumber(L, 2) : 0;
    if (runs <= 0) {
        g_cfg_play = 0, g_cfg_runs = 0;
        bool ok = config_set_int("netplay", 0) && config_set_int("netplay_runs", 0);
        snprintf(g_msg, sizeof g_msg, "benchmark off");
        return returnResult(L, ok);
    }
    if (!lua::isstring(L, 1)) {
        snprintf(g_msg, sizeof g_msg, "no recording chosen");
        return returnResult(L, false);
    }
    const char *name = lua::tostring(L, 1);
    ensureDirs();
    char p[MAX_PATH], ab[256] = "", tag[96] = "";
    snprintf(p, sizeof p, "%sbench.txt", g_rdir);
    if (FILE *old = fopen(p, "r")) { // 0.9.68: the A/B line (third) stays; 1.0: the tag (fourth) too
        char line[MAX_PATH];
        for (int i = 0; i < 4 && fgets(line, sizeof line, old); i++) {
            if (i == 2) snprintf(ab, sizeof ab, "%s", line);
            else if (i == 3) snprintf(tag, sizeof tag, "%s", line);
        }
        fclose(old);
        ab[strcspn(ab, "\r\n")] = 0;
        tag[strcspn(tag, "\r\n")] = 0;
    }
    FILE *f = fopen(p, "w");
    if (!f) {
        snprintf(g_msg, sizeof g_msg, "cannot write %s", p);
        return returnResult(L, false);
    }
    int fight = lua::isnumber(L, 3) ? (int)lua::tonumber(L, 3) : 1; // 1 = the first marked fight
    if (fight < 1) fight = 1;
    fprintf(f, "%s\n%d\n", baseName(name), fight - 1);
    if (ab[0] || tag[0]) fprintf(f, "%s\n", ab);
    if (tag[0]) fprintf(f, "%s\n", tag);
    fclose(f);
    if (runs > 99) runs = 99;
    g_cfg_play = 1, g_cfg_runs = runs;
    g_bench_changed = true;
    bool ok = config_set_int("netplay", 1) && config_set_int("netplay_runs", runs);
    LOG("netplay: benchmark set: %s, fight %d, %d runs", baseName(name), fight, runs);
    // 0.9.68: now (fourth argument): the first run starts in this session. It is the warm-up
    // run, discarded anyway, so the live play before it does not matter; the game closes
    // after it (netplay_exit), or goes on with the next run (netplay_session).
    bool now = ok && lua::toboolean(L, 4);
    if (now && (g_state != IDLE || g_rec != REC_OFF || !wow::isInGame() || fstats::loadingScreen() || !g_client))
        now = false;
    if (now) {
        consumeRun(); // before startReplay: it picks this run's A/B variant from the runs left
        if (!startReplay(nullptr, false)) { // nothing changed in the world: the run is given back
            LOG("netplay: the first run could not start now (%s): it runs at the next login", g_msg);
            g_cfg_runs = runs;
            config_set_int("netplay", 1), config_set_int("netplay_runs", runs);
            now = false;
        }
    }
    if (now) {
        lua::pushnumber(L, 1);
        lua::pushstring(L, g_msg);
        lua::pushnumber(L, 1);
        return 3;
    }
    snprintf(g_msg, sizeof g_msg,
             g_session ? "benchmark of %s: %d run%s at the next login, all in that game session; results in "
                         "Replays\\Results"
                       : "benchmark of %s: %d run%s, one per login (the game closes after each); results in "
                         "Replays\\Results",
             baseName(name), runs, runs > 1 ? "s" : "");
    return returnResult(L, ok);
}

// Older names (/dperf netrec, /dperf netplay).
int __fastcall luaNetRec(lua_State L) {
    if (lua::isstring(L, 1) && strcmp(lua::tostring(L, 1), "mark") == 0 && g_rec == REC_ON) addMark(0);
    lua::pushnumber(L, g_rec == REC_ON ? 1 : 0);
    lua::pushstring(L, g_rec == REC_ON ? baseName(g_rec_path) : "");
    lua::pushnumber(L, g_rec_packets);
    lua::pushnumber(L, (double)g_rec_bytes);
    lua::pushnumber(L, g_mark_open ? 1 : 0);
    return 5;
}

int __fastcall luaNetPlay(lua_State L) {
    bool ok = startReplay(lua::isstring(L, 1) ? lua::tostring(L, 1) : nullptr, false);
    return returnResult(L, ok);
}

int __fastcall luaNetPlayStatus(lua_State L) {
    lua::pushstring(L, k_state_names[g_state]);
    lua::pushstring(L, g_msg);
    lua::pushnumber(L, g_fed);
    lua::pushnumber(L, g_dropped_live);
    lua::pushnumber(L, g_blocked);
    double p = 0;
    if (g_plan.ok && g_plan.end_us > g_plan.entry_us)
        p = (double)(g_fed_us - g_plan.entry_us) / (double)(g_plan.end_us - g_plan.entry_us);
    lua::pushnumber(L, p < 0 ? 0 : p > 1 ? 1 : p);
    return 6;
}

} // namespace

uint32_t __fastcall worldLoadDetour(uint32_t ecx, uint32_t edx) {
    g_world_load_depth++;
    if (g_replaying) step("the client loads the world (map %u)", rd<uint32_t>(0x88262c));
    uint32_t r = o_world_load(ecx, edx);
    g_world_load_depth--;
    if (g_replaying) step("world load done (%u replay frames waited)", g_nested_frames);
    return r;
}

// A stack overflow on the main thread (0.9.64, a world change in a watch replay):
// the code addresses repeated on the stack, to Logs\ducielperf_crash.txt, before the
// game's own crash report. Uses only the stack SetThreadStackGuarantee keeps.
char g_crash_path[MAX_PATH];
uintptr_t g_dll_lo, g_dll_hi;

LONG CALLBACK stackOverflowHandler(EXCEPTION_POINTERS *e) {
    if (!e || !e->ExceptionRecord || e->ExceptionRecord->ExceptionCode != EXCEPTION_STACK_OVERFLOW) return EXCEPTION_CONTINUE_SEARCH;
    static volatile LONG once;
    if (InterlockedExchange(&once, 1)) return EXCEPTION_CONTINUE_SEARCH;
    static uint32_t addr[256], count[256];
    uint32_t n = 0;
    const uint32_t *sp = (const uint32_t *)(uintptr_t)e->ContextRecord->Esp;
    for (uint32_t i = 0; i < 16384; i++) { // the newest 64 KB of the stack
        MEMORY_BASIC_INFORMATION mbi;
        if ((i & 1023) == 0 && (!VirtualQuery(sp + i, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT)) break;
        uint32_t v = sp[i];
        bool code = (v >= 0x401000 && v < 0x800000) || (v >= g_dll_lo && v < g_dll_hi);
        if (!code) continue;
        uint32_t k = 0;
        while (k < n && addr[k] != v) k++;
        if (k == n) {
            if (n == 256) continue;
            addr[n] = v, count[n] = 0, n++;
        }
        count[k]++;
    }
    HANDLE f = CreateFileA(g_crash_path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return EXCEPTION_CONTINUE_SEARCH;
    char line[96];
    DWORD w;
    int len = wsprintfA(line, "stack overflow at %08X; code addresses on the newest 64 KB of the stack (count):\r\n",
                        (unsigned)e->ContextRecord->Eip);
    WriteFile(f, line, len, &w, nullptr);
    for (int pass = 0; pass < 40; pass++) { // the 40 most repeated
        uint32_t best = 0, bi = 0;
        for (uint32_t k = 0; k < n; k++)
            if (count[k] > best) best = count[k], bi = k;
        if (!best) break;
        bool dll = addr[bi] >= g_dll_lo && addr[bi] < g_dll_hi;
        len = dll ? wsprintfA(line, "%6u  ducielperf.dll+%X\r\n", count[bi], (unsigned)(addr[bi] - g_dll_lo))
                  : wsprintfA(line, "%6u  WoW.exe %08X\r\n", count[bi], (unsigned)addr[bi]);
        WriteFile(f, line, len, &w, nullptr);
        count[bi] = 0;
    }
    CloseHandle(f);
    return EXCEPTION_CONTINUE_SEARCH;
}

bool install() {
    g_cfg_rec = config_int("netrec", 0);
    g_cfg_play = config_int("netplay", 0);
    g_cfg_runs = config_int("netplay_runs", 0);
    g_play_s = config_int("netplay_s", 180);
    g_skip_s = config_int("netplay_skip_s", 10);
    g_preroll_s = config_int("netplay_preroll_s", 5);
    g_wait_s = config_int("netplay_wait_s", 5);
    g_budget_ms = config_int("netplay_budget_ms", 30);
    g_exit = config_int("netplay_exit", 1);
    g_movetime = config_int("netplay_movetime", 1);
    g_anim = config_int("netplay_anim", 1);
    g_slow_n = config_int("netplay_slow_n", 12);
    g_spike_ms = config_int("netplay_spike_ms", 16);
    g_wd_ms = config_int("netplay_wd_ms", 45);
    g_cfg_modsample = config_int("netplay_modsample", 0);
    g_wd_sample_ms = config_int("netplay_wd_sample_ms", 2);
    g_park_cursor = config_int("netplay_cursor", 1);
    g_cfg_camera = config_int("netplay_camera", 1);   // 1.0.1
    g_cfg_fxflush = config_int("netplay_fxflush", 1); // 1.0.1
    g_autologin = config_int("netplay_autologin", 0);
    g_session = config_int("netplay_session", 0);
    g_cfg_names = config_int("netplay_names", 1);
    g_cfg_target = config_int("netplay_target", 1);
    g_cfg_clock = config_int("netplay_clock", 1);
    g_seek_budget_ms = config_int("netplay_seek_budget_ms", 100);
    g_live_on = config_int("replay_live", 1) != 0 && config_int("netplay", 0) != 1; // not in a benchmark session
    g_live.inflate = &inflateZlib;
    g_live_t0 = timing::now();
    DWORD n = GetModuleFileNameA(nullptr, g_dir, MAX_PATH);
    char *slash = n && n < MAX_PATH ? strrchr(g_dir, '\\') : nullptr;
    if (!slash) return false;
    slash[1] = 0;
    snprintf(g_rdir, sizeof g_rdir, "%sReplays\\", g_dir);
    InitializeCriticalSection(&g_cs);
    InitializeCriticalSection(&g_write_cs);
    bool ok = hook(ADDR_PROCESS, &processDetour, &o_process, "NetClient_ProcessMessage (netrec)");
    ok &= hook(ADDR_SEND, &sendDetour, &o_send, "NetClient_Send (netrec)");
    if (!ok) return false;
    // Watch replays only (they pass through otherwise): the paused clock, the freecam.
    if (!hook(ADDR_OS_TIME_REAL, &osTimeDetour, &o_ostime, "OsGetAsyncTimeMs (netplay clock)")) o_ostime = nullptr;
    installPingClock();
    if (!hook(ADDR_CAMERA_UPDATE, &cameraDetour, &o_camera, "Camera update (netplay freecam)")) o_camera = nullptr;
    if (!hook(ADDR_WORLD_LOAD, &worldLoadDetour, &o_world_load, "World load (netplay)")) o_world_load = nullptr;
    // 0.9.68: leaving a watch replay skips one SavedVariables save (checked prologue).
    static const uint8_t k_save_vars[] = {0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x1C, 0x03, 0x00, 0x00};
    if (memcmp((const void *)ADDR_SAVE_VARIABLES, k_save_vars, sizeof k_save_vars) != 0 ||
        !hook(ADDR_SAVE_VARIABLES, &saveVarsDetour, &o_save_vars, "Save SavedVariables (netplay leave)"))
        o_save_vars = nullptr;
    snprintf(g_crash_path, sizeof g_crash_path, "%sLogs\\ducielperf_crash.txt", g_dir);
    HMODULE self = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)&stackOverflowHandler, &self)) {
        MEMORY_BASIC_INFORMATION mbi;
        g_dll_lo = (uintptr_t)self;
        g_dll_hi = g_dll_lo + 0x400000;
        if (VirtualQuery(self, &mbi, sizeof mbi)) g_dll_lo = (uintptr_t)mbi.AllocationBase;
    }
    AddVectoredExceptionHandler(1, &stackOverflowHandler);
    fstats::g_packet_hooked = true; // framestats times packets through processDetour
    // 1.0: the own side of a trade window, recorded and replayed (code checked).
    g_trade_ok = tradeLayoutOk();
    if (!g_trade_ok)
        LOG("netrec: the client's trade window code is not the expected one: trades replay the other side only");
    // 1.0: while a replay runs (all of a benchmark game), the addons' CustomData / Imports files
    // and the combat log go to Replays\Sandbox\ (replay_sandbox, replaysandbox.cpp).
    replaysandbox::install(nullptr, g_cfg_play == 1);
    g_installed = true;
    if (g_cfg_play == 1) {
        if (g_cfg_rec) LOG("netrec: netplay is set, so nothing is recorded in this session");
        g_state = WAITING;
    } else if (g_cfg_rec) {
        g_rec = REC_ARMED; // the file starts with the login's world entry
    }
    LOG("netrec: installed (netrec=%d netplay=%d netplay_runs=%d)", g_cfg_rec, g_cfg_play, g_cfg_runs);
    return true;
}

void registerLua() {
    if (!g_installed) return;
    if (g_replaying) registerReplayClock(); // a /reload during a replay
    lua::registerFunction("DucielReplay_Status", &luaStatus);
    lua::registerFunction("DucielReplay_Events", &luaEvents);
    lua::registerFunction("DucielReplay_List", &luaList);
    lua::registerFunction("DucielReplay_Record", &luaRecord);
    lua::registerFunction("DucielReplay_Play", &luaPlay);
    lua::registerFunction("DucielReplay_Control", &luaControl);
    lua::registerFunction("DucielReplay_Bench", &luaBench);
    lua::registerFunction("DucielReplay_RealTime", &luaRealTime);
    lua::registerFunction("DucielReplay_Delete", &luaDelete);
    lua::registerFunction("DucielPerf_NetRec", &luaNetRec);
    lua::registerFunction("DucielPerf_NetPlay", &luaNetPlay);
    lua::registerFunction("DucielPerf_NetPlayStatus", &luaNetPlayStatus);
}

// --- Benchmark auto-login (0.9.66, netplay_autologin=1) ----------------------------------------
// With a benchmark queued (netplay=1), the login and character screens are passed the way Enter
// passes them: AccountLogin_Login() (the account and password the login screen already holds:
// the saved account name, the AutoLogin glue add-on; nothing is typed here) and then
// CharacterSelect_EnterWorld() (the selected character). Looked at once a second; a screen is
// acted on at its second look (shown for a second, no dialog over it), login at most twice and
// enter world at most three times per process. tools/bench-loop.ps1 relaunches the game.
namespace {
bool g_autologin_done;
int64_t g_autologin_next;

const char k_autologin_lua[] =
    "local s = DUCIEL_AUTOLOGIN\n"
    "if not s then s = {login = 0, enter = 0}; DUCIEL_AUTOLOGIN = s end\n"
    "local function shown(f) return f and f:IsVisible() end\n"
    "local screen = 'other'\n"
    "if shown(GlueDialog) then screen = 'dialog'\n"
    "elseif shown(AccountLogin) then screen = 'login'\n"
    "elseif shown(CharacterSelect) then screen = 'chars' end\n"
    "local prev = s.screen; s.screen = screen\n"
    "if screen ~= prev then return nil end\n"
    "if screen == 'login' and AccountLogin_Login then\n"
    "  if s.login >= 2 or AccountLoginAccountEdit:GetText() == '' then return nil end\n"
    "  s.login = s.login + 1; s.screen = nil\n"
    "  AccountLogin_Login()\n"
    "  return 'login (Enter on the login screen), try ' .. s.login\n"
    "elseif screen == 'chars' and CharacterSelect_EnterWorld then\n"
    "  if s.enter >= 3 or GetNumCharacters() == 0 then return nil end\n"
    "  s.enter = s.enter + 1; s.screen = nil\n"
    "  CharacterSelect_EnterWorld()\n"
    "  return 'enter world (Enter on the character screen), try ' .. s.enter\n"
    "end\n"
    "return nil\n";

// 1.0: a world entry ends the job only once the benchmark has started. Logged out to the
// character screen before it started (a kick, a server hiccup: seen in a campaign test,
// 2 Dec), the character enters the world again, at most 3 world entries per process
// (the glue screens' own counters start again after each world entry).
int g_autologin_worlds;
bool g_autologin_in_world;

void autoLogin() {
    if (wow::isInGame()) {
        if (!g_autologin_in_world) g_autologin_in_world = true, g_autologin_worlds++;
        if (g_state != IDLE && g_state != WAITING) g_autologin_done = true; // the benchmark started
        return;
    }
    if (g_autologin_in_world) {
        g_autologin_in_world = false;
        if (g_autologin_worlds >= 3) {
            LOG("netplay: autologin: back at the glue screens after %d world entries; giving up in this process",
                g_autologin_worlds);
            g_autologin_done = true;
            return;
        }
        LOG("netplay: autologin: left the world before the benchmark started (world entry %d); entering again",
            g_autologin_worlds);
    }
    int64_t now = timing::now();
    if (now < g_autologin_next) return;
    g_autologin_next = now + tFromUs(1000000);
    lua_State L = lua::getContext();
    if (!L) return;
    int top = lua::gettop(L);
    auto load = fn<int(__fastcall *)(void *, const char *, uint32_t, const char *)>(0x6F5690); // luaL_loadbuffer
    if (load(L, k_autologin_lua, sizeof k_autologin_lua - 1, "=DucielPerf autologin") != 0 ||
        lua::pcall(L, 0, 1, 0) != 0) {
        LOG("netplay: autologin: Lua error: %s", lua::isstring(L, -1) ? lua::tostring(L, -1) : "?");
        g_autologin_done = true;
    } else if (lua::isstring(L, -1)) {
        LOG("netplay: autologin: %s", lua::tostring(L, -1));
    }
    lua::settop(L, top);
}
} // namespace

void onSceneEnd() {
    if (!g_installed) return;
    if (g_autologin && !g_autologin_done && (g_cfg_play == 1 || perf::callProbePending())) autoLogin();
    static bool guarantee;
    if (!guarantee) {
        guarantee = true;
        ULONG size = 32768;
        SetThreadStackGuarantee(&size); // room for stackOverflowHandler's report
    }
    g_virt.calls = 0; // the busy-wait guard counts per frame
    if (g_rec == REC_ON) recordFrame();
    if (g_state == WAITING) {
        if (!wow::isInGame() || fstats::loadingScreen()) {
            g_world_frames = 0;
            return;
        }
        int64_t now = timing::now();
        if (g_world_frames++ == 0) g_wait_until = now + tFromUs((int64_t)g_wait_s * 1000000);
        if (now < g_wait_until) return;
        consumeRun(); // one run used, whatever happens next
        if (!startReplay(nullptr, false)) {
            LOG("netplay: benchmark not started: %s", g_msg); // bench-campaign.ps1 looks for this
            g_state = FAILED;
        }
        return;
    }
    if (g_state == FEEDING_ENTRY || g_state == PLAYING) {
        // Not from a frame drawn inside the client's world load or inside a message
        // the replay is feeding (a loading screen draws frames there): the replay
        // goes on in the main loop's next frame.
        if (g_in_replay_frame || g_world_load_depth) {
            g_nested_frames++;
            return;
        }
        g_in_replay_frame = true;
        replayFrame();
        g_in_replay_frame = false;
    }
}

bool installed() { return g_installed; }
bool replaying() { return g_replaying; }
void onWorldLeft() { worldLeftInReplay(); }

} // namespace netrec
