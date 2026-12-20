// DP_SetAreaCallback (1.3): which spell areas (dynamic objects) each subscriber has been told
// about, and what to tell it next. Pure logic (tests/test_areacb.cpp); the game side is
// areacb.cpp.
//
// The tracker holds the areas the client knows now, each with a serial of its own. Every
// subscriber holds the serials it was told about. What it is told is always the difference
// between the two: "remove" for what is gone, then "add" for what is new. So a new subscriber
// hears of the areas already there, a changed filter of the areas it lets in or out, a lost
// world of every area's end, and an area that came and went in between of nothing, all by the
// same rule; and a subscriber never gets a "remove" without its "add", nor two "add".
// A GUID used again gets a new serial: "remove" of the old area, then "add" of the new one.
//
// The subscriber's list changes just before each call, not when the calls are planned: its
// function may subscribe, change its filter or leave (itself or another) in the middle.
#pragma once

#include <stdint.h>

#include <algorithm>
#include <vector>

namespace areacb {

struct Area {
    uint64_t guid, caster;
    uint32_t spell;
    float radius, x, y, z, facing;
    uint32_t serial; // given by the tracker
    bool seen;       // by the scan under way

    bool sameAs(const Area &o) const {
        return guid == o.guid && caster == o.caster && spell == o.spell && radius == o.radius && x == o.x &&
               y == o.y && z == o.z && facing == o.facing;
    }
};

struct Event {
    int sub;
    uint32_t version; // of the subscriber's filter when planned
    bool add;
    Area area;
};

class Tracker {
  public:
    // filter: null = every spell; else the spell ids (an empty list lets nothing in).
    int subscribe(const std::vector<uint32_t> *filter) {
        Sub s;
        s.id = ++m_last_id;
        s.version = 0;
        s.all = true;
        m_subs.push_back(s);
        setFilter(s.id, filter);
        return s.id;
    }
    bool setFilter(int id, const std::vector<uint32_t> *filter) {
        Sub *s = find(id);
        if (!s) return false;
        s->version++;
        s->all = !filter;
        s->filter.clear();
        if (filter) s->filter = *filter;
        std::sort(s->filter.begin(), s->filter.end());
        m_changed = true;
        return true;
    }
    bool unsubscribe(int id) {
        for (size_t i = 0; i < m_subs.size(); i++)
            if (m_subs[i].id == id) {
                m_subs.erase(m_subs.begin() + (ptrdiff_t)i);
                return true;
            }
        return false;
    }
    // A new Lua state: the subscribers died with the old one, nobody is told.
    void reset() {
        m_subs.clear();
        m_areas.clear();
        m_changed = false;
    }

    // The client destroyed this object: should its GUID be there at the next scan, it is another area.
    void destroyed(uint64_t guid) {
        for (size_t i = 0; i < m_areas.size(); i++)
            if (m_areas[i].guid == guid) {
                m_areas.erase(m_areas.begin() + (ptrdiff_t)i);
                m_changed = true;
                return;
            }
    }
    // No world (loading, logout), or another one.
    void worldLost() {
        if (m_areas.empty()) return;
        m_areas.clear();
        m_changed = true;
    }
    // The areas the client knows now: beginScan, found() for each, endScan.
    void beginScan() {
        for (Area &a : m_areas) a.seen = false;
    }
    void found(const Area &a) {
        for (Area &b : m_areas)
            if (b.guid == a.guid) {
                if (!b.sameAs(a)) { // the GUID used again, or the area changed
                    b = a;
                    b.serial = ++m_serial;
                    m_changed = true;
                }
                b.seen = true;
                return;
            }
        m_areas.push_back(a);
        m_areas.back().serial = ++m_serial;
        m_areas.back().seen = true;
        m_changed = true;
    }
    void endScan() {
        const size_t n = m_areas.size();
        m_areas.erase(std::remove_if(m_areas.begin(), m_areas.end(), [](const Area &a) { return !a.seen; }),
                      m_areas.end());
        if (m_areas.size() != n) m_changed = true;
    }

    bool anySubscriber() const { return !m_subs.empty(); }
    size_t subscribers() const { return m_subs.size(); }
    size_t areas() const { return m_areas.size(); }
    bool pending() const { return m_changed; }

    // call(event) -> false to stop there (the Lua state is gone); it may call any function
    // above. A change made meanwhile is told by the next deliver().
    template <typename Call> void deliver(Call call) {
        if (m_delivering) return;
        m_delivering = true;
        m_changed = false;
        std::vector<Event> events;
        for (const Sub &s : m_subs) plan(s, events);
        for (const Event &e : events)
            if (take(e) && !call(e)) break;
        m_delivering = false;
    }

  private:
    struct Sub {
        int id;
        uint32_t version;
        bool all;
        std::vector<uint32_t> filter; // sorted
        std::vector<Area> told;
        bool wants(uint32_t spell) const { return all || std::binary_search(filter.begin(), filter.end(), spell); }
    };

    static bool has(const std::vector<Area> &v, uint32_t serial) {
        for (const Area &a : v)
            if (a.serial == serial) return true;
        return false;
    }
    Sub *find(int id) {
        for (Sub &s : m_subs)
            if (s.id == id) return &s;
        return nullptr;
    }
    void plan(const Sub &s, std::vector<Event> &out) const {
        for (const Area &a : s.told)
            if (!s.wants(a.spell) || !has(m_areas, a.serial)) out.push_back(Event{s.id, s.version, false, a});
        for (const Area &a : m_areas)
            if (s.wants(a.spell) && !has(s.told, a.serial)) out.push_back(Event{s.id, s.version, true, a});
    }
    // The subscriber still there, with the same filter: the event counts as told from now on.
    bool take(const Event &e) {
        Sub *s = find(e.sub);
        if (!s || s->version != e.version) return false;
        if (e.add) {
            s->told.push_back(e.area);
            return true;
        }
        for (size_t i = 0; i < s->told.size(); i++)
            if (s->told[i].serial == e.area.serial) {
                s->told.erase(s->told.begin() + (ptrdiff_t)i);
                return true;
            }
        return false;
    }

    std::vector<Sub> m_subs;
    std::vector<Area> m_areas;
    int m_last_id = 0;
    uint32_t m_serial = 0;
    bool m_changed = false, m_delivering = false;
};

} // namespace areacb
