// Test for the network message journal (src/modules/netlog_core.h) and the crash-safe
// text writer (src/modules/crashsafe_text.h).
#include <stdio.h>
#include <string.h>

#include "../src/modules/netlog_core.h"

using namespace netlog;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static Ring g_r;
static char g_buf[256 * 1024];

constexpr int64_t F = 1000000; // ticks per second in these tests: 1 tick = 1 us
static int64_t ms(int64_t v) { return v * 1000; }

static void recv(int64_t t, uint16_t op, uint32_t size = 6, const uint8_t *d = nullptr, uint32_t n = 0) {
    g_r.add(t, op, size, 0, d, n);
}
static void send(int64_t t, uint16_t op, uint32_t size = 6) { g_r.add(t, op, size, F_SEND, nullptr, 0); }

static const char *verdict(int64_t now) {
    crashsafe::Text t(g_buf, sizeof g_buf);
    Clock c{now, F, 12 * 3600000};
    formatVerdict(t, g_r.keys, c, "", true);
    return g_buf;
}

int main() {
    printf("test_netlog\n");

    // --- Text
    {
        char b[64];
        crashsafe::Text t(b, sizeof b);
        t.hex(0x4D, 3), t.c(' '), t.hex(0xC0000005), t.c(' '), t.dec(0), t.c(' '), t.sdec(-42), t.c(' '), t.tenths(-5);
        t.c(' '), t.tenths(27123), t.c(' '), t.dec(7, 3, '0');
        check("hex, dec, tenths", strcmp(b, "04D C0000005 0 -42 -0.5 2712.3 007") == 0);
        char s[8];
        crashsafe::Text u(s, sizeof s);
        u.s("0123456789");
        check("cut at the buffer's end, terminated, full set", strcmp(s, "0123456") == 0 && u.full && u.n == 7);
        crashsafe::Date d = crashsafe::dateOf(1796819696); // 2026-12-09 12:34:56 UTC
        check("date of a Unix time", d.year == 2026 && d.month == 12 && d.day == 9 && d.hour == 12 && d.min == 34 &&
                                         d.sec == 56);
        d = crashsafe::dateOf(951782400); // 2000-02-29
        check("leap day", d.year == 2000 && d.month == 2 && d.day == 29);
        char c[32];
        crashsafe::Text v(c, sizeof c);
        crashsafe::putClock(v, -1500);
        check("clock wraps before midnight", strcmp(c, "23:59:58.500") == 0);
    }

    // --- The 4 Dec kick: login, then SMSG_LOGOUT_COMPLETE 2.7 s later, no logout request
    g_r.clear();
    send(ms(1000), CMSG_PLAYER_LOGIN, 12);
    for (int i = 0; i < 40; i++) recv(ms(1100) + i * 1000, 0x0A9, 300);
    recv(ms(3700), SMSG_LOGOUT_COMPLETE, 2);
    const char *v = verdict(ms(3710));
    check("kick: no logout request", strstr(v, "CMSG_LOGOUT_REQUEST (0x04B) sent: no") != nullptr);
    check("kick: no logout response", strstr(v, "SMSG_LOGOUT_RESPONSE (0x04C) received: no") != nullptr);
    check("kick: logged out by the server", strstr(v, "so: logged out by the server") != nullptr);
    check("kick: 2.7 s after the login", strstr(v, "; 2.7 s after CMSG_PLAYER_LOGIN") != nullptr);

    // --- A normal logout: request, response (accepted, after the wait), complete
    send(ms(10000), CMSG_LOGOUT_REQUEST, 6);
    uint8_t resp[5] = {0, 0, 0, 0, 0};
    recv(ms(10050), SMSG_LOGOUT_RESPONSE, 7, resp, 5);
    recv(ms(30050), SMSG_LOGOUT_COMPLETE, 2);
    v = verdict(ms(30060));
    check("logout: request seen", strstr(v, "CMSG_LOGOUT_REQUEST (0x04B) sent: 20.0 s ago") != nullptr);
    check("logout: response decoded", strstr(v, "reason 0 (accepted), after the wait") != nullptr);
    check("logout: order 0x04C then 0x04D", strstr(v, "order: 0x04C, then 0x04D") != nullptr);
    check("logout: asked by this client", strstr(v, "so: logout asked by this client") != nullptr);

    // --- 0x04D before 0x04C, after a new login (the old request no longer counts)
    send(ms(40000), CMSG_PLAYER_LOGIN, 12);
    recv(ms(42000), SMSG_LOGOUT_COMPLETE, 2);
    uint8_t refused[5] = {1, 0, 0, 0, 1};
    recv(ms(42001), SMSG_LOGOUT_RESPONSE, 7, refused, 5);
    v = verdict(ms(42010));
    check("relogin: the old request is not counted", strstr(v, "sent: no, not since the login") != nullptr);
    check("0x04D before 0x04C noticed", strstr(v, "order: 0x04D came BEFORE 0x04C") != nullptr);
    check("refused response decoded", strstr(v, "reason 1 (refused), instant") != nullptr);

    // --- Disconnect: no 0x04D since the login
    send(ms(50000), CMSG_PLAYER_LOGIN, 12);
    v = verdict(ms(51000));
    check("disconnect: no SMSG_LOGOUT_COMPLETE", strstr(v, "so: left the world without SMSG_LOGOUT_COMPLETE") != nullptr);

    // --- 10 Dec: a logout with the 20 s wait. The client closes its "logging out" popup when
    // 0x04D arrives, which sends CMSG_LOGOUT_CANCEL 0.5 ms after it: too late, the logout was asked.
    uint8_t wait[5] = {0, 0, 0, 0, 0};
    g_r.clear();
    send(ms(1000), CMSG_PLAYER_LOGIN, 12);
    send(ms(100000), CMSG_LOGOUT_REQUEST, 4);
    recv(ms(100044), SMSG_LOGOUT_RESPONSE, 7, wait, 5);
    recv(ms(119682), SMSG_LOGOUT_COMPLETE, 2);
    send(ms(119682) + 500, CMSG_LOGOUT_CANCEL, 4);
    v = verdict(ms(120000));
    check("late cancel: kept apart", g_r.keys.logout_cancel == 0 && g_r.keys.cancel_late == ms(119682) + 500);
    check("late cancel: asked by this client", strstr(v, "so: logout asked by this client; ") != nullptr);
    check("late cancel: named on the request line", strstr(v, "(CMSG_LOGOUT_CANCEL after 0x04D: the client closing") != nullptr);
    check("late cancel: not a server logout", strstr(v, "logged out by the server") == nullptr);

    // --- 10 Dec 11:01: cancelled once in the popup (acknowledged), asked again, popup closes at 0x04D
    g_r.clear();
    send(ms(1000), CMSG_PLAYER_LOGIN, 12);
    send(ms(100000), CMSG_LOGOUT_REQUEST, 4);
    recv(ms(100072), SMSG_LOGOUT_RESPONSE, 7, wait, 5);
    send(ms(100608), CMSG_LOGOUT_CANCEL, 4);
    recv(ms(100687), SMSG_LOGOUT_CANCEL_ACK, 2);
    send(ms(101527), CMSG_LOGOUT_REQUEST, 4);
    recv(ms(101634), SMSG_LOGOUT_RESPONSE, 7, wait, 5);
    recv(ms(120989), SMSG_LOGOUT_COMPLETE, 2);
    send(ms(120989) + 200, CMSG_LOGOUT_CANCEL, 4);
    v = verdict(ms(121063));
    check("cancel, ask again: asked by this client", strstr(v, "so: logout asked by this client") != nullptr);
    check("cancel, ask again: the old cancel is not shown", strstr(v, "(then CMSG_LOGOUT_CANCEL") == nullptr);

    // --- Request accepted, cancel acknowledged by 0x04F, then 0x04D anyway: the server's doing
    g_r.clear();
    send(ms(1000), CMSG_PLAYER_LOGIN, 12);
    send(ms(100000), CMSG_LOGOUT_REQUEST, 4);
    recv(ms(100050), SMSG_LOGOUT_RESPONSE, 7, wait, 5);
    send(ms(105000), CMSG_LOGOUT_CANCEL, 4);
    recv(ms(105080), SMSG_LOGOUT_CANCEL_ACK, 2);
    recv(ms(120050), SMSG_LOGOUT_COMPLETE, 2);
    v = verdict(ms(120100));
    check("acknowledged cancel: request line",
          strstr(v, "(then CMSG_LOGOUT_CANCEL 15.1 s ago, acknowledged by SMSG_LOGOUT_CANCEL_ACK)") != nullptr);
    check("acknowledged cancel: logged out by the server",
          strstr(v, "so: logged out by the server: it acknowledged this client's CMSG_LOGOUT_CANCEL") != nullptr);

    // --- The same without 0x04F: unclear, the server is not blamed
    g_r.clear();
    send(ms(1000), CMSG_PLAYER_LOGIN, 12);
    send(ms(100000), CMSG_LOGOUT_REQUEST, 4);
    recv(ms(100050), SMSG_LOGOUT_RESPONSE, 7, wait, 5);
    send(ms(105000), CMSG_LOGOUT_CANCEL, 4);
    recv(ms(120050), SMSG_LOGOUT_COMPLETE, 2);
    v = verdict(ms(120100));
    check("unacknowledged cancel: request line", strstr(v, "15.1 s ago, no SMSG_LOGOUT_CANCEL_ACK)") != nullptr);
    check("unacknowledged cancel: unclear", strstr(v, "so: unclear: this client asked, then cancelled") != nullptr);

    // --- An 0x04F from an earlier cancel does not acknowledge a later one
    g_r.clear();
    send(ms(1000), CMSG_PLAYER_LOGIN, 12);
    send(ms(2000), CMSG_LOGOUT_REQUEST, 4);
    send(ms(2500), CMSG_LOGOUT_CANCEL, 4);
    recv(ms(2580), SMSG_LOGOUT_CANCEL_ACK, 2);
    send(ms(100000), CMSG_LOGOUT_REQUEST, 4);
    recv(ms(100050), SMSG_LOGOUT_RESPONSE, 7, wait, 5);
    send(ms(105000), CMSG_LOGOUT_CANCEL, 4);
    recv(ms(120050), SMSG_LOGOUT_COMPLETE, 2);
    v = verdict(ms(120100));
    check("old 0x04F: still unclear", strstr(v, "so: unclear: this client asked, then cancelled") != nullptr);

    // --- Request refused, then 0x04D anyway: unclear
    g_r.clear();
    send(ms(1000), CMSG_PLAYER_LOGIN, 12);
    send(ms(100000), CMSG_LOGOUT_REQUEST, 4);
    recv(ms(100050), SMSG_LOGOUT_RESPONSE, 7, refused, 5);
    recv(ms(101000), SMSG_LOGOUT_COMPLETE, 2);
    v = verdict(ms(101100));
    check("refused, then 0x04D: unclear", strstr(v, "so: unclear: the server refused this client's logout") != nullptr);

    // --- Request accepted, cancel, then the world left without 0x04D (game closed): a disconnect
    g_r.clear();
    send(ms(1000), CMSG_PLAYER_LOGIN, 12);
    send(ms(100000), CMSG_LOGOUT_REQUEST, 4);
    recv(ms(100032), SMSG_LOGOUT_RESPONSE, 7, wait, 5);
    send(ms(101320), CMSG_LOGOUT_CANCEL, 4);
    v = verdict(ms(101545));
    check("cancel, no 0x04D: disconnect", strstr(v, "so: left the world without SMSG_LOGOUT_COMPLETE") != nullptr);
    check("cancel, no 0x04D: cancel shown", strstr(v, "(then CMSG_LOGOUT_CANCEL 0.2 s ago, no SMSG_LOGOUT_CANCEL_ACK)") != nullptr);

    // --- 1.2: the game closed (quit, Alt-F4), from the journal of 13 Dec 2026 21:49:57 (process
    // 11880): logged in 747.7 s before, no logout, the last messages movement updates, then
    // CMSG_CANCEL_TRADE (0x11C, 4 B) sent 72.4 ms before the world was left.
    g_r.clear();
    send(ms(1000), CMSG_PLAYER_LOGIN, 12);
    recv(ms(743700), 0x0DA, 35);
    recv(ms(743700), 0x0EE, 35);
    recv(ms(748577), 0x0BC, 35);
    recv(ms(748577), 0x0DA, 35);
    for (int i = 0; i < 5; i++) recv(ms(748578), 0x172, 10);
    send(ms(748627), CMSG_CANCEL_TRADE, 4);
    v = verdict(ms(748700));
    check("game closed: 0x11C last, no logout", strstr(v, "so: game closed by this client (no logout)\n") != nullptr);
    check("game closed: last message sent shown",
          strstr(v, "last message sent: CMSG_CANCEL_TRADE (0x11C) 73.0 ms ago\n") != nullptr);
    // 12 Dec 2026 19:51:43: the longest gap seen, 236.8 ms.
    g_r.clear();
    send(ms(1000), CMSG_PLAYER_LOGIN, 12);
    recv(ms(5000), 0x1F6, 44);
    recv(ms(5040), 0x0C9, 35);
    send(ms(5064), CMSG_CANCEL_TRADE, 4);
    v = verdict(ms(5301));
    check("game closed, 0x11C 237 ms before", strstr(v, "so: game closed by this client (no logout)") != nullptr);
    // Messages received after the 0x11C (12 Dec 2026 00:03:45 had none, but they may come): still closed.
    recv(ms(5200), 0x0DD, 62);
    v = verdict(ms(5301));
    check("game closed, a message received after 0x11C", strstr(v, "so: game closed by this client") != nullptr);
    // 0x11C long before the end (a trade cancelled in the game, then a disconnect): disconnect.
    v = verdict(ms(9000));
    check("0x11C 3.9 s before: disconnect?", strstr(v, "so: left the world without SMSG_LOGOUT_COMPLETE (disconnect?)") != nullptr);
    // Another message sent after the 0x11C: disconnect.
    send(ms(5250), 0x0EE, 35);
    v = verdict(ms(5301));
    check("last send a heartbeat: disconnect?", strstr(v, "(disconnect?)") != nullptr);
    check("disconnect: last message sent shown", strstr(v, "last message sent: MSG_MOVE_HEARTBEAT (0x0EE) 51.0 ms ago") != nullptr);
    // The game closed during the 20 s logout wait (asked, no 0x04D): not "no logout", disconnect? as before.
    g_r.clear();
    send(ms(1000), CMSG_PLAYER_LOGIN, 12);
    send(ms(100000), CMSG_LOGOUT_REQUEST, 4);
    recv(ms(100032), SMSG_LOGOUT_RESPONSE, 7, wait, 5);
    send(ms(105000), CMSG_CANCEL_TRADE, 4);
    v = verdict(ms(105050));
    check("closed while logging out: disconnect?", strstr(v, "(disconnect?)") != nullptr);
    // A logout with the wait ends with 0x11C too (13 Dec 2026 22:19:17): still the client's logout.
    g_r.clear();
    send(ms(1000), CMSG_PLAYER_LOGIN, 12);
    send(ms(100000), CMSG_LOGOUT_REQUEST, 4);
    recv(ms(100032), SMSG_LOGOUT_RESPONSE, 7, wait, 5);
    recv(ms(120032), SMSG_LOGOUT_COMPLETE, 2);
    send(ms(120042), CMSG_CANCEL_TRADE, 4);
    v = verdict(ms(120112));
    check("logout, then 0x11C: asked by this client", strstr(v, "so: logout asked by this client") != nullptr);
    check("logout: no last-message line", strstr(v, "last message sent") == nullptr);

    // --- A server logout followed by a cancel (no request): still the server's
    g_r.clear();
    send(ms(1000), CMSG_PLAYER_LOGIN, 12);
    recv(ms(3700), SMSG_LOGOUT_COMPLETE, 2);
    send(ms(3701), CMSG_LOGOUT_CANCEL, 4);
    v = verdict(ms(3710));
    check("kick, then cancel: logged out by the server", strstr(v, "so: logged out by the server: this client did not ask") != nullptr);

    // --- A new request after a logout: a cancel then counts again (not late)
    send(ms(10000), CMSG_PLAYER_LOGIN, 12);
    send(ms(20000), CMSG_LOGOUT_REQUEST, 4);
    send(ms(21000), CMSG_LOGOUT_CANCEL, 4);
    check("cancel after a new request is not late", g_r.keys.logout_cancel == ms(21000));

    // --- Dropped messages (replay) do not count as the client's
    g_r.clear();
    send(ms(1000), CMSG_PLAYER_LOGIN, 12);
    g_r.add(ms(2000), SMSG_LOGOUT_COMPLETE, 2, F_DROPPED, nullptr, 0);
    check("dropped 0x04D ignored", g_r.keys.logout_complete == 0);
    g_r.add(ms(2001), SMSG_LOGOUT_COMPLETE, 2, F_NESTED, nullptr, 0);
    check("nested 0x04D ignored", g_r.keys.logout_complete == 0);

    // --- Lines: runs folded, data shown, flags, relative times
    g_r.clear();
    send(ms(1000), CMSG_PLAYER_LOGIN, 12);
    for (int i = 0; i < 37; i++) recv(ms(1100) + i * 1000, 0x0A9, 100);
    uint8_t map[4] = {0x45, 0, 0, 0};
    recv(ms(1200), 0x03E, 22, map, 4);
    recv(ms(1201), 0x03E, 22, map, 4);
    g_r.add(ms(1300), 0x0DD, 40, F_DROPPED, nullptr, 0);
    g_r.add(ms(1301), 0x12E, 10, F_SEND | F_BLOCKED, nullptr, 0);
    recv(ms(1400), 0x777, 9);
    {
        crashsafe::Text t(g_buf, sizeof g_buf);
        Clock c{ms(2000), F, 12 * 3600000};
        uint32_t n = formatEntries(t, g_r, 0, g_r.count, c, 0, "");
        check("every message written", n == 43);
        check("login line", strstr(g_buf, "11:59:59.000     -1000.0 ms  -> CMSG_PLAYER_LOGIN (0x03D)  12 B\n") != nullptr);
        check("run folded", strstr(g_buf, "<- SMSG_UPDATE_OBJECT (0x0A9)  x37 in 36.0 ms, 3700 B\n") != nullptr);
        check("data messages not folded, bytes shown",
              strstr(g_buf, "<- SMSG_NEW_WORLD (0x03E)  22 B  data 45 00 00 00\n11:59:59.201") != nullptr);
        check("dropped flag", strstr(g_buf, "SMSG_MONSTER_MOVE (0x0DD)  40 B  [replay: live message dropped]") != nullptr);
        check("blocked flag", strstr(g_buf, "-> CMSG_CAST_SPELL (0x12E)  10 B  [replay: not sent]") != nullptr);
        check("unknown opcode in hex", strstr(g_buf, "<- 0x777  9 B") != nullptr);
        t = crashsafe::Text(g_buf, sizeof g_buf);
        formatEntries(t, g_r, 0, g_r.count, c, 2, "  ");
        check("line limit", strstr(g_buf, "  ... 5 more\n") != nullptr);
    }

    // --- Ring wrap: only the last N kept, keys survive
    g_r.clear();
    send(1, CMSG_LOGOUT_REQUEST, 6);
    for (uint32_t i = 0; i < N + 10; i++) recv(10 + i, (uint16_t)(0x100 + (i & 1)), 4);
    check("count goes on", g_r.count == N + 11);
    check("first kept index", g_r.first(0, g_r.count) == 11);
    check("key kept after the wrap", g_r.keys.logout_req == 1);
    {
        crashsafe::Text t(g_buf, sizeof g_buf);
        Clock c{20 + N, F, 0};
        check("wrapped ring writes N", formatEntries(t, g_r, 0, g_r.count, c) == N);
    }
    check("opcode names", strcmp(opName(0x04D), "SMSG_LOGOUT_COMPLETE") == 0 && opName(0x7FF) == nullptr);
    check("opcode names (1.2): 0x11C, MSG_MOVE_*", strcmp(opName(0x11C), "CMSG_CANCEL_TRADE") == 0 &&
                                                       strcmp(opName(0x0B5), "MSG_MOVE_START_FORWARD") == 0 &&
                                                       strcmp(opName(0x0DA), "MSG_MOVE_SET_FACING") == 0 &&
                                                       strcmp(opName(0x0ED), "MSG_MOVE_UNROOT") == 0);
    {
        int missing = 0;
        for (uint16_t o = 0x0B5; o <= 0x0EE; o++) missing += opName(o) == nullptr;
        check("0xB5-0xEE all named", missing == 0);
    }

    printf(g_failures ? "test_netlog: %d FAILED\n" : "test_netlog: all ok\n", g_failures);
    return g_failures ? 1 : 0;
}
