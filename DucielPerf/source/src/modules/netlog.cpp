// Network message journal (netlog, 1.0.1). Format and rules: netlog_core.h.
//
// netrec.cpp's detours of NetClient::ProcessMessage (0x537AA0) and NetClient::Send
// (0x5379A0) put every message received and sent into a ring of the last 1024 (time,
// opcode, size, first payload bytes): one slot per message, no file, no lock. The
// journal is written out:
//   - when the client leaves the world (World_HandleLogoutCleanup 0x491180: logout,
//     logout by the server, disconnect): the messages since the last write, with what
//     the logout messages say (was CMSG_LOGOUT_REQUEST sent? SMSG_LOGOUT_RESPONSE before
//     SMSG_LOGOUT_COMPLETE?), to Logs\ducielperf_net.log, and one line to ducielperf_info.log;
//   - on /dperf netlog (DucielPerf_NetLog);
//   - in the crash report (crashlog.cpp, Logs\ducielperf_crash.log): the last 64.
// The hooks are netrec's (setting replay, on by default); with replay=0 there is no journal.
//
// Setting: netlog (default 1, live).
#include "netlog.h"

#include <stdio.h>
#include <string.h>
#include <windows.h>

#include "../core/core.h"
#include "../core/infolog.h"
#include "../core/lua.h"
#include "../core/timing.h"
#include "netlog_core.h"

