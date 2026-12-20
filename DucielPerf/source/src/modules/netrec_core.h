// World packet record and replay (netrec / netplay), pure logic: tested by
// tests/test_netrec.cpp. The hooks and the game side are in netrec.cpp; the
// design and what breaks in a replay are in docs/netreplay.md.
//
// File Replays\<date>.bin: a 16-byte header, then records. Every record
// starts with an 16-byte head (type, body size, time) and its body follows.
//
//   header   "DPNR" | u32 version | u32 QPC-free clock: 0 | u32 reserved
//   head     u8 type | u8[3] 0 | u32 body bytes | u64 microseconds since the header
//   PACKET   u32 tick (ProcessMessage's first argument) | u32 OsGetAsyncTimeMs at
//            receipt | message bytes (opcode u16 first, as the handler reads them)
//   FRAME    u32 map | f32 x, y, z, facing | u64 target GUID | u64 player GUID |
//            u8 flags (1 in world, 2 loading) | u8[3] 0
//   MARK     u32 id (1 = start, 2 = stop) | optional name (no terminator: a boss, from
//            /replay mark start <name>, BigWigs, or DucielReplay's automatic boss marks)
//   NOTE     u8 kind (1 character, 2 zone) | text (no terminator): written by the DucielReplay addon
//   INPUT    a message the recording client sent (u32 opcode first, at most 64 bytes),
//            only the opcodes of recordInput (casts, target, attack, items; never chat)
//   MOVER    (0.9.68) u64 GUID | f32 x, y, z, facing | u32 movement flags: a unit the
//            player controls (mind control, a possessed unit: the server never sends
//            the controlling client its movement), written just before that frame's
//            FRAME record, only while there is one. Older readers skip the type.
//   TRADE    (1.0) u64 trader GUID | u64 item GUID x 7 | u32 money (copper) | u32 accepted:
//            the recording player's own side of an open trade window, written in the
//            frame it changed (the server never sends it: see "Trades" below). Older
//            readers skip the type.
//
// Only the outermost messages are recorded (SMSG_COMPRESSED_MOVES and the like
// dispatch inner messages through the same function: those replay by
// themselves).
#pragma once

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <map>
#include <unordered_set>
#include <unordered_map>
#include <utility>
#include <string>
#include <vector>

namespace netrec {

constexpr uint32_t MAGIC = 0x524E5044; // "DPNR"
constexpr uint32_t VERSION = 1;
constexpr uint32_t HEADER_BYTES = 16;
constexpr uint32_t HEAD_BYTES = 16;

enum RecType : uint8_t { REC_PACKET = 1, REC_FRAME = 2, REC_MARK = 3, REC_NOTE = 4, REC_INPUT = 5, REC_MOVER = 6, REC_TRADE = 7 };
enum NoteKind : uint8_t { NOTE_CHARACTER = 1, NOTE_ZONE = 2 };
enum FrameFlags : uint8_t { FRAME_IN_WORLD = 1, FRAME_LOADING = 2 };
enum MarkId : uint32_t { MARK_START = 1, MARK_STOP = 2 };

// Server opcodes the replay looks at (vMaNGOS 1.12 list).
constexpr uint16_t SMSG_NEW_WORLD = 0x03E;
constexpr uint16_t SMSG_TRANSFER_PENDING = 0x03F;
constexpr uint16_t SMSG_LOGOUT_RESPONSE = 0x04C;
constexpr uint16_t SMSG_LOGOUT_COMPLETE = 0x04D;
constexpr uint16_t CMSG_LOGOUT_REQUEST = 0x04B;
constexpr uint16_t CMSG_LOGOUT_CANCEL = 0x04E;
constexpr uint16_t SMSG_LOGOUT_CANCEL_ACK = 0x04F;
constexpr uint16_t SMSG_PONG = 0x1DD;

constexpr uint16_t SMSG_DESTROY_OBJECT = 0x0AA;
constexpr uint16_t SMSG_ACCOUNT_DATA_TIMES = 0x209;
constexpr uint16_t SMSG_UPDATE_ACCOUNT_DATA = 0x20C;
constexpr uint16_t SMSG_LOGIN_VERIFY_WORLD = 0x236;
constexpr uint16_t CMSG_PING = 0x1DC;
constexpr uint16_t MSG_MOVE_WORLDPORT_ACK = 0x0DC; // the client, once a SMSG_NEW_WORLD map is loaded
constexpr uint16_t SMSG_CLIENT_CONTROL_UPDATE = 0x159; // packed GUID, u8 allow (handler 0x603EA0)
constexpr uint16_t SMSG_LOOT_RESPONSE = 0x160;         // u64 GUID, u8 loot type, ... (handler 0x5EB900)

// 0.9.68, leaving a watch replay for the character screen: while the client logs out,
// these (and only these) go between it and the server.
inline bool leaveSend(uint32_t op) {
    return op == CMSG_LOGOUT_REQUEST || op == CMSG_LOGOUT_CANCEL || op == CMSG_PING;
}
inline bool leaveReceive(uint16_t op) {
    return op == SMSG_LOGOUT_RESPONSE || op == SMSG_LOGOUT_COMPLETE || op == SMSG_LOGOUT_CANCEL_ACK || op == SMSG_PONG;
}

// 0.9.68: the SavedVariables save 0x51F650 also marks every addon unloaded (byte +0x18
// of each entry, cleared at 0x51FA03 after its file is written); the next world entry
// loads only the addons whose flag is clear. Skipping the save must still clear the
// flags, or that session loads no addon and its logout writes "X = nil" to every file.
// The walk is the client's own: first entry at [0xBE1B6C], next at [[0xBE1B64] + entry
// + 4], ending at 0 or an odd value. read32(addr) / clearByte(addr) access the client.
template <class Read32, class ClearByte>
int clearAddonLoadedFlags(uint32_t first_ptr, uint32_t link_ptr, Read32 read32, ClearByte clearByte) {
    int n = 0;
    uint32_t e = read32(first_ptr);
    for (int guard = 0; e && !(e & 1) && guard < 65536; guard++) {
        clearByte(e + 0x18);
        n++;
        e = read32(read32(link_ptr) + e + 4);
    }
    return n;
}

inline void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
inline void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
inline uint32_t get32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}
inline uint64_t get64(const uint8_t *p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
}
inline uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

inline void writeHeader(uint8_t *out) {
    put32(out, MAGIC);
    put32(out + 4, VERSION);
    put32(out + 8, 0);
    put32(out + 12, 0);
}

inline void writeHead(uint8_t *out, uint8_t type, uint32_t body, uint64_t us) {
    out[0] = type, out[1] = out[2] = out[3] = 0;
    put32(out + 4, body);
    put64(out + 8, us);
}

struct FrameRec {
    uint32_t map;
    float x, y, z, facing;
    uint64_t target, player;
    uint8_t flags;
    uint32_t move_flags; // the player's movement flags (walk, jump...): its animation; 0 in old recordings
};
constexpr uint32_t FRAME_BODY = 4 + 16 + 8 + 8 + 4; // the smallest frame body read
constexpr uint32_t FRAME_BODY_V2 = FRAME_BODY + 4; // written since 0.9.64: + movement flags

inline void writeFrameBody(uint8_t *out, const FrameRec &f) {
    put32(out, f.map);
    memcpy(out + 4, &f.x, 4);
    memcpy(out + 8, &f.y, 4);
    memcpy(out + 12, &f.z, 4);
    memcpy(out + 16, &f.facing, 4);
    put64(out + 20, f.target);
    put64(out + 28, f.player);
    out[36] = f.flags, out[37] = out[38] = out[39] = 0;
    put32(out + 40, f.move_flags);
}
inline FrameRec readFrameBody(const uint8_t *p, uint32_t size = FRAME_BODY) {
    FrameRec f;
    f.map = get32(p);
    memcpy(&f.x, p + 4, 4);
    memcpy(&f.y, p + 8, 4);
    memcpy(&f.z, p + 12, 4);
    memcpy(&f.facing, p + 16, 4);
    f.target = get64(p + 20);
    f.player = get64(p + 28);
    f.flags = p[36];
    f.move_flags = size >= FRAME_BODY_V2 ? get32(p + 40) : 0;
    return f;
}

// MOVER: the unit the player controls, as FRAME holds the player.
struct MoverRec {
    uint64_t guid; // 0: none this frame
    float x, y, z, facing;
    uint32_t move_flags;
};
constexpr uint32_t MOVER_BODY = 8 + 16 + 4;

inline void writeMoverBody(uint8_t *out, const MoverRec &m) {
    put64(out, m.guid);
    memcpy(out + 8, &m.x, 4);
    memcpy(out + 12, &m.y, 4);
    memcpy(out + 16, &m.z, 4);
    memcpy(out + 20, &m.facing, 4);
    put32(out + 24, m.move_flags);
}
inline MoverRec readMoverBody(const uint8_t *p) {
    MoverRec m;
    m.guid = get64(p);
    memcpy(&m.x, p + 8, 4);
    memcpy(&m.y, p + 12, 4);
    memcpy(&m.z, p + 16, 4);
    memcpy(&m.facing, p + 20, 4);
    m.move_flags = get32(p + 24);
    return m;
}

// --- Trades: the recording player's own side (1.0) ------------------------------------------
//
// The trade window has two sides. The other player's (items, money, "accepted") comes
// from the server: SMSG_TRADE_STATUS_EXTENDED with its first byte 1 (handler 0x5D4990)
// and SMSG_TRADE_STATUS 4 (TRADE_ACCEPT). The client's own side never does: the client
// fills it itself when the player acts, and only tells the server (CMSG_SET_TRADE_ITEM,
// CMSG_SET_TRADE_GOLD, CMSG_ACCEPT_TRADE). The handler would take an own side from the
// server (first byte 0), but the server never sends one: no recording has one. Its
// state, in the client:
//   0xB71728 u64     the trader while the window is open (0: closed); set by
//                    SMSG_TRADE_STATUS 2 (OPEN_WINDOW), which also empties the rest
//   0xB716D0 u64 x 7 the item in each own slot (0x4BFA70 sets one, then
//                    TRADE_PLAYER_ITEM_CHANGED; GetTradePlayerItemInfo reads it)
//   0xC4BE70 u32     own money (0x5D4500 with CMSG_SET_TRADE_GOLD; GetPlayerTradeMoney)
//   0xB71730 u32     own "accepted" (0x4BF230 with CMSG_ACCEPT_TRADE / UNACCEPT_TRADE,
//                    then TRADE_ACCEPT_UPDATE)
// A recording has none of it, so a replay showed an empty own side that was never
// accepted. Each frame of a recording now writes a TRADE record when that side of an
// open window changed; the replay writes it back into the client at that point.
constexpr int TRADE_SLOTS = 7; // 6 traded slots + "will not be traded"
struct TradeRec {
    uint64_t trader;              // 0: no trade window open
    uint64_t items[TRADE_SLOTS];  // the item in each own slot (0: empty)
    uint32_t money;               // copper
    uint32_t accepted;
};
constexpr uint32_t TRADE_BODY = 8 + 8 * TRADE_SLOTS + 4 + 4;

