// DucielReplay_Status's table (netrec.cpp), filled from a plain struct: into the table the
// caller passes (DucielReplay_Status(t): no garbage once t holds every key; the addon polls
// it ten times a second) or into a new one (DucielReplay_Status(), as before 1.0).
//
// Header only, over whichever `lua` namespace is in scope: the game's (src/core/lua.h) in
// the DLL, real Lua 5.0 in tests/test_replaystatus.cpp, which counts the bytes a call
// allocates.
//
// A reused table: keys of absent values (t, len, seekTo, marks, benchFile, benchAB,
// variant) are set to nil when they were set, never stored as nil otherwise (a nil store
// adds the key to the table). The marks list is the table's own one, refilled and cut.
#pragma once

#include <stdint.h>

namespace netrec_status {

struct View {
    const char *rec, *recFile;
    double recSecs, recMB, recInputs, recSerial;
    bool recFailed, markOpen;
    const char *markName;
    bool recEvery, live;
    double liveObjects, liveMs;
    const char *play;
    bool replaying, watch;
    const char *msg, *playFile;
    bool plan;           // a replay plan: t, len, marks (seekTo while seeking)
    double t, len, seekTo;
    const double *marks; // seconds, n_marks of them
    int n_marks;
    bool paused;
    double speed;
    bool seeking, loadingMap, rewinding, leaving;
    double rewinds;
    bool freecam, clockFollows;
    double moveFlags, fed, bench, benchRuns, benchFight;
    const char *benchFile; // nullptr: absent
    bool benchSession;
    const char *benchAB, *variant; // nullptr: absent
    double eventSeq, listSeq;
};

// LS: the lua_State type of the `lua` namespace in scope.
// The table at index 1 (its fields are set with it at -3 after the key and the value).
template <class LS> inline void num(LS L, const char *k, double v) {
    lua::pushstring(L, k);
    lua::pushnumber(L, v);
    lua::settable(L, -3);
}
template <class LS> inline void str(LS L, const char *k, const char *v) {
    lua::pushstring(L, k);
    lua::pushstring(L, v ? v : "");
    lua::settable(L, -3);
}
template <class LS> inline void flag(LS L, const char *k, bool v) {
    lua::pushstring(L, k);
    lua::pushboolean(L, v);
    lua::settable(L, -3);
}
// t[k] = nil when t[k] is set (the table on top).
template <class LS> inline void clear(LS L, const char *k) {
    lua::pushstring(L, k);
    lua::gettable(L, -2);
    bool set = lua::type(L, -1) != lua::TNIL;
    lua::pop(L, 1);
    if (!set) return;
    lua::pushstring(L, k);
    lua::pushnil(L);
    lua::settable(L, -3);
}
template <class LS> inline void optNum(LS L, const char *k, bool have, double v) {
    if (have) num(L, k, v);
    else clear(L, k);
}
template <class LS> inline void optStr(LS L, const char *k, const char *v) {
    if (v) str(L, k, v);
    else clear(L, k);
}

// t.marks = {m1, m2, ...}: the table's own list when it has one.
template <class LS> inline void marks(LS L, const double *m, int n) {
    lua::pushstring(L, "marks");
    lua::gettable(L, -2);
    if (lua::type(L, -1) != lua::TTABLE) {
        lua::pop(L, 1);
        lua::pushstring(L, "marks");
        lua::newtable(L);
        lua::settable(L, -3);
        lua::pushstring(L, "marks");
        lua::gettable(L, -2);
    }
    for (int i = 0; i < n; i++) {
        lua::pushnumber(L, i + 1);
        lua::pushnumber(L, m[i]);
        lua::settable(L, -3);
    }
    for (int i = n + 1;; i++) { // a longer list from an earlier call: cut it
        lua::pushnumber(L, i);
        lua::gettable(L, -2);
        bool set = lua::type(L, -1) != lua::TNIL;
        lua::pop(L, 1);
        if (!set) break;
        lua::pushnumber(L, i);
        lua::pushnil(L);
        lua::settable(L, -3);
    }
    lua::pop(L, 1);
}

// Leaves the status table alone on the stack: argument 1 when it is a table, else a new one.
template <class LS> inline void push(LS L, const View &v) {
    if (lua::type(L, 1) == lua::TTABLE) {
        lua::settop(L, 1);
    } else {
        lua::settop(L, 0);
        lua::newtable(L);
    }
    str(L, "rec", v.rec);
    str(L, "recFile", v.recFile);
    num(L, "recSecs", v.recSecs);
    num(L, "recMB", v.recMB);
    num(L, "recInputs", v.recInputs);
    num(L, "recSerial", v.recSerial);
    flag(L, "recFailed", v.recFailed);
    flag(L, "markOpen", v.markOpen);
    str(L, "markName", v.markName);
    flag(L, "recEvery", v.recEvery);
    flag(L, "live", v.live);
    num(L, "liveObjects", v.liveObjects);
    num(L, "liveMs", v.liveMs);
    str(L, "play", v.play);
    flag(L, "replaying", v.replaying);
    flag(L, "watch", v.watch);
    str(L, "msg", v.msg);
    str(L, "playFile", v.playFile);
    optNum(L, "t", v.plan, v.t);
    optNum(L, "len", v.plan, v.len);
    optNum(L, "seekTo", v.plan && v.seeking, v.seekTo);
    if (v.plan) marks(L, v.marks, v.n_marks);
    else clear(L, "marks");
    flag(L, "paused", v.paused);
    num(L, "speed", v.speed);
    flag(L, "seeking", v.seeking);
    flag(L, "loadingMap", v.loadingMap);
    flag(L, "rewinding", v.rewinding);
    flag(L, "leaving", v.leaving);
    num(L, "rewinds", v.rewinds);
    flag(L, "freecam", v.freecam);
    flag(L, "clockFollows", v.clockFollows);
    num(L, "moveFlags", v.moveFlags);
    num(L, "fed", v.fed);
    num(L, "bench", v.bench);
    num(L, "benchRuns", v.benchRuns);
    num(L, "benchFight", v.benchFight);
    optStr(L, "benchFile", v.benchFile);
    flag(L, "benchSession", v.benchSession);
    optStr(L, "benchAB", v.benchAB);
    optStr(L, "variant", v.variant);
    num(L, "eventSeq", v.eventSeq);
    num(L, "listSeq", v.listSeq);
}

} // namespace netrec_status