namespace netlog {

volatile bool g_on;

namespace {

bool g_installed;
Ring g_ring;
uint32_t g_written; // ring count at the last write to the file
char g_path[MAX_PATH], g_old[MAX_PATH];
constexpr DWORD MAX_BYTES = 4u << 20; // then ducielperf_net.old.log
char g_buf[N * 128 + 4096];           // main thread only (world left, /dperf netlog)

Clock clockNow() {
    Clock c;
    c.now = timing::now();
    c.freq = timing::freq();
    SYSTEMTIME st;
    GetLocalTime(&st);
    c.ms_of_day = ((int64_t)st.wHour * 3600 + st.wMinute * 60 + st.wSecond) * 1000 + st.wMilliseconds;
    return c;
}

void append(const char *text, uint32_t n) {
    if (!g_path[0] || !n) return;
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (GetFileAttributesExA(g_path, GetFileExInfoStandard, &a) && (a.nFileSizeHigh || a.nFileSizeLow > MAX_BYTES))
        MoveFileExA(g_path, g_old, MOVEFILE_REPLACE_EXISTING);
    HANDLE f = CreateFileA(g_path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD w;
    WriteFile(f, text, n, &w, nullptr);
    CloseHandle(f);
}

// The messages since the last write, with a header and what the logout messages say.
// `why` names the moment. Writes the verdict ("so: ...") to `so` for the info log.
void writeJournal(const char *why, bool verdict, char *so, size_t so_n) {
    Clock c = clockNow();
    uint32_t to = g_ring.count, from = g_ring.first(g_written, to);
    crashsafe::Text t(g_buf, sizeof g_buf);
    SYSTEMTIME st;
    GetLocalTime(&st);
    char head[200];
    snprintf(head, sizeof head, "\n===== %04u-%02u-%02u %02u:%02u:%02u.%03u  %s (process %lu, ducielperf %s)\n", st.wYear,
             st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, why,
             (unsigned long)GetCurrentProcessId(), DP_VERSION);
    t.s(head);
    uint32_t verdict_at = t.n;
    formatVerdict(t, g_ring.keys, c, "  ", verdict);
    if (so && so_n) {
        so[0] = 0;
        const char *p = strstr(g_buf + verdict_at, "so: ");
        if (p) {
            p += 4;
            size_t k = 0;
            while (p[k] && p[k] != '\n' && k + 1 < so_n) so[k] = p[k], k++;
            so[k] = 0;
        }
    }
    t.s("  messages: "), t.dec(to - from), t.s(" since ");
    t.s(g_written ? "the last write" : "the game started");
    if (to - g_written > N) t.s(" (the "), t.dec(to - g_written - N), t.s(" before them are no longer in the journal)");
    t.s("; times relative to now, <- received, -> sent\n");
    formatEntries(t, g_ring, from, to, c, 0, "  ");
    if (t.full) t.s("\n  (cut: buffer full)\n");
    append(g_buf, t.n);
    g_written = to;
}

int __fastcall luaNetLog(lua_State L) {
    if (!g_installed) {
        lua::pushnil(L);
        lua::pushstring(L, "the network journal needs the replay hooks (replay=1 in ducielperf.cfg)");
        return 2;
    }
    if (!g_on) {
        lua::pushnil(L);
        lua::pushstring(L, "the network journal is off (netlog=0)");
        return 2;
    }
    uint32_t n = g_ring.count - g_ring.first(g_written, g_ring.count);
    char so[200];
    writeJournal("written on request (/dperf netlog)", false, so, sizeof so);
    char msg[300];
    snprintf(msg, sizeof msg, "%u messages written to Logs\\ducielperf_net.log", n);
    lua::pushstring(L, msg);
    return 1;
}

} // namespace

void install(bool hooks) {
    g_on = config_int("netlog", 1) != 0;
    g_ring.clear();
    char dir[MAX_PATH];
    DWORD n = GetModuleFileNameA(nullptr, dir, MAX_PATH);
    char *slash = n && n < MAX_PATH ? strrchr(dir, '\\') : nullptr;
    if (slash && (size_t)(slash - dir) + 40 < MAX_PATH) {
        slash[1] = 0;
        snprintf(g_path, sizeof g_path, "%sLogs\\ducielperf_net.log", dir);
        snprintf(g_old, sizeof g_old, "%sLogs\\ducielperf_net.old.log", dir);
    }
    g_installed = hooks;
    if (!hooks) {
        if (g_on) LOG("netlog: no network journal (it needs the replay hooks: replay=1)");
        return;
    }
    LOG("netlog: network journal %s (last %u messages; Logs\\ducielperf_net.log when the world is left)",
        g_on ? "on" : "off", N);
}

void onReceive(uint32_t msg, bool nested, bool dropped) {
    const uint8_t *s = (const uint8_t *)(uintptr_t)msg;
    const uint8_t *buf;
    uint32_t base, size, read;
    memcpy(&buf, s + 4, 4);
    memcpy(&base, s + 8, 4);
    memcpy(&size, s + 0x10, 4);
    memcpy(&read, s + 0x14, 4);
    if (!buf || read < base || read + 2 > size) return;
    const uint8_t *m = buf + (read - base);
    uint8_t flags = (uint8_t)((nested ? F_NESTED : 0) | (dropped ? F_DROPPED : 0));
    g_ring.add(timing::now(), (uint16_t)(m[0] | (m[1] << 8)), size - read, flags, m + 2, size - read - 2);
}

uint32_t sendOp(uint32_t store) {
    const uint8_t *s = (const uint8_t *)(uintptr_t)store;
    const uint8_t *buf;
    uint32_t size, op;
    memcpy(&buf, s + 4, 4);
    memcpy(&size, s + 0x10, 4);
    if (!buf || size < 4) return 0;
    memcpy(&op, buf, 4);
    return op;
}

void onSend(uint32_t store, bool blocked) {
    const uint8_t *s = (const uint8_t *)(uintptr_t)store;
    const uint8_t *buf;
    uint32_t size, op;
    memcpy(&buf, s + 4, 4);
    memcpy(&size, s + 0x10, 4);
    if (!buf || size < 4) return;
    memcpy(&op, buf, 4);
    g_ring.add(timing::now(), (uint16_t)op, size, (uint8_t)(F_SEND | (blocked ? F_BLOCKED : 0)), buf + 4, size - 4);
}

void onWorldLeft() {
    if (!g_installed || !g_on) return;
    char so[200];
    writeJournal("world left (logout, logout by the server or disconnect)", true, so, sizeof so);
    infolog::event("world left: %s (network journal: Logs\\ducielperf_net.log)", so);
}

void registerLua() { lua::registerFunction("DucielPerf_NetLog", &luaNetLog); }

int on() { return g_on; }
bool setOn(int v) {
    g_on = v != 0;
    return g_installed || v == 0;
}
int installed() { return g_installed; }

void formatForCrash(crashsafe::Text &t, uint32_t n) {
    if (!g_installed) {
        t.s("  (no network journal: it needs the replay hooks, replay=1)\n");
        return;
    }
    if (!g_on) {
        t.s("  (the network journal is off: netlog=0)\n");
        return;
    }
    Clock c;
    c.now = timing::now();
    c.freq = timing::freq();
    SYSTEMTIME st;
    GetLocalTime(&st);
    c.ms_of_day = ((int64_t)st.wHour * 3600 + st.wMinute * 60 + st.wSecond) * 1000 + st.wMilliseconds;
    formatVerdict(t, g_ring.keys, c, "  ", false);
    uint32_t to = g_ring.count, from = to > n ? to - n : 0;
    t.s("  the last "), t.dec(to - g_ring.first(from, to)), t.s(" messages (times relative to the crash):\n");
    formatEntries(t, g_ring, from, to, c, 0, "  ");
}

} // namespace netlog