inline void writeTradeBody(uint8_t *out, const TradeRec &t) {
    put64(out, t.trader);
    for (int i = 0; i < TRADE_SLOTS; i++) put64(out + 8 + 8 * i, t.items[i]);
    put32(out + 8 + 8 * TRADE_SLOTS, t.money);
    put32(out + 12 + 8 * TRADE_SLOTS, t.accepted);
}
inline TradeRec readTradeBody(const uint8_t *p) {
    TradeRec t;
    t.trader = get64(p);
    for (int i = 0; i < TRADE_SLOTS; i++) t.items[i] = get64(p + 8 + 8 * i);
    t.money = get32(p + 8 + 8 * TRADE_SLOTS);
    t.accepted = get32(p + 12 + 8 * TRADE_SLOTS);
    return t;
}

// The own side alone (items, money, accepted), the trader aside.
inline bool sameOwnSide(const TradeRec &a, const TradeRec &b) {
    for (int i = 0; i < TRADE_SLOTS; i++)
        if (a.items[i] != b.items[i]) return false;
    return a.money == b.money && a.accepted == b.accepted;
}

// Recording: fed the client's trade state each frame; true when it is to be written.
// A window opens empty (OPEN_WINDOW empties the own side, in the replay too), so only
// what differs from that is written; nothing while no window is open.
struct TradeRecorder {
    TradeRec last = {};
    bool update(const TradeRec &now) {
        if (!now.trader) {
            last = TradeRec{};
            return false;
        }
        if (now.trader != last.trader) { // a new window: the replay opens it empty too
            last = TradeRec{};
            last.trader = now.trader;
        }
        if (sameOwnSide(now, last)) return false;
        last = now;
        return true;
    }
};

// Replay: what a TRADE record changes in the client, whose own side is `cur`. Nothing
// unless the client has the recorded window open (a seek or a save state that starts
// inside a trade has no window: its SMSG_TRADE_STATUS were before).
struct TradeChanges {
    bool slot[TRADE_SLOTS];
    bool money, accepted;
    int count;
};
inline TradeChanges tradeChanges(const TradeRec &cur, const TradeRec &rec) {
    TradeChanges c;
    memset(&c, 0, sizeof c);
    if (!rec.trader || cur.trader != rec.trader) return c;
    for (int i = 0; i < TRADE_SLOTS; i++)
        if (cur.items[i] != rec.items[i]) c.slot[i] = true, c.count++;
    if (cur.money != rec.money) c.money = true, c.count++;
    if (cur.accepted != rec.accepted) c.accepted = true, c.count++;
    return c;
}

// --- Reading a recording -------------------------------------------------------------

struct Rec {
    uint8_t type;
    uint64_t us;
    const uint8_t *body;
    uint32_t size;
    // PACKET only
    uint32_t tick, osms;
    const uint8_t *msg;
    uint32_t msg_size;
    uint16_t op;
};

// Walks the records of a file image. A truncated last record (the game was
// closed while writing) ends the walk.
struct Reader {
    const uint8_t *data;
    size_t size, pos;

    bool open(const uint8_t *d, size_t n) {
        data = d, size = n, pos = HEADER_BYTES;
        return n >= HEADER_BYTES && get32(d) == MAGIC && get32(d + 4) == VERSION;
    }
    bool next(Rec &r) {
        if (pos + HEAD_BYTES > size) return false;
        const uint8_t *h = data + pos;
        uint32_t body = get32(h + 4);
        if (body > size - pos - HEAD_BYTES) return false;
        r.type = h[0];
        r.us = get64(h + 8);
        r.body = h + HEAD_BYTES;
        r.size = body;
        r.msg = nullptr, r.msg_size = 0, r.op = 0, r.tick = r.osms = 0;
        if (r.type == REC_PACKET) {
            if (body < 10) return false;
            r.tick = get32(r.body);
            r.osms = get32(r.body + 4);
            r.msg = r.body + 8;
            r.msg_size = body - 8;
            r.op = get16(r.msg);
        }
        pos += HEAD_BYTES + body;
        return true;
    }
};

// --- Choosing what to replay -------------------------------------------------------------
//
// A replay must start where the recording client entered a world (login or a
// loading screen): the server then sent every object in range, so the stream
// from there on is self-contained. The benchmark window is
//   - a time window (at_us .. until_us, from the first in-world frame after the first
//     world entry: DucielReplay's clock), when until_us is given (bench.txt "@start-end");
//   - else the first MARK start .. MARK stop pair, if the recording has one;
//   - else the first in-world frame after the entry + skip_us, for len_us.
// The entry used is the last one at or before the window start. Packets from
// the entry to (window start - preroll) are fed as fast as the frame budget
// allows (catch-up), the rest at their recorded times.

struct Plan {
    bool ok;
    const char *error;
    size_t entry_pos;   // file offset of the entry record (TRANSFER_PENDING, NEW_WORLD or LOGIN_VERIFY_WORLD)
    uint16_t entry_op;  // opcode at entry_pos
    uint64_t entry_us;
    uint64_t realtime_us; // from here on: recorded times (window start - preroll, not before entry)
    uint64_t start_us, end_us; // the measured window
    uint64_t next_entry_us;    // the next world entry after the window start (the replay stops there), or ~0
    uint64_t world_us;         // the first in-world frame after the first world entry (DucielReplay's 0:00), or ~0
};

// watch: the whole recording, to look at it (DucielReplay): from the first world entry
// and its first in-world frame to the end; marks and later world changes do not cut it.
// fight: which marked fight a benchmark measures (0 = the first start / stop pair).
// at_us / until_us (until_us > at_us): a window by time instead of marks, from world_us.
inline Plan makePlan(const uint8_t *d, size_t n, uint64_t skip_us, uint64_t len_us, uint64_t preroll_us,
                     bool watch = false, int fight = 0, uint64_t at_us = 0, uint64_t until_us = 0) {
    Plan p;
    memset(&p, 0, sizeof p);
    p.next_entry_us = p.world_us = ~0ull;
    const bool timed = !watch && until_us > at_us;
    Reader rd;
    if (!rd.open(d, n)) {
        p.error = "not a netrec file (or another version)";
        return p;
    }
    // Pass 1: marks. The fight-th start (0 = the first) and the stop after it; a
    // start while a window is open closes it there.
    uint64_t mark_start = 0, mark_stop = 0, last_us = 0;
    bool have_start = false, have_stop = false, open = false, seen_entry = false;
    int starts = 0;
    Rec r;
    while (rd.next(r)) {
        last_us = r.us;
        if (r.type == REC_PACKET && (r.op == SMSG_NEW_WORLD || r.op == SMSG_LOGIN_VERIFY_WORLD)) seen_entry = true;
        if (r.type == REC_FRAME && seen_entry && p.world_us == ~0ull && r.size >= FRAME_BODY &&
            (r.body[36] & FRAME_IN_WORLD) && !(r.body[36] & FRAME_LOADING))
            p.world_us = r.us; // as scanFile: the times DucielReplay shows start here
        if (r.type != REC_MARK || watch || timed || r.size < 4) continue;
        uint32_t id = get32(r.body);
        if (id == MARK_START) {
            if (have_start && !have_stop) mark_stop = r.us, have_stop = true; // the next fight began
            if (starts++ == fight) mark_start = r.us, have_start = true;
            open = true;
        } else if (id == MARK_STOP && open) {
            open = false;
            if (have_start && !have_stop) mark_stop = r.us, have_stop = true;
        }
    }
    if (!watch && !timed && fight > 0 && !have_start) {
        p.error = "the recording has fewer marked fights";
        return p;
    }
    if (timed) {
        if (p.world_us == ~0ull) {
            p.error = "no in-world frame after a world entry (a time window counts from there)";
            return p;
        }
        if (p.world_us + at_us >= last_us) {
            p.error = "the time window starts after the end of the recording";
            return p;
        }
        mark_start = p.world_us + at_us, mark_stop = p.world_us + until_us; // a window as between marks
        have_start = have_stop = true;
    }
    // Pass 2: entries and the window.
    rd.open(d, n);
    size_t entry_pos = 0, pending_pos = 0;
    uint64_t entry_us = 0, pending_us = 0;
    uint16_t entry_op = 0;
    bool have_entry = false, have_pending = false, window = false;
    uint64_t want_start = have_start ? mark_start : 0;
    while (true) {
        size_t pos = rd.pos;
        if (!rd.next(r)) break;
        if (r.type == REC_PACKET && r.op == SMSG_TRANSFER_PENDING) {
            pending_pos = pos, pending_us = r.us, have_pending = true;
            continue;
        }
        if (r.type == REC_PACKET && (r.op == SMSG_NEW_WORLD || r.op == SMSG_LOGIN_VERIFY_WORLD)) {
            if (window && watch) continue; // played through: the replay waits for the client's new map
            if (window && r.us > p.start_us) {
                p.next_entry_us = have_pending && pending_us > p.start_us ? pending_us : r.us;
                break;
            }
            bool use_pending = r.op == SMSG_NEW_WORLD && have_pending && r.us - pending_us < 60000000ull;
            entry_pos = use_pending ? pending_pos : pos;
            entry_op = use_pending ? SMSG_TRANSFER_PENDING : r.op;
            entry_us = use_pending ? pending_us : r.us;
            have_entry = true, have_pending = false;
            continue;
        }
        if (window || !have_entry) continue;
        if (have_start) {
            if (r.us >= want_start) {
                p.start_us = mark_start;
                p.end_us = have_stop ? mark_stop : last_us;
                window = true;
            }
        } else if (r.type == REC_FRAME && r.size >= FRAME_BODY && (r.body[36] & FRAME_IN_WORLD) &&
                   !(r.body[36] & FRAME_LOADING)) {
            p.start_us = r.us + skip_us;
            p.end_us = len_us ? p.start_us + len_us : last_us;
            window = true;
        }
        if (window) {
            p.entry_pos = entry_pos, p.entry_op = entry_op, p.entry_us = entry_us;
        }
    }
    if (!have_entry) {
        p.error = "no world entry (login or loading screen) in the recording";
        return p;
    }
    if (!window) {
        p.error = timed        ? "the time window starts before the first world entry"
                  : have_start ? "the start mark is before the first world entry"
                               : "no in-world frame after the entry";
        return p;
    }
    if (p.end_us > last_us) p.end_us = last_us;
    if (p.next_entry_us < p.end_us) p.end_us = p.next_entry_us;
    if (p.start_us >= p.end_us) {
        p.error = "the window is empty (recording too short for the skip, or a world change inside it)";
        return p;
    }
    p.realtime_us = p.start_us > p.entry_us + preroll_us ? p.start_us - preroll_us : p.entry_us;
    p.ok = true;
    return p;
}

