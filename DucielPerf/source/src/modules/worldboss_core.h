// World boss lockouts (1.0), pure logic: tested by tests/test_worldboss.cpp. The game
// side (Lua functions, the file) is worldboss.cpp; the chat event and the Raid Info
// window are in the DucielPerf addon (assets/addons/DucielPerf/DucielPerf.lua).
//
// OctoWoW locks a character out of an open-world boss's loot for the rest of the week
// but never tells the client in SMSG_RAID_INSTANCE_INFO: only a system message (custom
// server text, in English for every client: it is not in the client's GlobalStrings)
//   "You are now locked out of Emeriss until the next weekly reset."      (the kill)
//   "You are already locked out of Lord Kazzak until the next weekly reset." (engaging or
//                                                                          looting again)
// The boss name is taken from the message, so any boss works.
//
// Weekly reset. A lock lasts until the server's next weekly reset, whatever the kill time,
// so a lock's end is schedule.next(the time it was recorded). The schedule is one reset
// moment a week:
//   - default: Wednesday 02:00 UTC (03:00 in France in winter). Checked in the packet
//     recordings of 26 Nov - 4 Dec 2026 (Replays\*.bin): every 7-day raid save (Molten Core,
//     Blackwing Lair) in SMSG_RAID_INSTANCE_INFO ended on Wed 2 Dec and Wed 9 Dec at 02:00
//     UTC, and the shorter ones (Onyxia, Zul'Gurub, Ruins of Ahn'Qiraj) at 02:00 UTC too; the server clock (SMSG_LOGIN_SETTIMESPEED) is UTC. A player whispered "azu
//     lockout resetted today" on Wednesday 21 Oct 2026, 23:13 French time.
//   - learned from the server's own raid saves (GetSavedInstanceInfo: seconds left): a save
//     with more than 5 days 1 hour left can only be a 7-day one, and its end is a weekly
//     reset (day and hour). A shorter one gives the hour of day only, if within 2 hours of
//     the schedule's (a summer time shift; another hour is some other kind of reset).
// The schedule is per realm.
#pragma once

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace worldboss {

constexpr int64_t DAY = 86400;
constexpr int64_t WEEK = 7 * DAY;
// Wed 2 Dec 2026 02:00:00 UTC: Molten Core and Blackwing Lair saves ended then.
constexpr int64_t DEFAULT_RESET = 1796176800;
constexpr int64_t WEEKLY_MIN_LEFT = 5 * DAY + 3600; // more left: a 7-day save
constexpr int64_t HOUR_SHIFT_MAX = 2 * 3600;
constexpr size_t NAME_MAX = 64;

// --- Messages -------------------------------------------------------------------------------

enum Kind { NONE, NOW, ALREADY };

struct Parsed {
    Kind kind = NONE;
    std::string boss;
};

// "You are now|already locked out of <boss> until the next weekly reset." The final full
// stop is optional, spaces around the message are ignored; the boss name is kept as sent.
inline Parsed parse(const char *msg) {
    Parsed r;
    if (!msg) return r;
    while (*msg == ' ') msg++;
    size_t n = strlen(msg);
    while (n && (msg[n - 1] == ' ' || msg[n - 1] == '\r' || msg[n - 1] == '\n')) n--;
    if (n && (msg[n - 1] == '.' || msg[n - 1] == '!')) n--;
    static const char NOWP[] = "You are now locked out of ";
    static const char ALRP[] = "You are already locked out of ";
    static const char TAIL[] = " until the next weekly reset";
    Kind k = NONE;
    size_t start = 0;
    if (n > sizeof NOWP - 1 && memcmp(msg, NOWP, sizeof NOWP - 1) == 0) k = NOW, start = sizeof NOWP - 1;
    else if (n > sizeof ALRP - 1 && memcmp(msg, ALRP, sizeof ALRP - 1) == 0) k = ALREADY, start = sizeof ALRP - 1;
    else return r;
    const size_t tl = sizeof TAIL - 1;
    if (n < start + tl || memcmp(msg + n - tl, TAIL, tl) != 0) return r;
    size_t a = start, b = n - tl;
    while (a < b && msg[a] == ' ') a++;
    while (b > a && msg[b - 1] == ' ') b--;
    if (a == b || b - a > NAME_MAX) return r;
    for (size_t i = a; i < b; i++)
        if ((unsigned char)msg[i] < 0x20) return r; // tabs and line breaks: not a name (and the file's separators)
    r.kind = k;
    r.boss.assign(msg + a, b - a);
    return r;
}

// --- Weekly reset ---------------------------------------------------------------------------

inline int64_t floorDiv(int64_t a, int64_t b) { return a / b - ((a % b != 0) && ((a < 0) != (b < 0))); }
inline int64_t floorMod(int64_t a, int64_t b) { return a - floorDiv(a, b) * b; }

enum Source { SRC_DEFAULT, SRC_HOUR, SRC_WEEKLY };
inline const char *sourceName(int s) { return s == SRC_WEEKLY ? "raid" : s == SRC_HOUR ? "hour" : "default"; }

struct Schedule {
    int64_t anchor = DEFAULT_RESET; // any one weekly reset moment
    int source = SRC_DEFAULT;

    // The first reset strictly after t.
    int64_t next(int64_t t) const { return anchor + (floorDiv(t - anchor, WEEK) + 1) * WEEK; }

    // A raid save with `left` seconds left, seen at `now`. True if the schedule changed.
    bool learn(int64_t now, int64_t left) {
        if (left <= 0 || left > WEEK + 3600) return false;
        int64_t end = floorDiv(now + left + 30, 60) * 60; // the client's seconds are truncated
        if (left > WEEKLY_MIN_LEFT) {
            int64_t a = anchor + floorDiv(end - anchor, WEEK) * WEEK; // same week phase: no change
            bool changed = end != a || source != SRC_WEEKLY;
            if (end != a) anchor = end;
            source = SRC_WEEKLY;
            return changed;
        }
        int64_t d = floorMod(end - anchor, DAY);
        if (d > DAY / 2) d -= DAY;
        if (d == 0 || d > HOUR_SHIFT_MAX || d < -HOUR_SHIFT_MAX) return false;
        anchor += d;
        if (source == SRC_DEFAULT) source = SRC_HOUR;
        return true;
    }
};

// --- Locks ----------------------------------------------------------------------------------

struct Lock {
    std::string realm, character, boss;
    int64_t since = 0; // kill (or first "already" message) time, Unix seconds
    bool killed = false; // false: known from an "already locked out" message
};

inline bool sameName(const std::string &a, const std::string &b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) {
        unsigned char x = (unsigned char)a[i], y = (unsigned char)b[i];
        if (x < 0x80 && y < 0x80 ? tolower(x) != tolower(y) : x != y) return false;
    }
    return true;
}

