// Network message journal (netlog, 1.0.1): pure logic, tested by tests/test_netlog.cpp.
// Used by netlog.cpp (fed by netrec.cpp's detours of NetClient::ProcessMessage and
// NetClient::Send) and by the crash report (crashlog.cpp).
//
// Why: in the benchmark night of 4 Dec 2026 the games were sent back to the character
// screen ~2.7 s after CMSG_PLAYER_LOGIN, and nothing said whether SMSG_LOGOUT_RESPONSE
// came before SMSG_LOGOUT_COMPLETE or whether this client had asked for a logout.
//
//   Ring     the last N messages received and sent: time (QueryPerformanceCounter ticks),
//            opcode, size, the first payload bytes, flags. One slot per message, nothing
//            else per packet (no file, no lock): written by the packet detours, read when
//            the journal is written out (world left, /dperf netlog, crash).
//   Keys     when the logout-related messages were last seen, kept apart from the ring
//            so a long logout wait in a raid (many messages) still has them.
//   format   the journal as text lines, runs of the same message folded into one line.
#pragma once

#include <stdint.h>
#include <string.h>

#include "crashsafe_text.h"

namespace netlog {

// Opcodes the journal watches (vMaNGOS 1.12 list).
constexpr uint16_t CMSG_PLAYER_LOGIN = 0x03D;
constexpr uint16_t SMSG_NEW_WORLD = 0x03E;
constexpr uint16_t CMSG_LOGOUT_REQUEST = 0x04B;
constexpr uint16_t SMSG_LOGOUT_RESPONSE = 0x04C;
constexpr uint16_t SMSG_LOGOUT_COMPLETE = 0x04D;
constexpr uint16_t CMSG_LOGOUT_CANCEL = 0x04E;
constexpr uint16_t SMSG_LOGOUT_CANCEL_ACK = 0x04F;
constexpr uint16_t CMSG_CANCEL_TRADE = 0x11C;

// 1.2: the 1.12 client sends CMSG_CANCEL_TRADE when it leaves the world, the game closing
// included (quit, Alt-F4): every "disconnect?" of 7-13 Dec 2026 (10 in the journal, 45 in the
// info log, each its process's end) had it as the last message, 10-240 ms before the end.
// Without a logout request or SMSG_LOGOUT_COMPLETE, a last send of 0x11C at most this long
// before the journal is written reads "game closed by this client (no logout)".
constexpr int64_t CLOSE_WINDOW_MS = 1000;

enum Flags : uint8_t {
    F_SEND = 1,    // sent by the client (else received)
    F_NESTED = 2,  // handled inside another message's handler
    F_DROPPED = 4, // replay running: a live message the client did not get
    F_BLOCKED = 8, // replay running: a send that did not go to the server
};

constexpr uint32_t DATA = 8; // payload bytes kept (after the opcode)

struct Entry {
    int64_t t;    // QueryPerformanceCounter ticks
    uint32_t size; // whole message, opcode included
    uint16_t op;
    uint8_t flags;
    uint8_t ndata;
    uint8_t data[DATA];
};

constexpr uint32_t N = 1024; // power of two; a login in a raid zone is a few hundred messages

struct Keys {
    int64_t login, logout_req, logout_resp, logout_complete, logout_cancel, new_world; // 0 = not seen
    // logout_cancel: the last CMSG_LOGOUT_CANCEL sent while no SMSG_LOGOUT_COMPLETE had answered the
    // last request. cancel_late: one sent after that SMSG_LOGOUT_COMPLETE, which the 1.12 client
    // does by itself at the end of every logout with the 20 s wait (its "logging out" popup
    // closing calls CancelLogout()); too late for the server, it says nothing about who asked.
    int64_t cancel_late, cancel_ack; // cancel_ack: SMSG_LOGOUT_CANCEL_ACK received
    uint8_t resp[5]; // SMSG_LOGOUT_RESPONSE: reason (uint32), instant (uint8)
    uint8_t resp_n;
    uint16_t last_send_op; // 1.2: the last message sent (game closed or disconnect, see CLOSE_WINDOW_MS)
    int64_t last_send;
};

struct Ring {
    Entry e[N];
    volatile uint32_t count; // messages added since the start (the slot is count % N)
    Keys keys;

    void clear() {
        memset(e, 0, sizeof e);
        count = 0;
        memset(&keys, 0, sizeof keys);
    }

