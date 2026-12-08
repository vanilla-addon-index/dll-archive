// World boss lockouts (setting worldboss, 1.0). The server locks a character out of an
// open-world boss for the week but only says so in the chat; the DucielPerf addon hands
// those system messages here, and shows the locks in the Raid Info window. The rules
// (message, weekly reset, file) are in worldboss_core.h.
//
// Locks are kept in WTF\ducielperf_worldboss.txt for every character (realm and name), and
// written at once on each change: a game that crashes after a kill keeps the lock (the
// addons' SavedVariables are only written at logout). The file is read again whenever it
// changed, so games running side by side (several accounts) keep each other's locks.
//
// Lua (realm: GetRealmName(), character: UnitName("player")):
//   DucielPerf_WorldBossMessage(text, realm, character) -> boss, kind ("now" / "already"),
//       result ("added" / "updated" / "known"); nil if the text is no lockout message, the
//       setting is off or a replay runs (a recording's messages are not yours of today)
//   DucielPerf_WorldBossSave(realm, secondsLeft) -> changed: a raid save of the server
//       (GetSavedInstanceInfo), to learn the weekly reset from it
//   DucielPerf_GetNumWorldBossLocks(realm, character) -> n (0 while the setting is off)
//   DucielPerf_GetWorldBossLockInfo(realm, character, i) -> boss, secondsLeft, killed, since
//       (Unix time of the kill or first message), endsAt (Unix time); nil past the end.
//       Soonest end first.
//   DucielPerf_WorldBossReset(realm) -> secondsToNextReset, source ("default", "hour" or
//       "raid": learned from a 7-day raid save), nextResetUnix
//   DucielPerf_WorldBossRemove(realm, character[, boss]) -> removed (no boss: all of them)
#include "worldboss.h"

#include <windows.h>

#include <stdio.h>
#include <time.h>

#include <string>

#include "../core/core.h"
#include "../core/lua.h"
#include "netrec.h"
#include "worldboss_core.h"

namespace worldboss {
namespace {

constexpr const char *PATH = "WTF\\ducielperf_worldboss.txt";

int g_on = 1;
bool g_loaded;
Store g_store;
WIN32_FILE_ATTRIBUTE_DATA g_seen; // the file as last read or written

int64_t now() { return (int64_t)time(nullptr); }

bool sameFile(const WIN32_FILE_ATTRIBUTE_DATA &a, const WIN32_FILE_ATTRIBUTE_DATA &b) {
    return a.ftLastWriteTime.dwLowDateTime == b.ftLastWriteTime.dwLowDateTime &&
           a.ftLastWriteTime.dwHighDateTime == b.ftLastWriteTime.dwHighDateTime && a.nFileSizeLow == b.nFileSizeLow &&
           a.nFileSizeHigh == b.nFileSizeHigh;
}

// Reads the file at first use, and again whenever it changed: another game running at
// the same time (another account) writes it too, and each change is made on the file's
// latest contents.
void load() {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExA(PATH, GetFileExInfoStandard, &a)) {
        g_loaded = true; // no file yet (or deleted: what is in memory stays)
        return;
    }
    if (g_loaded && sameFile(a, g_seen)) return;
    FILE *f = fopen(PATH, "rb");
    if (!f) return;
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0 && text.size() < (1u << 20)) text.append(buf, n);
    fclose(f);
    g_store.load(text.c_str());
    g_seen = a;
    int dropped = g_store.purge(now());
    if (!g_loaded) LOG("worldboss: %d lock(s) in %s (%d ended)", (int)g_store.locks.size(), PATH, dropped);
    g_loaded = true;
}