enum Result { IGNORED, ADDED, UPDATED, KNOWN };
inline const char *resultName(int r) {
    return r == ADDED ? "added" : r == UPDATED ? "updated" : r == KNOWN ? "known" : "ignored";
}

struct Store {
    std::vector<Lock> locks;
    std::map<std::string, Schedule> schedules; // by realm (none: the default)

    Schedule schedule(const std::string &realm) const {
        auto it = schedules.find(realm);
        return it == schedules.end() ? Schedule() : it->second;
    }
    int64_t ends(const Lock &l) const { return schedule(l.realm).next(l.since); }

    Lock *find(const std::string &realm, const std::string &ch, const std::string &boss) {
        for (Lock &l : locks)
            if (sameName(l.realm, realm) && sameName(l.character, ch) && sameName(l.boss, boss)) return &l;
        return nullptr;
    }

    // Drops ended locks; returns how many.
    int purge(int64_t now) {
        size_t before = locks.size();
        locks.erase(std::remove_if(locks.begin(), locks.end(), [&](const Lock &l) { return ends(l) <= now; }),
                    locks.end());
        return (int)(before - locks.size());
    }

    // A lockout message for this character. NOW: a kill (adds the lock, or moves a known
    // one to this kill). ALREADY: adds the lock only when none is known.
    Result record(const std::string &realm, const std::string &ch, const Parsed &p, int64_t now) {
        if (p.kind == NONE || p.boss.empty() || realm.empty() || ch.empty()) return IGNORED;
        purge(now);
        if (Lock *l = find(realm, ch, p.boss)) {
            if (p.kind == ALREADY) return KNOWN;
            l->since = now;
            l->killed = true;
            return UPDATED;
        }
        Lock l;
        l.realm = realm;
        l.character = ch;
        l.boss = p.boss;
        l.since = now;
        l.killed = p.kind == NOW;
        locks.push_back(l);
        return ADDED;
    }