// Messages from the recording that are not fed to the handlers: they would act
// on the replaying install's files or log the character out. World changes end
// the replay (see Plan::next_entry_us), so they never get here after the entry.
inline bool skipInReplay(uint16_t op) {
    switch (op) {
    case SMSG_ACCOUNT_DATA_TIMES:  // account data (macros, bindings) cache
    case SMSG_UPDATE_ACCOUNT_DATA:
    case SMSG_LOGOUT_RESPONSE:
    case SMSG_LOGOUT_COMPLETE:
        return true;
    default:
        return false;
    }
}

// --- What a recording holds (the DucielReplay list) -----------------------------------------

struct FileInfo {
    bool ok;
    uint64_t last_us;            // length
    uint64_t entry_us, world_us; // first world entry, first in-world frame after it (~0: none)
    uint32_t packets, inputs, entries;
    uint32_t mark_count;         // all marks; the first MAX_MARKS times are kept
    static constexpr int MAX_MARKS = 32;
    uint64_t mark_us[MAX_MARKS];
    uint32_t mark_id[MAX_MARKS];
    char mark_name[MAX_MARKS][32]; // a start mark's name (boss), "" if none
    char character[48], zone[64]; // the first character note; the zone the recording started in
};

inline void copyNote(char *out, size_t cap, const uint8_t *p, uint32_t n) {
    if (n >= cap) n = (uint32_t)cap - 1;
    memcpy(out, p, n);
    out[n] = 0;
}

// The zone a recording started in: its first zone note (the addon writes one at each zone
// change) that was not replaced within ZONE_SETTLE_US. In the first polls after a loading
// screen the client still gives the zone left (a raid recording: "Blackrock Mountain", then
// "Blackwing Lair" 0.1 s later).
constexpr uint64_t ZONE_SETTLE_US = 5000000;

inline FileInfo scanFile(const uint8_t *d, size_t n) {
    FileInfo fi;
    memset(&fi, 0, sizeof fi);
    fi.entry_us = fi.world_us = ~0ull;
    Reader rd;
    if (!rd.open(d, n)) return fi;
    fi.ok = true;
    uint64_t zone_us = 0; // when fi.zone was noted
    bool zone_settled = false;
    Rec r;
    while (rd.next(r)) {
        fi.last_us = r.us;
        switch (r.type) {
        case REC_PACKET:
            fi.packets++;
            if (r.op == SMSG_NEW_WORLD || r.op == SMSG_LOGIN_VERIFY_WORLD) {
                fi.entries++;
                if (fi.entry_us == ~0ull) fi.entry_us = r.us;
            }
            break;
        case REC_FRAME:
            if (fi.world_us == ~0ull && fi.entry_us != ~0ull && r.size >= FRAME_BODY &&
                (r.body[36] & FRAME_IN_WORLD) && !(r.body[36] & FRAME_LOADING))
                fi.world_us = r.us;
            break;
        case REC_MARK:
            if (r.size >= 4 && fi.mark_count < (uint32_t)FileInfo::MAX_MARKS) {
                fi.mark_us[fi.mark_count] = r.us;
                fi.mark_id[fi.mark_count] = get32(r.body);
                copyNote(fi.mark_name[fi.mark_count], sizeof fi.mark_name[0], r.body + 4, r.size - 4);
            }
            if (r.size >= 4) fi.mark_count++;
            break;
        case REC_NOTE:
            if (r.size >= 1 && r.body[0] == NOTE_CHARACTER && !fi.character[0])
                copyNote(fi.character, sizeof fi.character, r.body + 1, r.size - 1);
            if (r.size > 1 && r.body[0] == NOTE_ZONE && !zone_settled) { // an empty one says nothing
                if (fi.zone[0] && r.us - zone_us >= ZONE_SETTLE_US)
                    zone_settled = true;
                else
                    copyNote(fi.zone, sizeof fi.zone, r.body + 1, r.size - 1), zone_us = r.us;
            }
            break;
        case REC_INPUT:
            fi.inputs++;
            break;
        }
    }
    return fi;
}

// --- The recording player's inputs ----------------------------------------------------------
//
// Client messages kept in a recording (opcode, vMaNGOS 1.12 list). Only actions:
// never chat, mail, whispers, or anything typed.
constexpr uint16_t CMSG_USE_ITEM = 0x0AB;
constexpr uint16_t CMSG_GAMEOBJ_USE = 0x0B1;
constexpr uint16_t CMSG_CAST_SPELL = 0x12E;
constexpr uint16_t CMSG_CANCEL_CAST = 0x12F;
constexpr uint16_t CMSG_CANCEL_AURA = 0x136;
constexpr uint16_t CMSG_SET_SELECTION = 0x13D;
constexpr uint16_t CMSG_ATTACKSWING = 0x141;
constexpr uint16_t CMSG_ATTACKSTOP = 0x142;
constexpr uint16_t CMSG_PET_ACTION = 0x175;
constexpr uint32_t INPUT_MAX_BYTES = 64;

inline bool recordInput(uint32_t op) {
    switch (op) {
    case CMSG_USE_ITEM:
    case CMSG_GAMEOBJ_USE:
    case CMSG_CAST_SPELL:
    case CMSG_CANCEL_CAST:
    case CMSG_CANCEL_AURA:
    case CMSG_SET_SELECTION:
    case CMSG_ATTACKSWING:
    case CMSG_ATTACKSTOP:
    case CMSG_PET_ACTION:
        return true;
    default:
        return false;
    }
}

enum InputKind : uint8_t {
    IN_NONE, IN_CAST, IN_CANCEL_CAST, IN_CANCEL_AURA, IN_TARGET, IN_ATTACK, IN_STOP_ATTACK, IN_ITEM, IN_USE, IN_PET
};

struct Input {
    uint8_t kind;
    uint32_t id;       // spell (cast, cancel), pet action
    uint64_t guid;     // target, attack, object used, pet
    uint8_t bag, slot; // item
};

// An INPUT record body (u32 opcode, then the message) as an action.
inline Input parseInput(const uint8_t *p, uint32_t n) {
    Input in;
    memset(&in, 0, sizeof in);
    if (n < 4) return in;
    uint32_t op = get32(p);
    const uint8_t *b = p + 4;
    uint32_t m = n - 4;
    switch (op) {
    case CMSG_CAST_SPELL:
        if (m >= 4) in.kind = IN_CAST, in.id = get32(b);
        break;
    case CMSG_CANCEL_CAST:
        if (m >= 4) in.kind = IN_CANCEL_CAST, in.id = get32(b);
        break;
    case CMSG_CANCEL_AURA:
        if (m >= 4) in.kind = IN_CANCEL_AURA, in.id = get32(b);
        break;
    case CMSG_SET_SELECTION:
        if (m >= 8) in.kind = IN_TARGET, in.guid = get64(b);
        break;
    case CMSG_ATTACKSWING:
        if (m >= 8) in.kind = IN_ATTACK, in.guid = get64(b);
        break;
    case CMSG_ATTACKSTOP:
        in.kind = IN_STOP_ATTACK;
        break;
    case CMSG_USE_ITEM:
        if (m >= 2) in.kind = IN_ITEM, in.bag = b[0], in.slot = b[1];
        break;
    case CMSG_GAMEOBJ_USE:
        if (m >= 8) in.kind = IN_USE, in.guid = get64(b);
        break;
    case CMSG_PET_ACTION:
        if (m >= 12) in.kind = IN_PET, in.guid = get64(b), in.id = get32(b + 8);
        break;
    }
    return in;
}

// --- Movement times -------------------------------------------------------------------------
//
// MSG_MOVE_* from the server carry the mover's packed GUID, then its movement
// info: u32 flags, u32 time (the receiving client's clock, which is why a
// replay shifts it by the same amount as the receipt time).
inline bool isMoveMessage(uint16_t op) {
    return (op >= 0x0B5 && op <= 0x0C9 && op != 0x0C7 && op != 0x0C4 && op != 0x0C8) || // start/stop..fall land
           (op >= 0x0CA && op <= 0x0CB) ||                                              // swim
           (op >= 0x0DA && op <= 0x0DB) ||                                              // facing, pitch
           op == 0x0EE;                                                                 // heartbeat
}

// Length of a packed GUID at p (mask byte + one byte per set bit), 0 when it does not fit.
inline uint32_t packedGuidSize(const uint8_t *p, uint32_t avail) {
    if (avail < 1) return 0;
    uint32_t n = 1;
    for (int b = 0; b < 8; b++)
        if (p[0] & (1u << b)) n++;
    return n <= avail ? n : 0;
}

// A packed GUID at p: its length (0 when it does not fit), the GUID in *g.
inline uint32_t readPackedGuid(const uint8_t *p, uint32_t avail, uint64_t *g) {
    uint32_t n = packedGuidSize(p, avail);
    if (!n) return 0;
    uint64_t v = 0;
    uint32_t k = 1;
    for (int b = 0; b < 8; b++)
        if (p[0] & (1u << b)) v |= (uint64_t)p[k++] << (8 * b);
    *g = v;
    return n;
}

// SMSG_CLIENT_CONTROL_UPDATE (msg = opcode first): which unit, and whether the client
// now moves it (the handler 0x603EA0 reads a packed GUID and a byte).
inline bool controlUpdate(const uint8_t *msg, uint32_t size, uint64_t *g, bool *allow) {
    if (size < 3 || get16(msg) != SMSG_CLIENT_CONTROL_UPDATE) return false;
    uint32_t n = readPackedGuid(msg + 2, size - 2, g);
    if (!n || 2 + n >= size) return false;
    *allow = msg[2 + n] != 0;
    return true;
}

// The unit the player controls, from the control updates (0: none, the player moves
// itself). Mind control: the target gets allow 1 and the player allow 0; at its end
// the target allow 0 and the player allow 1. A world entry ends it.
struct ControlTracker {
    uint64_t mover = 0;
    void update(uint64_t g, bool allow, uint64_t player) {
        if (!g) return;
        if (g == player) {
            if (allow) mover = 0;
        } else if (allow) {
            mover = g;
        } else if (g == mover) {
            mover = 0;
        }
    }
};

// SMSG_LOOT_RESPONSE: the looted object's GUID (0 when too short).
inline uint64_t lootResponseGuid(const uint8_t *msg, uint32_t size) {
    return size >= 10 && get16(msg) == SMSG_LOOT_RESPONSE ? get64(msg + 2) : 0;
}