    // One message. `data` (may be null) is the payload after the opcode, `avail` bytes readable.
    void add(int64_t t, uint16_t op, uint32_t size, uint8_t flags, const uint8_t *data, uint32_t avail) {
        uint32_t i = __atomic_fetch_add(&count, 1u, __ATOMIC_RELAXED);
        Entry &x = e[i & (N - 1)];
        x.t = t, x.size = size, x.op = op, x.flags = flags;
        uint32_t nd = data ? (avail < DATA ? avail : DATA) : 0;
        if (nd) memcpy(x.data, data, nd);
        x.ndata = (uint8_t)nd;
        if (flags & (F_NESTED | F_DROPPED)) return;
        bool send = flags & F_SEND;
        if (send) {
            keys.last_send = t, keys.last_send_op = op;
            if (op == CMSG_PLAYER_LOGIN) keys.login = t;
            else if (op == CMSG_LOGOUT_REQUEST) keys.logout_req = t;
            else if (op == CMSG_LOGOUT_CANCEL) {
                if (keys.logout_complete && keys.logout_complete >= keys.logout_req) keys.cancel_late = t;
                else keys.logout_cancel = t;
            }
        } else {
            if (op == SMSG_LOGOUT_RESPONSE) {
                keys.logout_resp = t;
                keys.resp_n = (uint8_t)(nd < 5 ? nd : 5);
                memcpy(keys.resp, x.data, keys.resp_n);
            } else if (op == SMSG_LOGOUT_COMPLETE) keys.logout_complete = t;
            else if (op == SMSG_LOGOUT_CANCEL_ACK) keys.cancel_ack = t;
            else if (op == SMSG_NEW_WORLD) keys.new_world = t;
        }
    }