    bool remove(const std::string &realm, const std::string &ch, const std::string &boss) {
        size_t before = locks.size();
        locks.erase(std::remove_if(locks.begin(), locks.end(),
                                   [&](const Lock &l) {
                                       return sameName(l.realm, realm) && sameName(l.character, ch) &&
                                              (boss.empty() || sameName(l.boss, boss));
                                   }),
                    locks.end());
        return locks.size() != before;
    }

    bool learn(const std::string &realm, int64_t now, int64_t left) {
        if (realm.empty()) return false;
        Schedule s = schedule(realm);
        if (!s.learn(now, left)) return false;
        schedules[realm] = s;
        return true;
    }

    // This character's locks still running at `now`, soonest end first, then by name.
    std::vector<const Lock *> active(const std::string &realm, const std::string &ch, int64_t now) const {
        std::vector<const Lock *> v;
        for (const Lock &l : locks)
            if (sameName(l.realm, realm) && sameName(l.character, ch) && ends(l) > now) v.push_back(&l);
        std::stable_sort(v.begin(), v.end(), [&](const Lock *a, const Lock *b) {
            int64_t ea = ends(*a), eb = ends(*b);
            return ea != eb ? ea < eb : a->boss < b->boss;
        });
        return v;
    }

    // Text file, one record a line, fields separated by tabs:
    //   reset <realm> <unix time of one weekly reset> <default|hour|raid>
    //   lock <realm> <character> <boss> <unix time> <kill|seen>
    std::string serialize() const {
        std::string s = "# ducielperf.dll world boss lockouts (DucielPerf addon, Raid Info window)\n";
        char num[32];
        for (const auto &kv : schedules) {
            snprintf(num, sizeof num, "%lld", (long long)kv.second.anchor);
            s += "reset\t" + kv.first + "\t" + num + "\t" + sourceName(kv.second.source) + "\n";
        }
        for (const Lock &l : locks) {
            snprintf(num, sizeof num, "%lld", (long long)l.since);
            s += "lock\t" + l.realm + "\t" + l.character + "\t" + l.boss + "\t" + num + "\t" +
                 (l.killed ? "kill" : "seen") + "\n";
        }
        return s;
    }

    // Replaces the contents; unknown or broken lines are skipped. Returns the lines read.
    int load(const char *text) {
        locks.clear();
        schedules.clear();
        int read = 0;
        const char *p = text ? text : "";
        while (*p) {
            const char *e = p;
            while (*e && *e != '\n') e++;
            std::string line(p, e);
            p = *e ? e + 1 : e;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty() || line[0] == '#') continue;
            std::vector<std::string> f;
            size_t a = 0;
            for (;;) {
                size_t t = line.find('\t', a);
                f.push_back(line.substr(a, t == std::string::npos ? std::string::npos : t - a));
                if (t == std::string::npos) break;
                a = t + 1;
            }
            auto num = [](const std::string &x, int64_t &out) {
                if (x.empty()) return false;
                char *end = nullptr;
                long long v = strtoll(x.c_str(), &end, 10);
                if (!end || *end) return false;
                out = v;
                return true;
            };
            int64_t t = 0;
            if (f[0] == "reset" && f.size() >= 4 && !f[1].empty() && num(f[2], t)) {
                Schedule s;
                s.anchor = t;
                s.source = f[3] == "raid" ? SRC_WEEKLY : f[3] == "hour" ? SRC_HOUR : SRC_DEFAULT;
                schedules[f[1]] = s;
                read++;
            } else if (f[0] == "lock" && f.size() >= 6 && !f[1].empty() && !f[2].empty() && !f[3].empty() &&
                       f[3].size() <= NAME_MAX && num(f[4], t)) {
                Lock l;
                l.realm = f[1];
                l.character = f[2];
                l.boss = f[3];
                l.since = t;
                l.killed = f[5] == "kill";
                locks.push_back(l);
                read++;
            }
        }
        return read;
    }
};

} // namespace worldboss