// Adds delta (ms) to the movement time of a MSG_MOVE_* message in place
// (msg = opcode first). False when the message is too short.
inline bool shiftMoveTime(uint8_t *msg, uint32_t size, uint32_t delta) {
    if (size < 2) return false;
    uint32_t g = packedGuidSize(msg + 2, size - 2);
    if (!g) return false;
    uint32_t at = 2 + g + 4; // after the flags
    if (at + 4 > size) return false;
    put32(msg + at, get32(msg + at) + delta);
    return true;
}

// --- Seeking ---------------------------------------------------------------------------------
//
// A watch replay seeking (forward, or forward again after a rewind) does not feed
// what only shows something and leaves no state behind, up to the last
// SEEK_KEEP_US before the target: combat log lines, chat, emotes, spell cast
// visuals, and the position refreshes of players already moving (heartbeats,
// facing; their start / stop messages, which set where they stand, are fed).
constexpr uint64_t SEEK_KEEP_US = 5000000;

inline bool skipWhenSeeking(uint16_t op) {
    switch (op) {
    case 0x096: // SMSG_MESSAGECHAT
    case 0x099: // SMSG_CHANNEL_NOTIFY
    case 0x103: // SMSG_EMOTE
    case 0x105: // SMSG_TEXT_EMOTE
    case 0x131: // SMSG_SPELL_START
    case 0x132: // SMSG_SPELL_GO
    case 0x14A: // SMSG_ATTACKERSTATEUPDATE
    case 0x150: // SMSG_SPELLHEALLOG
    case 0x151: // SMSG_SPELLENERGIZELOG
    case 0x24B: // SMSG_SPELLLOGMISS
    case 0x24C: // SMSG_SPELLLOGEXECUTE
    case 0x24E: // SMSG_PERIODICAURALOG
    case 0x250: // SMSG_SPELLNONMELEEDAMAGELOG
    case 0x0EE: // MSG_MOVE_HEARTBEAT
    case 0x0DA: // MSG_MOVE_SET_FACING
        return true;
    default:
        return false;
    }
}

// --- Following the recorded player -------------------------------------------------------

inline float lerpAngle(float a, float b, float t) {
    const float PI = 3.14159265f, TWO_PI = 6.28318531f;
    float d = b - a;
    while (d > PI) d -= TWO_PI;
    while (d < -PI) d += TWO_PI;
    float r = a + d * t;
    while (r < 0) r += TWO_PI;
    while (r >= TWO_PI) r -= TWO_PI;
    return r;
}

// Position at time us between two frame records (a.us <= us <= b.us). A jump
// of more than 30 yards (teleport, blink) is not interpolated.
inline FrameRec interpolate(const FrameRec &a, uint64_t aus, const FrameRec &b, uint64_t bus, uint64_t us) {
    if (bus <= aus || us <= aus) return a;
    if (us >= bus) return b;
    float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
    if (dx * dx + dy * dy + dz * dz > 900.0f || a.map != b.map) return a;
    float t = (float)(us - aus) / (float)(bus - aus);
    FrameRec r = a;
    r.x = a.x + dx * t, r.y = a.y + dy * t, r.z = a.z + dz * t;
    r.facing = lerpAngle(a.facing, b.facing, t);
    return r;
}

// The controlled unit between two frames: interpolated while it is the same unit, the
// earlier frame's otherwise (none, or another unit), like interpolate().
inline MoverRec interpolateMover(const MoverRec &a, uint64_t aus, const MoverRec &b, uint64_t bus, uint64_t us) {
    if (!a.guid || a.guid != b.guid || bus <= aus || us <= aus) return a;
    if (us >= bus) return b;
    float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
    if (dx * dx + dy * dy + dz * dz > 900.0f) return a;
    float t = (float)(us - aus) / (float)(bus - aus);
    MoverRec r = a;
    r.x = a.x + dx * t, r.y = a.y + dy * t, r.z = a.z + dz * t;
    r.facing = lerpAngle(a.facing, b.facing, t);
    return r;
}

// --- Freecam view ----------------------------------------------------------------------------