    // Messages [from, to) still in the ring, from = max(from, to - N).
    uint32_t first(uint32_t from, uint32_t to) const { return to - from > N ? to - N : from; }
};

// Names of the 1.12 messages the journal is most likely to show (vMaNGOS opcode list);
// others are written in hex only.
inline const char *opName(uint16_t o) {
    switch (o) {
    case 0x036: return "CMSG_CHAR_CREATE";
    case 0x037: return "CMSG_CHAR_ENUM";
    case 0x038: return "CMSG_CHAR_DELETE";
    case 0x03A: return "SMSG_CHAR_CREATE";
    case 0x03B: return "SMSG_CHAR_ENUM";
    case 0x03C: return "SMSG_CHAR_DELETE";
    case 0x03D: return "CMSG_PLAYER_LOGIN";
    case 0x03E: return "SMSG_NEW_WORLD";
    case 0x03F: return "SMSG_TRANSFER_PENDING";
    case 0x040: return "SMSG_TRANSFER_ABORTED";
    case 0x041: return "SMSG_CHARACTER_LOGIN_FAILED";
    case 0x042: return "SMSG_LOGIN_SETTIMESPEED";
    case 0x04A: return "CMSG_PLAYER_LOGOUT";
    case 0x04B: return "CMSG_LOGOUT_REQUEST";
    case 0x04C: return "SMSG_LOGOUT_RESPONSE";
    case 0x04D: return "SMSG_LOGOUT_COMPLETE";
    case 0x04E: return "CMSG_LOGOUT_CANCEL";
    case 0x04F: return "SMSG_LOGOUT_CANCEL_ACK";
    case 0x050: return "CMSG_NAME_QUERY";
    case 0x051: return "SMSG_NAME_QUERY_RESPONSE";
    case 0x054: return "CMSG_GUILD_QUERY";
    case 0x055: return "SMSG_GUILD_QUERY_RESPONSE";
    case 0x056: return "CMSG_ITEM_QUERY_SINGLE";
    case 0x058: return "SMSG_ITEM_QUERY_SINGLE_RESPONSE";
    case 0x05C: return "CMSG_QUEST_QUERY";
    case 0x05D: return "SMSG_QUEST_QUERY_RESPONSE";
    case 0x05E: return "CMSG_GAMEOBJECT_QUERY";
    case 0x05F: return "SMSG_GAMEOBJECT_QUERY_RESPONSE";
    case 0x060: return "CMSG_CREATURE_QUERY";
    case 0x061: return "SMSG_CREATURE_QUERY_RESPONSE";
    case 0x07D: return "SMSG_GROUP_LIST";
    case 0x07E: return "SMSG_PARTY_MEMBER_STATS";
    case 0x089: return "CMSG_GUILD_ROSTER";
    case 0x08A: return "SMSG_GUILD_ROSTER";
    case 0x095: return "CMSG_MESSAGECHAT";
    case 0x096: return "SMSG_MESSAGECHAT";
    case 0x097: return "CMSG_JOIN_CHANNEL";
    case 0x098: return "CMSG_LEAVE_CHANNEL";
    case 0x099: return "SMSG_CHANNEL_NOTIFY";
    case 0x0A9: return "SMSG_UPDATE_OBJECT";
    case 0x0AA: return "SMSG_DESTROY_OBJECT";
    case 0x0AB: return "CMSG_USE_ITEM";
    case 0x0B1: return "CMSG_GAMEOBJ_USE";
    case 0x0B5: return "MSG_MOVE_START_FORWARD";
    case 0x0B6: return "MSG_MOVE_START_BACKWARD";
    case 0x0B7: return "MSG_MOVE_STOP";
    case 0x0B8: return "MSG_MOVE_START_STRAFE_LEFT";
    case 0x0B9: return "MSG_MOVE_START_STRAFE_RIGHT";
    case 0x0BA: return "MSG_MOVE_STOP_STRAFE";
    case 0x0BB: return "MSG_MOVE_JUMP";
    case 0x0BC: return "MSG_MOVE_START_TURN_LEFT";
    case 0x0BD: return "MSG_MOVE_START_TURN_RIGHT";
    case 0x0BE: return "MSG_MOVE_STOP_TURN";
    case 0x0BF: return "MSG_MOVE_START_PITCH_UP";
    case 0x0C0: return "MSG_MOVE_START_PITCH_DOWN";
    case 0x0C1: return "MSG_MOVE_STOP_PITCH";
    case 0x0C2: return "MSG_MOVE_SET_RUN_MODE";
    case 0x0C3: return "MSG_MOVE_SET_WALK_MODE";
    case 0x0C4: return "MSG_MOVE_TOGGLE_LOGGING";
    case 0x0C5: return "MSG_MOVE_TELEPORT";
    case 0x0C6: return "MSG_MOVE_TELEPORT_CHEAT";
    case 0x0C7: return "MSG_MOVE_TELEPORT_ACK";
    case 0x0C8: return "MSG_MOVE_TOGGLE_FALL_LOGGING";
    case 0x0C9: return "MSG_MOVE_FALL_LAND";
    case 0x0CA: return "MSG_MOVE_START_SWIM";
    case 0x0CB: return "MSG_MOVE_STOP_SWIM";
    case 0x0CC: return "MSG_MOVE_SET_RUN_SPEED_CHEAT";
    case 0x0CD: return "MSG_MOVE_SET_RUN_SPEED";
    case 0x0CE: return "MSG_MOVE_SET_RUN_BACK_SPEED_CHEAT";
    case 0x0CF: return "MSG_MOVE_SET_RUN_BACK_SPEED";
    case 0x0D0: return "MSG_MOVE_SET_WALK_SPEED_CHEAT";
    case 0x0D1: return "MSG_MOVE_SET_WALK_SPEED";
    case 0x0D2: return "MSG_MOVE_SET_SWIM_SPEED_CHEAT";
    case 0x0D3: return "MSG_MOVE_SET_SWIM_SPEED";
    case 0x0D4: return "MSG_MOVE_SET_SWIM_BACK_SPEED_CHEAT";
    case 0x0D5: return "MSG_MOVE_SET_SWIM_BACK_SPEED";
    case 0x0D6: return "MSG_MOVE_SET_ALL_SPEED_CHEAT";
    case 0x0D7: return "MSG_MOVE_SET_TURN_RATE_CHEAT";
    case 0x0D8: return "MSG_MOVE_SET_TURN_RATE";
    case 0x0D9: return "MSG_MOVE_TOGGLE_COLLISION_CHEAT";
    case 0x0DA: return "MSG_MOVE_SET_FACING";
    case 0x0DB: return "MSG_MOVE_SET_PITCH";
    case 0x0DC: return "MSG_MOVE_WORLDPORT_ACK";
    case 0x0DD: return "SMSG_MONSTER_MOVE";
    case 0x0DE: return "SMSG_MOVE_WATER_WALK";
    case 0x0DF: return "SMSG_MOVE_LAND_WALK";
    case 0x0E0: return "MSG_MOVE_SET_RAW_POSITION_ACK";
    case 0x0E1: return "CMSG_MOVE_SET_RAW_POSITION";
    case 0x0E2: return "SMSG_FORCE_RUN_SPEED_CHANGE";
    case 0x0E3: return "CMSG_FORCE_RUN_SPEED_CHANGE_ACK";
    case 0x0E4: return "SMSG_FORCE_RUN_BACK_SPEED_CHANGE";
    case 0x0E5: return "CMSG_FORCE_RUN_BACK_SPEED_CHANGE_ACK";
    case 0x0E6: return "SMSG_FORCE_SWIM_SPEED_CHANGE";
    case 0x0E7: return "CMSG_FORCE_SWIM_SPEED_CHANGE_ACK";
    case 0x0E8: return "SMSG_FORCE_MOVE_ROOT";
    case 0x0E9: return "CMSG_FORCE_MOVE_ROOT_ACK";
    case 0x0EA: return "SMSG_FORCE_MOVE_UNROOT";
    case 0x0EB: return "CMSG_FORCE_MOVE_UNROOT_ACK";
    case 0x0EC: return "MSG_MOVE_ROOT";
    case 0x0ED: return "MSG_MOVE_UNROOT";
    case 0x0EE: return "MSG_MOVE_HEARTBEAT";
    case 0x103: return "SMSG_EMOTE";
    case 0x108: return "CMSG_AUTOSTORE_LOOT_ITEM";
    case 0x116: return "CMSG_INITIATE_TRADE";
    case 0x117: return "CMSG_BEGIN_TRADE";
    case 0x11A: return "CMSG_ACCEPT_TRADE";
    case 0x11B: return "CMSG_UNACCEPT_TRADE";
    case 0x11C: return "CMSG_CANCEL_TRADE";
    case 0x120: return "SMSG_TRADE_STATUS";
    case 0x121: return "SMSG_TRADE_STATUS_EXTENDED";
    case 0x12E: return "CMSG_CAST_SPELL";
    case 0x12F: return "CMSG_CANCEL_CAST";
    case 0x130: return "SMSG_CAST_RESULT";
    case 0x131: return "SMSG_SPELL_START";
    case 0x132: return "SMSG_SPELL_GO";
    case 0x134: return "SMSG_SPELL_COOLDOWN";
    case 0x136: return "CMSG_CANCEL_AURA";
    case 0x137: return "SMSG_UPDATE_AURA_DURATION";
    case 0x13D: return "CMSG_SET_SELECTION";
    case 0x141: return "CMSG_ATTACKSWING";
    case 0x142: return "CMSG_ATTACKSTOP";
    case 0x143: return "SMSG_ATTACKSTART";
    case 0x144: return "SMSG_ATTACKSTOP";
    case 0x14A: return "SMSG_ATTACKERSTATEUPDATE";
    case 0x14E: return "SMSG_CANCEL_COMBAT";
    case 0x150: return "SMSG_SPELLHEALLOG";
    case 0x159: return "SMSG_CLIENT_CONTROL_UPDATE";
    case 0x15D: return "CMSG_LOOT";
    case 0x15F: return "CMSG_LOOT_RELEASE";
    case 0x160: return "SMSG_LOOT_RESPONSE";
    case 0x161: return "SMSG_LOOT_RELEASE_RESPONSE";
    case 0x162: return "SMSG_LOOT_REMOVED";
    case 0x166: return "SMSG_ITEM_PUSH_RESULT";
    case 0x175: return "CMSG_PET_ACTION";
    case 0x179: return "SMSG_PET_SPELLS";
    case 0x1DC: return "CMSG_PING";
    case 0x1DD: return "SMSG_PONG";
    case 0x1EC: return "SMSG_AUTH_CHALLENGE";
    case 0x1ED: return "CMSG_AUTH_SESSION";
    case 0x1EE: return "SMSG_AUTH_RESPONSE";
    case 0x1F6: return "SMSG_COMPRESSED_UPDATE_OBJECT";
    case 0x209: return "SMSG_ACCOUNT_DATA_TIMES";
    case 0x20C: return "SMSG_UPDATE_ACCOUNT_DATA";
    case 0x236: return "SMSG_LOGIN_VERIFY_WORLD";
    case 0x24E: return "SMSG_PERIODICAURALOG";
    case 0x250: return "SMSG_SPELLNONMELEEDAMAGELOG";
    case 0x25C: return "SMSG_AUCTION_LIST_RESULT";
    case 0x2F2: return "SMSG_PARTY_MEMBER_STATS_FULL";
    case 0x2FB: return "SMSG_COMPRESSED_MOVES";
    case 0x321: return "MSG_RAID_TARGET_UPDATE";
    default: return nullptr;
    }
}

// Messages whose first payload bytes are written (world changes, login and logout answers).
inline bool showData(uint16_t o) {
    switch (o) {
    case 0x03E: case 0x03F: case 0x040: case 0x041: case 0x04C: case 0x1EE: case 0x236: return true;
    default: return false;
    }
}

// Milliseconds between two tick counts.
inline int64_t msOf(int64_t ticks, int64_t freq) { return freq > 0 ? ticks * 1000 / freq : 0; }
inline int64_t tenthsOf(int64_t ticks, int64_t freq) { return freq > 0 ? ticks * 10000 / freq : 0; }

inline void putOp(crashsafe::Text &t, uint16_t op) {
    const char *nm = opName(op);
    if (nm) t.s(nm), t.s(" (0x"), t.hex(op, 3), t.c(')');
    else t.s("0x"), t.hex(op, 3);
}

// When the text is written: `now` in ticks, and the local clock then (ms since midnight).
struct Clock {
    int64_t now, freq, ms_of_day;
};

// One line per message, or per run of the same message (same opcode, direction and flags,
// following each other): "12:34:56.789  -2712.3 ms  <- SMSG_X (0x0A9)  x37 in 120.4 ms, 23456 B".
// `max_lines` 0 = no limit. Returns the number of messages written.
inline uint32_t formatEntries(crashsafe::Text &t, const Ring &r, uint32_t from, uint32_t to, const Clock &c,
                              uint32_t max_lines = 0, const char *indent = "") {
    from = r.first(from, to);
    uint32_t lines = 0, done = 0;
    for (uint32_t i = from; i != to && !t.full;) {
        const Entry &x = r.e[i & (N - 1)];
        uint32_t j = i + 1, bytes = x.size;
        if (!showData(x.op))
            while (j != to) {
                const Entry &y = r.e[j & (N - 1)];
                if (y.op != x.op || y.flags != x.flags) break;
                bytes += y.size;
                j++;
            }
        const Entry &last = r.e[(j - 1) & (N - 1)];
        t.s(indent);
        crashsafe::putClock(t, c.ms_of_day - msOf(c.now - x.t, c.freq));
        t.s("  ");
        char b[24]; // the time relative to `c.now`, right-aligned on 10 columns
        crashsafe::Text u(b, sizeof b);
        u.tenths(-tenthsOf(c.now - x.t, c.freq));
        for (uint32_t k = u.n; k < 10; k++) t.c(' ');
        t.s(b);
        t.s(" ms  ");
        t.s(x.flags & F_SEND ? "-> " : "<- ");
        putOp(t, x.op);
        uint32_t cnt = j - i;
        if (cnt > 1) {
            t.s("  x"), t.dec(cnt), t.s(" in "), t.tenths(tenthsOf(last.t - x.t, c.freq)), t.s(" ms, "), t.dec(bytes);
            t.s(" B");
        } else {
            t.s("  "), t.dec(x.size), t.s(" B");
        }
        if (showData(x.op) && x.ndata) {
            t.s("  data");
            for (uint32_t k = 0; k < x.ndata; k++) t.c(' '), t.hex(x.data[k], 2);
        }
        if (x.flags & F_NESTED) t.s("  [inside another message]");
        if (x.flags & F_DROPPED) t.s("  [replay: live message dropped]");
        if (x.flags & F_BLOCKED) t.s("  [replay: not sent]");
        t.nl();
        done += cnt;
        i = j;
        if (max_lines && ++lines >= max_lines && i != to) {
            t.s(indent), t.s("... "), t.dec(to - i), t.s(" more\n");
            break;
        }
    }
    return done;
}

inline void putAgo(crashsafe::Text &t, int64_t then, const Clock &c) {
    t.tenths((c.now - then) * 10 / (c.freq > 0 ? c.freq : 1));
    t.s(" s ago");
}

// What the logout messages say; with `verdict` (the world was just left), also who ended the
// session ("so: ..."). Lines start with `indent`.
inline void formatVerdict(crashsafe::Text &t, const Keys &k, const Clock &c, const char *indent = "",
                          bool verdict = true) {
    int64_t since = k.login > k.new_world ? k.login : k.new_world; // the current world entry
    t.s(indent), t.s("CMSG_PLAYER_LOGIN: ");
    if (k.login) putAgo(t, k.login, c);
    else t.s("not sent in this game");
    t.nl();
    bool req = k.logout_req && k.logout_req >= k.login;
    bool resp = k.logout_resp && k.logout_resp >= k.login;
    bool comp = k.logout_complete && k.logout_complete >= k.login;
    // A cancel counts only between the request and SMSG_LOGOUT_COMPLETE (Ring::add puts the ones
    // sent after it in cancel_late); the server acknowledged it if 0x04F came after it.
    bool cancel = req && k.logout_cancel && k.logout_cancel >= k.logout_req;
    bool late = req && comp && k.cancel_late && k.cancel_late >= k.logout_complete;
    bool ack = cancel && k.cancel_ack && k.cancel_ack >= k.logout_cancel;
    uint32_t reason = 0;
    bool has_reason = resp && k.resp_n >= 4;
    if (has_reason) reason = k.resp[0] | (k.resp[1] << 8) | (k.resp[2] << 16) | ((uint32_t)k.resp[3] << 24);
    t.s(indent), t.s("CMSG_LOGOUT_REQUEST (0x04B) sent: ");
    if (req) putAgo(t, k.logout_req, c);
    else t.s("no, not since the login");
    if (cancel) {
        t.s(" (then CMSG_LOGOUT_CANCEL "), putAgo(t, k.logout_cancel, c);
        t.s(ack ? ", acknowledged by SMSG_LOGOUT_CANCEL_ACK)" : ", no SMSG_LOGOUT_CANCEL_ACK)");
    } else if (late) t.s(" (CMSG_LOGOUT_CANCEL after 0x04D: the client closing its logout popup, too late to count)");
    t.nl();
    t.s(indent), t.s("SMSG_LOGOUT_RESPONSE (0x04C) received: ");
    if (resp) {
        putAgo(t, k.logout_resp, c);
        if (has_reason) t.s(", reason "), t.dec(reason), t.s(reason ? " (refused)" : " (accepted)");
        if (k.resp_n >= 5) t.s(k.resp[4] ? ", instant" : ", after the wait");
    } else t.s("no");
    t.nl();
    t.s(indent), t.s("SMSG_LOGOUT_COMPLETE (0x04D) received: ");
    if (comp) putAgo(t, k.logout_complete, c);
    else t.s("no");
    t.nl();
    if (comp && resp && k.logout_resp > k.logout_complete) t.s(indent), t.s("order: 0x04D came BEFORE 0x04C\n");
    else if (comp && resp) t.s(indent), t.s("order: 0x04C, then 0x04D\n");
    // 1.2: no 0x04D: the last message sent tells the game closing from a disconnect.
    bool sent_now = k.last_send && k.last_send <= c.now && (c.now - k.last_send) * 1000 <= CLOSE_WINDOW_MS * c.freq;
    bool closed = !comp && !req && sent_now && k.last_send_op == CMSG_CANCEL_TRADE;
    if (!comp && k.last_send) {
        t.s(indent), t.s("last message sent: "), putOp(t, k.last_send_op), t.c(' ');
        t.tenths(tenthsOf(c.now - k.last_send, c.freq)), t.s(" ms ago\n");
    }
    t.s(indent), t.s("so: ");
    bool refused = has_reason && reason && k.logout_resp >= k.logout_req;
    if (closed) t.s("game closed by this client (no logout)");
    else if (!comp) t.s("left the world without SMSG_LOGOUT_COMPLETE (disconnect?)");
    else if (!req) t.s("logged out by the server: this client did not ask (no CMSG_LOGOUT_REQUEST since the login)");
    else if (ack) t.s("logged out by the server: it acknowledged this client's CMSG_LOGOUT_CANCEL, then logged out anyway");
    else if (cancel) t.s("unclear: this client asked, then cancelled before 0x04D; the server did not acknowledge the cancel");
    else if (refused) t.s("unclear: the server refused this client's logout request, then logged out anyway");
    else t.s("logout asked by this client");
    if (since && comp) {
        t.s("; "), t.tenths((k.logout_complete - since) * 10 / (c.freq > 0 ? c.freq : 1));
        t.s(k.login >= k.new_world ? " s after CMSG_PLAYER_LOGIN" : " s after the last SMSG_NEW_WORLD");
    }
    t.nl();
}

} // namespace netlog