void save() {
    std::string s = g_store.serialize();
    char tmp[MAX_PATH];
    snprintf(tmp, sizeof tmp, "%s.tmp", PATH);
    FILE *w = fopen(tmp, "wb");
    bool ok = w && fwrite(s.data(), 1, s.size(), w) == s.size();
    if (w) ok &= fclose(w) == 0;
    if (!ok || !MoveFileExA(tmp, PATH, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(tmp);
        LOG("worldboss: could not write %s", PATH);
        return;
    }
    GetFileAttributesExA(PATH, GetFileExInfoStandard, &g_seen);
}

std::string argStr(lua_State L, int i) {
    if (lua::gettop(L) < i || !lua::isstring(L, i)) return std::string();
    const char *s = lua::tostring(L, i);
    return s ? std::string(s) : std::string();
}

bool replaying() { return netrec::replaying(); }

struct When {
    char s[64] = "?";
    explicit When(int64_t unix) {
        time_t t = (time_t)unix;
        if (struct tm *tm = localtime(&t)) strftime(s, sizeof s, "%a %d %b %H:%M", tm);
    }
};

int __fastcall luaMessage(lua_State L) {
    if (!g_on || replaying()) return 0;
    std::string text = argStr(L, 1), realm = argStr(L, 2), ch = argStr(L, 3);
    Parsed p = parse(text.c_str());
    if (p.kind == NONE) return 0;
    load();
    int64_t t = now();
    Result r = g_store.record(realm, ch, p, t);
    if (r == IGNORED) return 0;
    if (r == ADDED || r == UPDATED) {
        save();
        LOG("worldboss: %s %s, locked until %s", p.boss.c_str(), p.kind == NOW ? "killed" : "already locked",
            When(g_store.schedule(realm).next(t)).s);
    }
    lua::pushstring(L, p.boss.c_str());
    lua::pushstring(L, p.kind == NOW ? "now" : "already");
    lua::pushstring(L, resultName(r));
    return 3;
}

int __fastcall luaSave(lua_State L) {
    if (!g_on || replaying()) return 0;
    std::string realm = argStr(L, 1);
    if (lua::gettop(L) < 2 || lua::type(L, 2) != lua::TNUMBER) return 0;
    load();
    bool changed = g_store.learn(realm, now(), (int64_t)lua::tonumber(L, 2));
    if (changed) {
        Schedule s = g_store.schedule(realm);
        LOG("worldboss: weekly reset %s learned from a raid save, next %s",
            s.source == SRC_WEEKLY ? "day and hour" : "hour", When(s.next(now())).s);
        g_store.purge(now());
        save();
    }
    lua::pushboolean(L, changed);
    return 1;
}

int __fastcall luaNum(lua_State L) {
    if (!g_on) {
        lua::pushnumber(L, 0);
        return 1;
    }
    load();
    lua::pushnumber(L, (double)g_store.active(argStr(L, 1), argStr(L, 2), now()).size());
    return 1;
}

int __fastcall luaInfo(lua_State L) {
    if (!g_on || lua::gettop(L) < 3 || lua::type(L, 3) != lua::TNUMBER) return 0;
    load();
    int64_t t = now();
    auto v = g_store.active(argStr(L, 1), argStr(L, 2), t);
    int i = (int)lua::tonumber(L, 3);
    if (i < 1 || i > (int)v.size()) return 0;
    const Lock &l = *v[i - 1];
    int64_t end = g_store.ends(l);
    lua::pushstring(L, l.boss.c_str());
    lua::pushnumber(L, (double)(end - t));
    lua::pushboolean(L, l.killed);
    lua::pushnumber(L, (double)l.since);
    lua::pushnumber(L, (double)end);
    return 5;
}

int __fastcall luaReset(lua_State L) {
    load();
    Schedule s = g_store.schedule(argStr(L, 1));
    int64_t t = now(), next = s.next(t);
    lua::pushnumber(L, (double)(next - t));
    lua::pushstring(L, sourceName(s.source));
    lua::pushnumber(L, (double)next);
    return 3;
}

int __fastcall luaRemove(lua_State L) {
    load();
    bool removed = g_store.remove(argStr(L, 1), argStr(L, 2), argStr(L, 3));
    if (removed) save();
    lua::pushboolean(L, removed);
    return 1;
}

} // namespace

int on() { return g_on; }
bool setOn(bool v) {
    g_on = v ? 1 : 0;
    return true;
}

void registerLua() {
    lua::registerFunction("DucielPerf_WorldBossMessage", &luaMessage);
    lua::registerFunction("DucielPerf_WorldBossSave", &luaSave);
    lua::registerFunction("DucielPerf_GetNumWorldBossLocks", &luaNum);
    lua::registerFunction("DucielPerf_GetWorldBossLockInfo", &luaInfo);
    lua::registerFunction("DucielPerf_WorldBossReset", &luaReset);
    lua::registerFunction("DucielPerf_WorldBossRemove", &luaRemove);
}

} // namespace worldboss