inline float dot3(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

inline float wrapAngle(float a) {
    const float PI = 3.14159265f;
    while (a > PI) a -= 2 * PI;
    while (a < -PI) a += 2 * PI;
    return a;
}

// The view axes for a yaw / pitch in WoW's axes (x north, y west, z up): forward,
// right, up.
inline void viewAxes(float yaw, float pitch, float *f, float *r, float *u) {
    float cy = cosf(yaw), sy = sinf(yaw), cp = cosf(pitch), sp = sinf(pitch);
    f[0] = cp * cy, f[1] = cp * sy, f[2] = sp;
    r[0] = sy, r[1] = -cy, r[2] = 0;
    u[0] = r[1] * f[2] - r[2] * f[1], u[1] = r[2] * f[0] - r[0] * f[2], u[2] = r[0] * f[1] - r[1] * f[0];
}

// Rewrites the camera's 3x3 matrix m for (yaw, pitch), in the layout the client's
// own matrix shows for its view (cyaw, cpitch): forward as the first row or the
// first column, then right and up in either order and with either sign. False (m
// untouched) when neither the first row nor the first column is the client's view
// (cos >= 0.8); dr / dc get those two cosines.
inline bool setViewMatrix(float *m, float cyaw, float cpitch, float yaw, float pitch, float *dr, float *dc) {
    float cf[3], cr[3], cu[3];
    viewAxes(cyaw, cpitch, cf, cr, cu);
    float row0[3] = {m[0], m[1], m[2]}, col0[3] = {m[0], m[3], m[6]};
    *dr = dot3(row0, cf), *dc = dot3(col0, cf);
    bool rows = *dr >= *dc;
    if ((rows ? *dr : *dc) < 0.8f) return false;
    float a1[3], a2[3];
    for (int i = 0; i < 3; i++) {
        a1[i] = rows ? m[3 + i] : m[1 + 3 * i];
        a2[i] = rows ? m[6 + i] : m[2 + 3 * i];
    }
    float f[3], r[3], u[3];
    viewAxes(yaw, pitch, f, r, u);
    bool a1_right = fabsf(dot3(a1, cr)) >= fabsf(dot3(a1, cu));
    float s1 = dot3(a1, a1_right ? cr : cu) >= 0 ? 1.0f : -1.0f;
    float s2 = dot3(a2, a1_right ? cu : cr) >= 0 ? 1.0f : -1.0f;
    for (int i = 0; i < 3; i++) {
        float o1 = s1 * (a1_right ? r[i] : u[i]), o2 = s2 * (a1_right ? u[i] : r[i]);
        if (rows) m[i] = f[i], m[3 + i] = o1, m[6 + i] = o2;
        else m[3 * i] = f[i], m[1 + 3 * i] = o1, m[2 + 3 * i] = o2;
    }
    return true;
}

// --- The camera between benchmark runs (1.0.1) ----------------------------------------------
//
// The client's camera (CGCamera, Camera.cpp: [[0xB4B2BC]+0x65B8], built with the world
// frame by 0x50C0E0, updated by 0x511BC0 -> 0x50E8D0 while it follows a unit) lives as
// long as the world frame: a benchmark run's world entry rebuilds the objects, not the
// camera. Its view is kept relative to the followed unit (0x50F710): yaw = the unit's
// facing + `yaw` + `yaw_ofs`, pitch = `pitch` + `pitch_ofs` (clamped), at `dist` yards,
// `height` above the unit. The replay writes the unit's position and facing from the
// recording every frame, so these fields are all that is left of the run before.
//
// Seven of them ease towards a target (0x50F200..0x50F6D5): a block of {u32 start ms,
// f32 duration ms, f32 target, f32 from} and a bit of +0x90 while it runs; once the
// value is at its target the client zeroes the times and clears the bit.
namespace camstate {
constexpr uint32_t POS = 0x08;    // f32 x, y, z (rebuilt every frame from the fields below)
constexpr uint32_t FLAGS = 0x90;  // easing bits 0x01000000..0x40000000
constexpr uint32_t VALUES = 0xEC; // N_VALUES f32 in a row
enum Value { DIST, YAW, PITCH, V_F8, HEIGHT, YAW_OFS, PITCH_OFS2, PITCH_OFS, V_10C, N_VALUES };
inline uint32_t valueOffset(int v) { return VALUES + 4u * (uint32_t)v; }
struct Ease {
    int value;
    uint32_t block, flag;
};
constexpr int N_EASES = 7;
constexpr Ease EASES[N_EASES] = {{DIST, 0x190, 0x04000000},   {YAW, 0x208, 0x01000000},
                                 {PITCH, 0x1D8, 0x02000000},  {HEIGHT, 0x1C0, 0x20000000},
                                 {PITCH_OFS2, 0x1F0, 0x08000000}, {PITCH_OFS, 0x1A8, 0x10000000},
                                 {V_10C, 0x220, 0x40000000}};
constexpr uint32_t EASE_FLAGS = 0x7F000000;
constexpr uint32_t SPAN = 0x230; // the bytes capture and restore touch (the object is 0x268)

struct State {
    float v[N_VALUES];
    float pos[3];
    uint32_t easing; // FLAGS & EASE_FLAGS
    bool ok;
};

inline float rdf(const uint8_t *cam, uint32_t off) {
    float f;
    memcpy(&f, cam + off, 4);
    return f;
}
inline void wrf(uint8_t *cam, uint32_t off, float f) { memcpy(cam + off, &f, 4); }
inline uint32_t rdu(const uint8_t *cam, uint32_t off) {
    uint32_t u;
    memcpy(&u, cam + off, 4);
    return u;
}
inline void wru(uint8_t *cam, uint32_t off, uint32_t u) { memcpy(cam + off, &u, 4); }

inline State capture(const uint8_t *cam) {
    State s;
    for (int i = 0; i < N_VALUES; i++) s.v[i] = rdf(cam, valueOffset(i));
    for (int i = 0; i < 3; i++) s.pos[i] = rdf(cam, POS + 4u * (uint32_t)i);
    s.easing = rdu(cam, FLAGS) & EASE_FLAGS;
    s.ok = true;
    for (int i = 0; i < N_VALUES; i++) s.ok = s.ok && s.v[i] == s.v[i] && fabsf(s.v[i]) < 1e6f; // no NaN, no junk
    return s;
}

// The camera put in state `s`: its values, every easing settled there (target = value,
// times zero, bit cleared), as the client leaves a finished one. The position follows
// at the next camera update. Other bits of +0x90 are kept.
inline void restore(uint8_t *cam, const State &s) {
    for (int i = 0; i < N_VALUES; i++) wrf(cam, valueOffset(i), s.v[i]);
    for (int i = 0; i < N_EASES; i++) {
        const Ease &e = EASES[i];
        wru(cam, e.block, 0);
        wrf(cam, e.block + 4, 0);
        wrf(cam, e.block + 8, s.v[e.value]);
        wrf(cam, e.block + 12, s.v[e.value]);
    }
    wru(cam, FLAGS, rdu(cam, FLAGS) & ~EASE_FLAGS);
}

// Largest difference of the view fields (yards and radians alike), and whether easing is on.
inline float maxDiff(const State &a, const State &b) {
    float d = 0;
    for (int i = 0; i < N_VALUES; i++) {
        float x = fabsf(a.v[i] - b.v[i]);
        if (i == YAW || i == YAW_OFS) x = fabsf(wrapAngle(a.v[i] - b.v[i]));
        if (x > d) d = x;
    }
    return d;
}

// One log line: "dist 12.50 yd, yaw +0.0 deg (+0.0), pitch -16.4 deg (+0.0 +0.0), height 0.00, f8 0.00,
// 10c 0.00, at (x, y, z), easing 0x00000000".
inline void format(const State &s, char *out, size_t n) {
    const float D = 57.2957795f;
    snprintf(out, n,
             "dist %.2f yd, yaw %+.1f deg (offset %+.1f), pitch %+.1f deg (offsets %+.1f %+.1f), height %.2f, "
             "f8 %.3f, 10c %.3f, at (%.1f, %.1f, %.1f), easing 0x%08X%s",
             s.v[DIST], s.v[YAW] * D, s.v[YAW_OFS] * D, s.v[PITCH] * D, s.v[PITCH_OFS] * D, s.v[PITCH_OFS2] * D,
             s.v[HEIGHT], s.v[V_F8], s.v[V_10C], s.pos[0], s.pos[1], s.pos[2], s.easing, s.ok ? "" : " (NOT VALID)");
}
} // namespace camstate

// --- Client effect lists between benchmark runs (1.0.1) -------------------------------------
//
// wuModelLists (0x48324E -> 0x61F680, 0x483253 -> 0x61E930) walks the client's effect
// lists every frame (Effect_C.cpp: refcounted at +0x84, intrusive links {+0x88 back,
// +0x8C next}; the spell visual lists 0xC4DE28 / 0xC4DE2C link at +0x80 / +0x84):
//   0xC4DEC8  timed effects: unlinked and released once their end time (+0x54) passed
//   0xC4DEE4  finished effects (0x6203E0 moves them here, flags 0x900, off their unit):
//             unlinked (0x6203A0) and released (0x6210E0) once their model has no live
//             particle left (CM2Model +0x3D8, set by the model's animation, 0x717D6F)
// A finished effect whose model is no longer animated (its unit and its world gone with
// the run's rebuild) keeps +0x3D8 set and stays in 0xC4DEE4 for good: the list grew by
// what each run left there. The world load (0x401BC0 -> 0x61E8F0) empties the spell
// visual lists; only the world teardown at logout (0x4036C0 -> 0x61F640) empties these.
namespace fxlists {
constexpr uint32_t TIMED = 0xC4DEC8, FINISHED = 0xC4DEE4, VISUALS_A = 0xC4DE28, VISUALS_B = 0xC4DE2C;
constexpr uint32_t EFFECT_NEXT = 0x8C, VISUAL_NEXT = 0x84;
constexpr uint32_t CAP = 1000000; // a cycle or junk ends the walk

// Elements from `first`, following the next pointer at `next_off`. rd(addr) -> u32;
// valid(addr) -> bool.
template <class Rd, class Valid> uint32_t count(uint32_t first, uint32_t next_off, Rd rd, Valid valid) {
    uint32_t n = 0;
    for (uint32_t e = first; e && valid(e) && n < CAP; e = rd(e + next_off)) n++;
    return n;
}

// Every element of the list whose head pointer is at `head` dropped, first to last
// (drop(e): the client's own unlink, which moves the head on, then its release). The
// head is read again after each drop (a release that frees more than its own element
// leaves no stale next pointer behind); a drop that does not move the head on ends it.
// Returns how many were dropped.
template <class Rd, class Valid, class Drop> uint32_t dropAll(uint32_t head, Rd rd, Valid valid, Drop drop) {
    uint32_t n = 0;
    for (uint32_t e = rd(head); e && valid(e) && n < CAP; n++) {
        drop(e);
        uint32_t next = rd(head);
        if (next == e) return n + 1; // not unlinked: stop rather than loop
        e = next;
    }
    return n;
}
} // namespace fxlists

// --- Frame times of the window --------------------------------------------------------------

// Frame times in 0.01 ms buckets up to 1 s, plus the exact sum: percentiles
// without keeping every frame.
struct FrameHist {
    static constexpr uint32_t BUCKETS = 100000; // 0.01 ms .. 1000 ms
    uint32_t *bucket; // BUCKETS + 1 entries (last: >= 1 s), zeroed by the owner
    uint32_t frames;
    double sum_ms, sum_sq, max_ms;

    void add(double ms) {
        uint32_t b = ms <= 0 ? 0 : (uint32_t)(ms * 100.0);
        bucket[b < BUCKETS ? b : BUCKETS]++;
        frames++;
        sum_ms += ms;
        sum_sq += ms * ms;
        if (ms > max_ms) max_ms = ms;
    }
    double avg() const { return frames ? sum_ms / frames : 0; }
    // Frame time at fraction q (0.5 = median) of the frames, in ms (bucket upper edge).
    double percentile(double q) const {
        if (!frames) return 0;
        uint64_t want = (uint64_t)(q * frames + 0.5);
        if (want < 1) want = 1;
        uint64_t seen = 0;
        for (uint32_t i = 0; i <= BUCKETS; i++) {
            seen += bucket[i];
            if (seen >= want) return i == BUCKETS ? max_ms : (i + 1) / 100.0;
        }
        return max_ms;
    }
};

// --- Save states: the world rebuilt from the packets (0.9.64) ---------------------------------
//
// A rewind cannot undo packets, and replaying everything from the world entry
// takes longer the longer the recording. WorldTracker follows the recorded
// stream (no client involved) and says, for any moment, what the world held: every
// object alive (its create block as sent, with its fields as they are now), each
// unit's last movement message, and the latest of a few client-state messages.
// snapshot() writes that as messages to feed after a world entry: creates, then
// the state messages, then the moves (fed with their recorded times, so a path in
// flight continues where it was and a finished one leaves the unit at its end).
//
// Formats (vMaNGOS 1.12, checked against recordings: every SMSG_UPDATE_OBJECT,
// SMSG_COMPRESSED_UPDATE_OBJECT, SMSG_MONSTER_MOVE and SMSG_COMPRESSED_MOVES of a
// city recording parsed to its last byte):
//   UPDATE_OBJECT  u32 blocks | u8 has transport | blocks
//   block          u8 type: 0 values (packed guid, values) | 1 movement (packed guid,
//                  movement) | 2, 3 create (packed guid, u8 type id, movement, values) |
//                  4 out of range, 5 near (u32 n, n packed guids)
//   movement       u8 flags: 0x20 living: movement info, 6 speeds, spline if move flag
//                  0x400000 | else 0x40: x y z o; then 0x08 u32, 0x10 u32, 0x04 packed
//                  guid, 0x02 u32
//   values         u8 n | n u32 masks | u32 per set bit
//   compressed     u32 size | zlib stream (moves: entries u8 size, u16 opcode, size-2 bytes)

constexpr uint16_t SMSG_UPDATE_OBJECT = 0x0A9;
constexpr uint16_t SMSG_COMPRESSED_UPDATE_OBJECT = 0x1F6;
constexpr uint16_t SMSG_MONSTER_MOVE = 0x0DD;
constexpr uint16_t SMSG_COMPRESSED_MOVES = 0x2FB;
// Client state kept for a save state (the latest of each; cooldowns: all of the
// last 10 minutes): aura durations (by slot), cooldowns, group, party member
// stats (by member), raid target icons, pet spells.
constexpr uint16_t SMSG_UPDATE_AURA_DURATION = 0x137;
constexpr uint16_t SMSG_SPELL_COOLDOWN = 0x134;
constexpr uint16_t SMSG_GROUP_LIST = 0x07D;
constexpr uint16_t SMSG_PARTY_MEMBER_STATS = 0x07E;
constexpr uint16_t SMSG_PARTY_MEMBER_STATS_FULL = 0x2F2;
constexpr uint16_t MSG_RAID_TARGET_UPDATE = 0x321;
constexpr uint16_t SMSG_PET_SPELLS = 0x179;
constexpr uint64_t COOLDOWN_KEEP_US = 600000000ull;
// The client takes updates of the size the server sends: the largest in a city
// recording had 44 blocks, 7 KB. One of 936 blocks (157 KB, a save state written
// as one message) crashed it in the update handler (0x4651xx -> CDataStore read
// 0x418F15). Save states are written, and replayed updates fed, within these.
constexpr uint32_t UPDATE_MAX_BLOCKS = 32;
constexpr size_t UPDATE_MAX_BYTES = 16384;

// zlib stream in -> exactly `out_size` bytes at out.
typedef bool (*InflateFn)(const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size);

struct Cursor {
    const uint8_t *p, *e;
    bool bad;
    Cursor(const uint8_t *b, size_t n) : p(b), e(b + n), bad(false) {}
    bool need(size_t n) {
        if (bad || (size_t)(e - p) < n) bad = true;
        return !bad;
    }
    uint8_t u8() { return need(1) ? *p++ : 0; }
    uint16_t u16() {
        if (!need(2)) return 0;
        uint16_t v = get16(p);
        p += 2;
        return v;
    }
    uint32_t u32() {
        if (!need(4)) return 0;
        uint32_t v = get32(p);
        p += 4;
        return v;
    }
    void skip(size_t n) {
        if (need(n)) p += n;
    }
    uint64_t pguid() {
        uint8_t m = u8();
        uint64_t g = 0;
        for (int i = 0; i < 8; i++)
            if (m & (1u << i)) g |= (uint64_t)u8() << (8 * i);
        return g;
    }
    size_t left() const { return bad ? 0 : (size_t)(e - p); }
};

inline void skipMovementBlock(Cursor &c) {
    uint8_t uf = c.u8();
    if (uf & 0x20) {
        uint32_t f = c.u32();
        c.skip(4 + 16);                  // time, x y z o
        if (f & 0x02000000) c.skip(8 + 16); // transport guid, x y z o
        if (f & 0x00200000) c.skip(4);  // swim pitch
        c.skip(4);                       // fall time
        if (f & 0x00002000) c.skip(16);  // jump
        if (f & 0x04000000) c.skip(4);   // spline elevation
        c.skip(24);                      // speeds
        if (f & 0x00400000) {            // spline
            uint32_t sf = c.u32();
            if (sf & 0x00040000) c.skip(4);
            else if (sf & 0x00020000) c.skip(8);
            else if (sf & 0x00010000) c.skip(12);
            c.skip(12); // time passed, duration, id
            uint32_t n = c.u32();
            if (n > 100000) {
                c.bad = true;
                return;
            }
            c.skip((size_t)n * 12 + 12); // nodes, final destination
        }
    } else if (uf & 0x40) {
        c.skip(16);
    }
    if (uf & 0x08) c.skip(4);
    if (uf & 0x10) c.skip(4);
    if (uf & 0x04) c.pguid();
    if (uf & 0x02) c.skip(4);
}

struct WorldMsg {
    uint64_t us;
    uint32_t tick, osms;
    std::vector<uint8_t> bytes; // opcode (u16) first
};

struct WorldObject {
    uint8_t create_type, type_id;
    std::vector<uint8_t> movement; // the create's movement block, as sent
    std::vector<uint32_t> vals;    // fields
    std::vector<uint32_t> mask;    // one bit per field set
    uint64_t created_us;
    uint8_t create_words;          // mask words of the server's create (players: always 41)
};

struct WorldTracker {
    InflateFn inflate = nullptr;
    // When set: every object a create block makes is added (save states and rewinds keep
    // those alive instead of destroying and creating them again: clearLiveObjects).
    std::unordered_set<uint64_t> *created = nullptr;
    std::unordered_map<uint64_t, WorldObject> objs;
    std::map<std::pair<uint64_t, uint16_t>, WorldMsg> moves;  // last of each movement message per unit
    std::map<std::vector<uint8_t>, WorldMsg> state;           // key: opcode + leading bytes
    std::vector<WorldMsg> cooldowns;
    bool have_entry = false;
    size_t entry_pos = 0; // the last world entry's record (file offset)
    uint64_t entry_us = 0;
    uint64_t last_us = 0;
    uint32_t last_tick = 0, last_osms = 0;
    uint32_t errors = 0, records = 0;
    std::vector<uint8_t> scratch;
    std::vector<uint8_t> state_key; // feed's key buffer for `state`

    void reset() {
        objs.clear();
        moves.clear();
        state.clear();
        cooldowns.clear();
    }

    void destroy(uint64_t g) {
        objs.erase(g);
        auto it = moves.lower_bound(std::make_pair(g, (uint16_t)0));
        while (it != moves.end() && it->first.first == g) it = moves.erase(it);
    }

    // Values block into o (nullptr: skipped).
    static bool readValues(Cursor &c, WorldObject *o) {
        uint8_t n = c.u8();
        if (c.bad || n > 64) return false;
        uint32_t masks[64];
        for (int i = 0; i < n; i++) masks[i] = c.u32();
        for (int w = 0; w < n; w++)
            for (int b = 0; b < 32; b++) {
                if (!(masks[w] & (1u << b))) continue;
                uint32_t v = c.u32();
                if (!o) continue;
                size_t idx = (size_t)w * 32 + b;
                if (o->vals.size() <= idx) o->vals.resize(idx + 1, 0), o->mask.resize(idx / 32 + 1, 0);
                o->vals[idx] = v;
                o->mask[idx / 32] |= 1u << (idx % 32);
            }
        return !c.bad;
    }

    bool updateObject(const uint8_t *p, size_t n, uint64_t us) {
        Cursor c(p, n);
        uint32_t blocks = c.u32();
        c.u8();
        for (uint32_t i = 0; i < blocks && !c.bad; i++) {
            uint8_t type = c.u8();
            switch (type) {
            case 0: {
                uint64_t g = c.pguid();
                auto it = objs.find(g);
                readValues(c, it == objs.end() ? nullptr : &it->second);
                break;
            }
            case 1:
                c.pguid();
                skipMovementBlock(c);
                break;
            case 2:
            case 3: {
                uint64_t g = c.pguid();
                uint8_t tid = c.u8();
                const uint8_t *m0 = c.p;
                skipMovementBlock(c);
                if (c.bad) break;
                destroy(g); // a create replaces what was there
                if (created) created->insert(g);
                WorldObject &o = objs[g];
                o.create_type = type, o.type_id = tid;
                o.movement.assign(m0, c.p);
                o.created_us = us;
                o.create_words = c.left() ? *c.p : 0;
                readValues(c, &o);
                break;
            }
            case 4:
            case 5: {
                uint32_t k = c.u32();
                if (k > 100000) c.bad = true;
                for (uint32_t j = 0; j < k && !c.bad; j++) {
                    uint64_t g = c.pguid();
                    if (type == 4) destroy(g);
                }
                break;
            }
            default:
                c.bad = true;
            }
        }
        return !c.bad && c.left() == 0;
    }

    void keepMove(uint64_t g, uint16_t op, const uint8_t *data, size_t n, const Rec &r) {
        WorldMsg &m = moves[std::make_pair(g, op)];
        m.us = r.us, m.tick = r.tick, m.osms = r.osms;
        m.bytes.resize(2 + n);
        m.bytes[0] = (uint8_t)op, m.bytes[1] = (uint8_t)(op >> 8);
        if (n) memcpy(&m.bytes[2], data, n);
    }

    const uint8_t *inflated(const uint8_t *p, size_t n, size_t *out_n) {
        if (!inflate || n < 4) return nullptr;
        uint32_t size = get32(p);
        if (size == 0 || size > (16u << 20)) return nullptr;
        scratch.resize(size);
        if (!inflate(p + 4, n - 4, scratch.data(), size)) return nullptr;
        *out_n = size;
        return scratch.data();
    }

    // One record of the recording (pos: its file offset).
    void feed(const Rec &r, size_t pos) {
        records++;
        if (r.type != REC_PACKET || r.msg_size < 2) return;
        last_us = r.us, last_tick = r.tick, last_osms = r.osms;
        uint16_t op = r.op;
        const uint8_t *p = r.msg + 2;
        size_t n = r.msg_size - 2;
        switch (op) {
        case SMSG_NEW_WORLD:
        case SMSG_LOGIN_VERIFY_WORLD:
            reset(); // the client drops its world at an entry
            have_entry = true, entry_pos = pos, entry_us = r.us;
            return;
        case SMSG_UPDATE_OBJECT:
            if (!updateObject(p, n, r.us)) errors++;
            return;
        case SMSG_COMPRESSED_UPDATE_OBJECT: {
            size_t un = 0;
            const uint8_t *u = inflated(p, n, &un);
            if (!u || !updateObject(u, un, r.us)) errors++;
            return;
        }
        case SMSG_DESTROY_OBJECT:
            if (n >= 8) destroy(get64(p));
            return;
        case SMSG_MONSTER_MOVE: {
            Cursor c(p, n);
            uint64_t g = c.pguid();
            if (!c.bad) keepMove(g, op, p, n, r);
            return;
        }
        case SMSG_COMPRESSED_MOVES: {
            size_t un = 0;
            const uint8_t *u = inflated(p, n, &un);
            if (!u) {
                errors++;
                return;
            }
            Cursor c(u, un);
            while (c.left() > 0) {
                uint8_t size = c.u8();
                uint16_t iop = c.u16();
                if (c.bad || size < 2 || !c.need(size - 2u)) {
                    errors++;
                    return;
                }
                const uint8_t *d = c.p;
                c.skip(size - 2u);
                Cursor g(d, size - 2u);
                uint64_t guid = g.pguid();
                if (!g.bad) keepMove(guid, iop, d, size - 2u, r);
            }
            return;
        }
        case SMSG_SPELL_COOLDOWN: {
            WorldMsg m{r.us, r.tick, r.osms, std::vector<uint8_t>(r.msg, r.msg + r.msg_size)};
            cooldowns.push_back(m);
            size_t keep = 0;
            while (keep < cooldowns.size() && cooldowns[keep].us + COOLDOWN_KEEP_US < r.us) keep++;
            if (keep) cooldowns.erase(cooldowns.begin(), cooldowns.begin() + keep);
            return;
        }
        case SMSG_UPDATE_AURA_DURATION:
        case SMSG_GROUP_LIST:
        case SMSG_PARTY_MEMBER_STATS:
        case SMSG_PARTY_MEMBER_STATS_FULL:
        case MSG_RAID_TARGET_UPDATE:
        case SMSG_PET_SPELLS: {
            // Key: the opcode and what the message is about (aura slot, member GUID...).
            size_t keylen = op == SMSG_UPDATE_AURA_DURATION ? 1 : op == SMSG_PARTY_MEMBER_STATS || op == SMSG_PARTY_MEMBER_STATS_FULL ? 9 : op == MSG_RAID_TARGET_UPDATE ? 1 : 0;
            if (keylen > n) keylen = n;
            // 1.0: the key is built in a reused buffer and copied only for a new entry (these
            // messages come many times a second in a raid; each one allocated a key).
            state_key.assign(r.msg, r.msg + 2 + keylen);
            auto it = state.find(state_key);
            if (it == state.end()) it = state.emplace(state_key, WorldMsg{}).first;
            WorldMsg &m = it->second;
            m.us = r.us, m.tick = r.tick, m.osms = r.osms;
            m.bytes.assign(r.msg, r.msg + r.msg_size);
            return;
        }
        default:
            if (isMoveMessage(op)) {
                Cursor c(p, n);
                uint64_t g = c.pguid();
                if (!c.bad) keepMove(g, op, p, n, r);
            }
            return;
        }
    }

    static void putPackedGuid(std::vector<uint8_t> &b, uint64_t g) {
        size_t at = b.size();
        b.push_back(0);
        for (int i = 0; i < 8; i++) {
            uint8_t v = (uint8_t)(g >> (8 * i));
            if (v) b[at] |= (uint8_t)(1u << i), b.push_back(v);
        }
    }
    static void put32v(std::vector<uint8_t> &b, uint32_t v) {
        for (int i = 0; i < 4; i++) b.push_back((uint8_t)(v >> (8 * i)));
    }

    // How many fields the client reads from a values block of this type (0x465A80): the
    // mask may say more, but a set bit past these is not read, and its value is then read
    // as the next block. A player other than the client's own gets 0x1E6 (its public
    // fields); its own (the create with UPDATEFLAG_SELF) 0x502.
    static size_t clientFields(uint8_t type_id, bool self) {
        switch (type_id) {
        case 1: return 0x30;  // item
        case 2: return 0x7A;  // container
        case 3: return 0xBC;  // unit
        case 4: return self ? 0x502 : 0x1E6;
        case 5: return 0x1A;  // game object
        case 6: return 0x10;  // dynamic object
        case 7: return 0x26;  // corpse
        default: return 6;    // object
        }
    }

    // A create block for o as the server writes it. Its mask has at least as many
    // words as the server's create had: the server pads a player's to 41 (PLAYER_END),
    // and the client reads a player create shorter than that wrongly (the bytes after
    // it are then read as other blocks: a stack overrun in its values reader, 0x4665C9).
    // Only fields the client reads are written. The server (Turtle) sends other players
    // three fields past 0x1E6 (0x2CA...) in values updates of one block: the client skips
    // them harmlessly at a message's end, but merged into a create in the middle of a
    // save state they shifted every block after it (the rewind crashes of 2026-11-27:
    // a create not made, 0x614E90, or object type 63, 0x613889).
    static void writeCreate(std::vector<uint8_t> &b, uint64_t guid, const WorldObject &o) {
        b.push_back(o.create_type);
        putPackedGuid(b, guid);
        b.push_back(o.type_id);
        b.insert(b.end(), o.movement.begin(), o.movement.end());
        bool self = !o.movement.empty() && (o.movement[0] & 0x01); // UPDATEFLAG_SELF
        size_t fields = clientFields(o.type_id, self);
        if (fields > o.vals.size()) fields = o.vals.size();
        size_t used = (fields + 31) / 32; // mask words with a field the client reads
        if (used > o.mask.size()) used = o.mask.size();
        size_t words = used > o.create_words ? used : o.create_words;
        b.push_back((uint8_t)words);
        for (size_t i = 0; i < words; i++) {
            uint32_t m = i < o.mask.size() ? o.mask[i] : 0;
            if (i * 32 + 32 > fields) m = i * 32 >= fields ? 0 : m & ((1u << (fields - i * 32)) - 1);
            put32v(b, m);
        }
        for (size_t i = 0; i < fields; i++)
            if (o.mask[i / 32] & (1u << (i % 32))) put32v(b, o.vals[i]);
    }

    // The world now, as messages to feed after a world entry: creates (several
    // SMSG_UPDATE_OBJECT of at most max_bytes), state messages, cooldowns, moves.
    std::vector<WorldMsg> snapshot(size_t max_bytes = UPDATE_MAX_BYTES, uint32_t max_blocks = UPDATE_MAX_BLOCKS) const {
        std::vector<WorldMsg> out;
        // Creates in creation order (the server's order: the player and its items first).
        std::vector<std::pair<uint64_t, uint64_t>> order; // (created, guid)
        order.reserve(objs.size());
        for (const auto &kv : objs) order.push_back(std::make_pair(kv.second.created_us, kv.first));
        std::sort(order.begin(), order.end());
        WorldMsg cur;
        uint32_t blocks = 0;
        auto start = [&]() {
            cur = WorldMsg{last_us, last_tick, last_osms, {}};
            cur.bytes = {(uint8_t)SMSG_UPDATE_OBJECT, (uint8_t)(SMSG_UPDATE_OBJECT >> 8), 0, 0, 0, 0, 0};
            blocks = 0;
        };
        auto finish = [&]() {
            if (!blocks) return;
            put32(&cur.bytes[2], blocks);
            out.push_back(cur);
        };
        start();
        for (const auto &e : order) {
            const WorldObject &o = objs.at(e.second);
            if (blocks && (blocks >= max_blocks || cur.bytes.size() + o.movement.size() + o.vals.size() * 4 + 300 > max_bytes))
                finish(), start();
            writeCreate(cur.bytes, e.second, o);
            blocks++;
        }
        finish();
        // Then the client state, the cooldowns and the moves, each in recorded order.
        std::vector<WorldMsg> later;
        for (const auto &kv : state) later.push_back(kv.second);
        for (const auto &m : cooldowns) later.push_back(m);
        std::stable_sort(later.begin(), later.end(), [](const WorldMsg &a, const WorldMsg &b) { return a.us < b.us; });
        out.insert(out.end(), later.begin(), later.end());
        std::vector<WorldMsg> mv;
        for (const auto &kv : moves) mv.push_back(kv.second);
        std::stable_sort(mv.begin(), mv.end(), [](const WorldMsg &a, const WorldMsg &b) { return a.us < b.us; });
        out.insert(out.end(), mv.begin(), mv.end());
        return out;
    }
};

// --- A save state read a slice at a time (1.2) -----------------------------------------------
//
// A watch replay's rewind reads the recording from its world entry up to the target
// (WorldTracker, compressed updates inflated): 160-300 ms for the raid recordings of
// 7-11 Dec 2026, all of it inside the click on the replay bar (DucielReplay_Control),
// so every rewind was a freeze. SnapshotBuild reads the same records in the same order,
// a few at a time (step), so the replay spreads the reading over frames.
// With a save state (snap): every record up to `at`, then the state is taken (msgs), then
// on up to `created_until` only to know what the seconds played fast after it create.
// Without (or when the recording has no world entry before `at`: ok false), only `created`
// from `from` up to `created_until` (what the world played from the entry creates again).
// `created` collects every object a create block makes from `from` on (clearLiveObjects
// keeps those alive).
struct SnapshotBuild {
    WorldTracker w;
    Reader r;
    Rec x;
    size_t pos = 0;
    uint64_t at = 0, created_until = 0;
    bool snap = false;   // a save state is wanted
    bool taking = false; // still before `at`
    bool done = false;
    bool ok = false;     // done: the save state is in msgs (snap), or created is complete (!snap)
    std::unordered_set<uint64_t> created;
    std::vector<WorldMsg> msgs; // the save state
    uint32_t osms = 0;          // the recording client's clock at the state's moment
    size_t entry_pos = 0;       // the world entry the state belongs to (fed first)
    size_t resume_pos = 0;      // the first record after `at`
    uint32_t objects = 0, moves = 0, state = 0, errors = 0, records = 0; // at the state, for the log
    uint32_t steps = 0;

    void start(const uint8_t *data, size_t size, size_t from, InflateFn inflate, bool want_snap, uint64_t at_us,
               uint64_t created_until_us) {
        w = WorldTracker();
        w.inflate = inflate;
        r.data = data, r.size = size, r.pos = from;
        memset(&x, 0, sizeof x);
        pos = from;
        snap = taking = want_snap;
        at = at_us, created_until = created_until_us;
        done = ok = false;
        created.clear();
        msgs.clear();
        osms = 0, entry_pos = resume_pos = 0;
        objects = moves = state = errors = records = steps = 0;
    }

    // Reads at most n records; true once done.
    bool step(uint32_t n) {
        if (done) return true;
        steps++;
        w.created = &created; // (here: the object may have been moved since start)
        for (; n; n--) {
            bool got = r.next(x);
            if (taking) {
                if (got && x.us <= at) {
                    w.feed(x, pos);
                    pos = r.pos;
                    continue;
                }
                taking = false; // x: the first record after `at`, if any
                if (!w.have_entry) return finish(false);
                msgs = w.snapshot();
                osms = w.last_osms, entry_pos = w.entry_pos, resume_pos = pos;
                objects = (uint32_t)w.objs.size(), moves = (uint32_t)w.moves.size();
                state = (uint32_t)(w.state.size() + w.cooldowns.size());
                errors = w.errors, records = w.records;
                ok = true;
            }
            if (!got || x.us > created_until) return finish(true);
            w.feed(x, pos);
            pos = r.pos;
        }
        return false;
    }

    bool finish(bool good) {
        done = true;
        ok = good;
        w = WorldTracker(); // the tracker's maps are not needed any more
        return true;
    }
};

// An SMSG_UPDATE_OBJECT (opcode first) larger than the client takes, as several
// within the limits (out: whole messages, opcode first). False when it does not
// need splitting or does not parse.
inline bool splitUpdate(const uint8_t *msg, size_t n, std::vector<std::vector<uint8_t>> &out,
                        size_t max_bytes = UPDATE_MAX_BYTES, uint32_t max_blocks = UPDATE_MAX_BLOCKS) {
    out.clear();
    if (n < 7 || get16(msg) != SMSG_UPDATE_OBJECT) return false;
    uint32_t blocks = get32(msg + 2);
    if (blocks <= max_blocks && n <= max_bytes) return false;
    uint8_t transport = msg[6];
    Cursor c(msg + 7, n - 7);
    std::vector<uint8_t> cur;
    uint32_t in_cur = 0;
    auto start = [&]() {
        cur.assign({(uint8_t)SMSG_UPDATE_OBJECT, (uint8_t)(SMSG_UPDATE_OBJECT >> 8), 0, 0, 0, 0, transport});
        in_cur = 0;
    };
    auto finish = [&]() {
        if (!in_cur) return;
        put32(&cur[2], in_cur);
        out.push_back(cur);
    };
    start();
    for (uint32_t i = 0; i < blocks; i++) {
        const uint8_t *b0 = c.p;
        uint8_t type = c.u8();
        switch (type) {
        case 0:
            c.pguid();
            WorldTracker::readValues(c, nullptr);
            break;
        case 1:
            c.pguid();
            skipMovementBlock(c);
            break;
        case 2:
        case 3:
            c.pguid();
            c.u8();
            skipMovementBlock(c);
            WorldTracker::readValues(c, nullptr);
            break;
        case 4:
        case 5: {
            uint32_t k = c.u32();
            if (k > 100000) c.bad = true;
            for (uint32_t j = 0; j < k && !c.bad; j++) c.pguid();
            break;
        }
        default:
            c.bad = true;
        }
        if (c.bad) {
            out.clear();
            return false;
        }
        size_t len = (size_t)(c.p - b0);
        if (in_cur && (in_cur >= max_blocks || cur.size() + len > max_bytes)) finish(), start();
        cur.insert(cur.end(), b0, c.p);
        in_cur++;
    }
    if (c.left() != 0) {
        out.clear();
        return false;
    }
    finish();
    return true;
}

// --- A recording that starts now (0.9.64) ------------------------------------------------------
//
// The DLL follows the world live (WorldTracker fed with every server message), so
// a recording can start anywhere, without a loading screen: its first records are
// a world entry at the player's map and position, then the world as it is
// (snapshot), then the recording goes on. Such a file replays like any other.
// The snapshot's messages keep their own receipt tick and get the starting
// moment's clock as their receipt clock (osms), so a replay feeding them "now"
// receives each one as long before as it was before the start: a path in flight
// goes on where it was.
inline std::vector<WorldMsg> recordingStart(const WorldTracker &w, uint32_t map, float x, float y, float z,
                                            float facing, uint32_t tick, uint32_t osms) {
    std::vector<WorldMsg> out;
    WorldMsg entry;
    entry.us = 0, entry.tick = tick, entry.osms = osms;
    entry.bytes.resize(2 + 20);
    entry.bytes[0] = (uint8_t)SMSG_NEW_WORLD, entry.bytes[1] = (uint8_t)(SMSG_NEW_WORLD >> 8);
    put32(&entry.bytes[2], map);
    memcpy(&entry.bytes[6], &x, 4);
    memcpy(&entry.bytes[10], &y, 4);
    memcpy(&entry.bytes[14], &z, 4);
    memcpy(&entry.bytes[18], &facing, 4);
    out.push_back(entry);
    std::vector<WorldMsg> s = w.snapshot();
    for (auto &m : s) {
        m.us = 0;
        m.osms = osms;
        out.push_back(std::move(m));
    }
    return out;
}

// --- Names and the game clock in a replay (0.9.65) ------------------------------------------
//
// Names: the client asks the server for a player's name the first time it meets the
// GUID (CMSG_NAME_QUERY) and keeps the answer for the rest of the process. A
// recording made after an earlier login of the same game has no answer for the
// players met before (a 40-man BWL recording: 1,312 names answered, none of the 36
// raid members), and during a replay the client's question is blocked: raid frames,
// unit names and chat stayed nameless. The replay answers from the recording (any
// SMSG_NAME_QUERY_RESPONSE in the file), else builds the answer from the group list
// (name) and the player's object (race, class, gender in UNIT_FIELD_BYTES_0).
constexpr uint16_t SMSG_NAME_QUERY_RESPONSE = 0x051;
constexpr uint16_t CMSG_NAME_QUERY = 0x050;
constexpr uint16_t SMSG_LOGIN_SETTIMESPEED = 0x042;

// SMSG_GROUP_LIST (opcode first): type, own flags, count, then per member name,
// guid, online, flags. False when it does not parse.
inline bool groupMembers(const uint8_t *msg, size_t n, std::vector<std::pair<uint64_t, std::string>> &out) {
    out.clear();
    if (n < 8 || get16(msg) != SMSG_GROUP_LIST) return false;
    uint32_t count = get32(msg + 4);
    size_t p = 8;
    for (uint32_t i = 0; i < count && i < 40; i++) {
        size_t e = p;
        while (e < n && msg[e]) e++;
        if (e + 1 + 8 + 2 > n) return false;
        std::string name((const char *)msg + p, e - p);
        uint64_t g = get64(msg + e + 1);
        out.push_back(std::make_pair(g, name));
        p = e + 1 + 8 + 2;
    }
    return true;
}

// SMSG_NAME_QUERY_RESPONSE (opcode first): guid, name, realm (empty), race, gender, class.
inline std::vector<uint8_t> nameResponse(uint64_t guid, const std::string &name, uint32_t race, uint32_t gender,
                                         uint32_t cls) {
    std::vector<uint8_t> b(2 + 8);
    b[0] = (uint8_t)SMSG_NAME_QUERY_RESPONSE, b[1] = (uint8_t)(SMSG_NAME_QUERY_RESPONSE >> 8);
    put64(b.data() + 2, guid);
    b.insert(b.end(), name.begin(), name.end());
    b.push_back(0);
    b.push_back(0); // realm
    uint8_t v[12];
    put32(v, race), put32(v + 4, gender), put32(v + 8, cls);
    b.insert(b.end(), v, v + 12);
    return b;
}
inline uint64_t nameResponseGuid(const uint8_t *msg, size_t n) { return n >= 10 ? get64(msg + 2) : 0; }

// The game clock (GetGameTime) comes from SMSG_LOGIN_SETTIMESPEED, sent at login:
// a packed date and time, then the game speed. Packed: minute (6 bits), hour (5),
// weekday (3), day - 1 (6), month - 1 (4), year - 2000 (5). A recording started
// after the login holds none until the next one, so the replay sends the clock
// itself, moved from the nearest one in the recording to the replayed moment.
inline int64_t daysFromCivil(int y, unsigned m, unsigned d) { // days since 1970-01-01
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}
inline void civilFromDays(int64_t z, int &y, unsigned &m, unsigned &d) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y = (int)(yoe + era * 400) + (m <= 2);
}
// The packed time moved by `seconds` (whole minutes, toward zero).
inline uint32_t shiftGameTime(uint32_t packed, int64_t seconds) {
    int64_t mins = seconds / 60; // toward zero: under a minute off either way
    unsigned minute = packed & 63, hour = (packed >> 6) & 31, wday = (packed >> 11) & 7;
    unsigned day = ((packed >> 14) & 63) + 1, month = ((packed >> 20) & 15) + 1;
    int year = (int)((packed >> 24) & 31) + 2000;
    int64_t days = daysFromCivil(year, month, day);
    int64_t t = days * 1440 + hour * 60 + minute + mins;
    int64_t nd = t >= 0 ? t / 1440 : -((-t + 1439) / 1440);
    int64_t rem = t - nd * 1440;
    civilFromDays(nd, year, month, day);
    int64_t dd = nd - days;
    unsigned nw = (unsigned)((((int64_t)wday + dd) % 7 + 7) % 7);
    return (uint32_t)(rem % 60) | (uint32_t)(rem / 60) << 6 | nw << 11 | (day - 1) << 14 | (month - 1) << 20 |
           (uint32_t)((year - 2000) & 31) << 24;
}

// --- Benchmark variants (1.0, docs/bench-campaign.md) --------------------------------------
//
// Replays\bench.txt's third line names what changes between runs:
//   key=a,b                            0.9.68: one setting, two values
//   variants: base | k=v | k=v k2=w    1.0: up to VARIANTS_MAX sets of live settings, each
//                                      applied over the values the game started with ("base",
//                                      or an empty set: nothing changed)
// Runs are numbered by the runs left after them (0 = the last run). variantForRun spreads
// the variants in balanced cycles counted from the last run: forward, then backward
// (K = 2: a b b a a b b a...), so a drift that grows steadily through the session
// (warmer caches, a growing heap) adds the same to every variant over each 2K runs
// instead of always favouring the one that comes later (a b a b).
// 16 keys a variant: the campaign writes every variant in full (every key of the experiment).
constexpr int VARIANTS_MAX = 16, VARIANT_KEYS = 16;
struct Variant {
    int n;
    char key[VARIANT_KEYS][48];
    int val[VARIANT_KEYS];
};
struct Variants {
    int n; // 0: no variant line
    Variant v[VARIANTS_MAX];
};

// One "k=v k2=w" set (spaces, commas or semicolons between pairs; "base" alone: empty).
inline bool parseVariant(const char *s, Variant &out) {
    out.n = 0;
    while (*s) {
        while (*s == ' ' || *s == '\t' || *s == ',' || *s == ';') s++;
        if (!*s) break;
        const char *k = s;
        while (*s && *s != '=' && *s != ' ' && *s != '\t' && *s != ',' && *s != ';') s++;
        size_t kl = (size_t)(s - k);
        if (kl == 4 && strncmp(k, "base", 4) == 0 && *s != '=') continue;
        while (*s == ' ') s++;
        if (*s != '=' || kl == 0 || kl >= sizeof out.key[0] || out.n >= VARIANT_KEYS) return false;
        s++;
        while (*s == ' ') s++;
        char *end;
        long v = strtol(s, &end, 10);
        if (end == s) return false;
        s = end;
        memcpy(out.key[out.n], k, kl);
        out.key[out.n][kl] = 0;
        out.val[out.n++] = (int)v;
    }
    return true;
}

// The third line of bench.txt (without its line end). False: not a variant line (out.n = 0).
inline bool parseVariants(const char *line, Variants &out) {
    out.n = 0;
    while (*line == ' ' || *line == '\t') line++;
    if (strncmp(line, "variants:", 9) == 0) {
        const char *s = line + 9;
        while (out.n < VARIANTS_MAX) {
            const char *bar = strchr(s, '|');
            size_t len = bar ? (size_t)(bar - s) : strlen(s);
            char one[1024];
            if (len >= sizeof one) return out.n = 0, false;
            memcpy(one, s, len);
            one[len] = 0;
            if (!parseVariant(one, out.v[out.n])) return out.n = 0, false;
            out.n++;
            if (!bar) break;
            s = bar + 1;
        }
        if (out.n < 2) return out.n = 0, false; // nothing to compare
        return true;
    }
    // 0.9.68: key=a,b
    char key[48];
    int a = 0, b = 0, used = 0;
    const char *eq = strchr(line, '=');
    size_t kl = eq ? (size_t)(eq - line) : 0;
    while (kl && line[kl - 1] == ' ') kl--;
    if (!eq || !kl || kl >= sizeof key) return false;
    memcpy(key, line, kl);
    key[kl] = 0;
    if (strpbrk(key, " \t,;|")) return false;
    char tail[8] = "";
    used = sscanf(eq + 1, " %d , %d %7s", &a, &b, tail);
    if (used != 2) return false;
    out.n = 2;
    for (int i = 0; i < 2; i++) {
        out.v[i].n = 1;
        strcpy(out.v[i].key[0], key);
        out.v[i].val[0] = i ? b : a;
    }
    return true;
}

// Which variant a run gets, from the runs left after it (0 = the last run).
inline int variantForRun(int runs_left, int k) {
    if (k <= 1 || runs_left < 0) return 0;
    int cycle = runs_left / k, pos = runs_left % k;
    return cycle & 1 ? k - 1 - pos : pos;
}

// --- Which part of the recording (bench.txt's second line) -----------------------------------
//
//   3            the 4th marked fight (from 0; DucielReplay's "Fight 4/..." writes 3)
//   @550-640     a time window, seconds on DucielReplay's clock (from the first in-world
//   @550+90      frame after the first world entry: the fight list's "at 9:10", the watch bar),
//                start-end or start+length; marks are not used
// An empty line is fight 0. False: not understood (out is fight 0).
struct BenchWindow {
    int fight;             // marked fight, from 0 (timed: 0)
    bool timed;
    double start_s, end_s; // timed only
};
inline bool benchBlank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
inline bool parseBenchWindow(const char *s, BenchWindow &out) {
    out.fight = 0, out.timed = false, out.start_s = out.end_s = 0;
    while (benchBlank(*s)) s++;
    if (!*s) return true;
    char *end;
    if (*s != '@') {
        long f = strtol(s, &end, 10);
        if (end == s || f < 0) return false;
        while (benchBlank(*end)) end++;
        if (*end) return false;
        out.fight = (int)f;
        return true;
    }
    s++;
    double a = strtod(s, &end);
    if (end == s || !(a >= 0)) return false;
    s = end;
    while (*s == ' ') s++;
    char sep = *s;
    if (sep != '-' && sep != '+') return false;
    s++;
    double b = strtod(s, &end);
    if (end == s || !(b > 0)) return false;
    s = end;
    while (benchBlank(*s)) s++;
    if (*s) return false;
    double e = sep == '+' ? a + b : b;
    if (!(e > a) || e > 7 * 86400.0) return false;
    out.timed = true, out.start_s = a, out.end_s = e;
    return true;
}

// "k=v k2=w" (or "base") into buf.
inline void formatVariant(const Variant &v, char *buf, size_t n) {
    if (!n) return;
    buf[0] = 0;
    if (!v.n) {
        snprintf(buf, n, "base");
        return;
    }
    size_t at = 0;
    for (int i = 0; i < v.n && at < n; i++) {
        int w = snprintf(buf + at, n - at, "%s%s=%d", i ? " " : "", v.key[i], v.val[i]);
        if (w < 0) break;
        at += (size_t)w;
    }
}

} // namespace netrec
