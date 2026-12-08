// Test for world boss lockouts (src/modules/worldboss_core.h): the server's messages, the
// weekly reset (default, learned from raid saves), lock expiry and the file.
#include <stdio.h>
#include <time.h>

#include "../src/modules/worldboss_core.h"

using namespace worldboss;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-72s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

// Unix time of a UTC date (days from civil, no time zone involved).
static int64_t utc(int y, int mo, int d, int h, int mi = 0, int s = 0) {
    y -= mo <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + doe - 719468;
    return days * DAY + h * 3600 + mi * 60 + s;
}

static void testParse() {
    printf("messages\n");
    Parsed p = parse("You are now locked out of Emeriss until the next weekly reset.");
    check("kill message: NOW, Emeriss", p.kind == NOW && p.boss == "Emeriss");
    p = parse("You are already locked out of Lord Kazzak until the next weekly reset.");
    check("already message: ALREADY, Lord Kazzak", p.kind == ALREADY && p.boss == "Lord Kazzak");
    p = parse("You are now locked out of Dark Reaver of Karazhan until the next weekly reset.");
    check("long name with 'of' inside", p.kind == NOW && p.boss == "Dark Reaver of Karazhan");
    const char *bosses[] = {"Azuregos", "Lethon", "Ysondre", "Taerar", "Concavius", "Some New Boss"};
    bool all = true;
    for (const char *b : bosses) {
        std::string m = std::string("You are now locked out of ") + b + " until the next weekly reset.";
        Parsed q = parse(m.c_str());
        all &= q.kind == NOW && q.boss == b;
    }
    check("any boss name is taken from the message", all);
    p = parse("  You are now locked out of Azuregos until the next weekly reset  \r\n");
    check("no full stop, spaces and line end around", p.kind == NOW && p.boss == "Azuregos");
    p = parse("You are now locked out of  Taerar  until the next weekly reset.");
    check("spaces around the name trimmed", p.kind == NOW && p.boss == "Taerar");
    p = parse("You are now locked out of Emeriss until the next weekly reset!");
    check("'!' instead of '.'", p.kind == NOW && p.boss == "Emeriss");

    check("nullptr", parse(nullptr).kind == NONE);
    check("empty", parse("").kind == NONE);
    check("other system message", parse("You are now saved to this instance").kind == NONE);
    check("no boss name", parse("You are now locked out of  until the next weekly reset.").kind == NONE);
    check("no tail", parse("You are now locked out of Emeriss.").kind == NONE);
    check("prefix only", parse("You are now locked out of ").kind == NONE);
    check("other tail", parse("You are now locked out of Emeriss until tomorrow.").kind == NONE);
    check("lower case start (not the server's text)",
          parse("you are now locked out of Emeriss until the next weekly reset.").kind == NONE);
    check("player chat quoting it mid-line",
          parse("lol: You are now locked out of Emeriss until the next weekly reset.").kind == NONE);
    check("tab in the name", parse("You are now locked out of Em\teriss until the next weekly reset.").kind == NONE);
    std::string longName(NAME_MAX + 1, 'x');
    std::string m = "You are now locked out of " + longName + " until the next weekly reset.";
    check("name longer than 64", parse(m.c_str()).kind == NONE);
}

static void testSchedule() {
    printf("weekly reset\n");
    time_t d = (time_t)DEFAULT_RESET;
    struct tm *tm = gmtime(&d);
    check("default: a Wednesday, 02:00:00 UTC", tm && tm->tm_wday == 3 && tm->tm_hour == 2 && tm->tm_min == 0 &&
                                                  tm->tm_sec == 0);
    check("default: Wed 2 Dec 2026 (MC and BWL saves ended then)", DEFAULT_RESET == utc(2026, 12, 2, 2));
    Schedule s;
    check("kill 3 Dec 20:00 UTC -> Wed 9 Dec 02:00 UTC", s.next(utc(2026, 12, 3, 20)) == utc(2026, 12, 9, 2));
    check("kill Tue 8 Dec 23:59 -> Wed 9 Dec 02:00", s.next(utc(2026, 12, 8, 23, 59)) == utc(2026, 12, 9, 2));
    check("one second before the reset -> that reset", s.next(utc(2026, 12, 9, 1, 59, 59)) == utc(2026, 12, 9, 2));
    check("at the reset -> the next week's", s.next(utc(2026, 12, 9, 2)) == utc(2026, 12, 16, 2));
    check("Wed 9 Dec 01:00 (before 02:00) -> same day", s.next(utc(2026, 12, 9, 1)) == utc(2026, 12, 9, 2));
    check("far past (before the anchor): still a Wednesday 02:00", s.next(utc(2025, 3, 1, 12)) == utc(2025, 3, 5, 2));
    check("far future: still a Wednesday 02:00", s.next(utc(2030, 7, 4, 12)) == utc(2030, 7, 10, 2));
    check("before 1970 (floor division)", s.next(-1) == utc(1970, 1, 7, 2) && s.next(-WEEK) == utc(1969, 12, 31, 2));

    // From the recordings: Fri 4 Dec 00:36:07 UTC, Molten Core 437032 s left (02:59:59 CET).
    Schedule r;
    bool ch = r.learn(utc(2026, 12, 4, 0, 36, 7), 437032);
    check("7-day save of the recording: same reset, source now 'raid'",
          ch && r.source == SRC_WEEKLY && r.next(utc(2026, 12, 4, 1)) == utc(2026, 12, 9, 2));
    check("seen again: no change", !r.learn(utc(2026, 12, 4, 0, 40, 0), 437032 - 233));
    // Ruins of Ahn'Qiraj, 1483 s left at 01:35:15 UTC (recording of 4 Dec): ends 02:00 UTC, the same hour.
    Schedule z;
    check("short save ending at 02:00: no change", !z.learn(utc(2026, 12, 4, 1, 35, 15), 1483) &&
                                                     z.source == SRC_DEFAULT);
    // Another weekly reset (a server moving its reset to Saturday 05:00).
    Schedule t;
    check("7-day save ending Sat 05:00 -> learned", t.learn(utc(2026, 12, 6, 12), utc(2026, 12, 12, 5) - utc(2026, 12, 6, 12) - 1));
    check("  next reset is Sat 05:00", t.next(utc(2026, 12, 6, 12)) == utc(2026, 12, 12, 5) &&
                                         t.next(utc(2026, 12, 12, 5)) == utc(2026, 12, 19, 5));
    // A summer time shift: a 5-day save ending at 01:00 UTC moves the hour only.
    Schedule h;
    check("5-day save ending at 01:00 -> hour learned", h.learn(utc(2026, 6, 1, 12), utc(2026, 6, 4, 1) - utc(2026, 6, 1, 12)) &&
                                                         h.source == SRC_HOUR);
    check("  still Wednesday, at 01:00", h.next(utc(2026, 6, 5, 12)) == utc(2026, 6, 10, 1));
    Schedule o;
    check("short save ending at 10:00 (another kind of reset): ignored", !o.learn(utc(2026, 12, 4, 0), 10 * 3600) &&
                                                                          o.anchor == DEFAULT_RESET);
    check("0 or negative seconds left: ignored", !o.learn(utc(2026, 12, 4, 0), 0) && !o.learn(utc(2026, 12, 4, 0), -5));
    check("more than a week left: ignored", !o.learn(utc(2026, 12, 4, 0), WEEK + 7200));
    check("5 days left exactly (a fresh 5-day save): not taken as weekly", !o.learn(utc(2026, 12, 4, 2), 5 * DAY) &&
                                                                           o.source == SRC_DEFAULT);
}

static void testStore() {
    printf("locks\n");
    Store st;
    const std::string R = "N'Zoth", A = "Duciel", B = "Hapto";
    int64_t kill = utc(2026, 12, 3, 20, 15); // the evening after a reset day
    check("kill: added", st.record(R, A, parse("You are now locked out of Emeriss until the next weekly reset."), kill) == ADDED);
    check("  ends Wed 9 Dec 02:00 UTC", st.ends(st.locks[0]) == utc(2026, 12, 9, 2) && st.locks[0].killed);
    check("already, same boss: known", st.record(R, A, parse("You are already locked out of Emeriss until the next weekly reset."), kill + 600) == KNOWN);
    check("  the kill time is kept", st.locks.size() == 1 && st.locks[0].since == kill);
    check("already, unknown boss: added (seen)",
          st.record(R, A, parse("You are already locked out of Lord Kazzak until the next weekly reset."), kill + 60) == ADDED &&
              !st.locks.back().killed);
    check("kill of a known boss: updated, now killed",
          st.record(R, A, parse("You are now locked out of lord kazzak until the next weekly reset."), kill + 120) == UPDATED &&
              st.locks.back().killed && st.locks.back().since == kill + 120);
    check("another character: its own lock",
          st.record(R, B, parse("You are now locked out of Emeriss until the next weekly reset."), kill) == ADDED);
    check("another realm: its own lock",
          st.record("C'Thun", A, parse("You are now locked out of Emeriss until the next weekly reset."), kill) == ADDED);
    check("not a lockout message: ignored", st.record(R, A, parse("Hello"), kill) == IGNORED);
    check("no realm or character: ignored",
          st.record("", A, parse("You are now locked out of Taerar until the next weekly reset."), kill) == IGNORED &&
              st.record(R, "", parse("You are now locked out of Taerar until the next weekly reset."), kill) == IGNORED);

    auto v = st.active(R, A, kill + 3600);
    check("Duciel on N'Zoth: 2 locks", v.size() == 2);
    check("  same end: sorted by name (Emeriss, Lord Kazzak)", v.size() == 2 && v[0]->boss == "Emeriss" && v[1]->boss == "Lord Kazzak");
    check("still running one second before the reset", st.active(R, A, utc(2026, 12, 9, 1, 59, 59)).size() == 2);
    check("gone at the reset", st.active(R, A, utc(2026, 12, 9, 2)).empty());
    check("character name compared without case", st.active("n'zoth", "duciel", kill + 3600).size() == 2);

    // After the reset: an "already" message for an old lock starts a new one.
    int64_t next = utc(2026, 12, 9, 12);
    check("after the reset, already: added again",
          st.record(R, A, parse("You are already locked out of Emeriss until the next weekly reset."), next) == ADDED);
    check("  the ended locks were dropped", st.find(R, A, "Lord Kazzak") == nullptr && st.find(R, B, "Emeriss") == nullptr);
    check("  ends Wed 16 Dec 02:00", st.ends(*st.find(R, A, "Emeriss")) == utc(2026, 12, 16, 2));
    check("purge leaves running locks", st.purge(next) == 0 && st.locks.size() == 1);

    // Learning a schedule changes when the realm's locks end.
    Store s2;
    s2.record(R, A, parse("You are now locked out of Azuregos until the next weekly reset."), utc(2026, 12, 6, 12));
    check("learn: Saturday 05:00 weekly save on N'Zoth",
          s2.learn(R, utc(2026, 12, 6, 12), utc(2026, 12, 12, 5) - utc(2026, 12, 6, 12)));
    check("  the lock now ends Sat 12 Dec 05:00", s2.ends(s2.locks[0]) == utc(2026, 12, 12, 5));
    check("  other realms keep the default", s2.schedule("C'Thun").anchor == DEFAULT_RESET);
    check("  no realm: nothing learned", !s2.learn("", utc(2026, 12, 4, 12), 6 * DAY));

    Store s3;
    s3.record(R, A, parse("You are now locked out of Azuregos until the next weekly reset."), kill);
    s3.record(R, A, parse("You are now locked out of Taerar until the next weekly reset."), kill);
    s3.record(R, B, parse("You are now locked out of Taerar until the next weekly reset."), kill);
    check("remove one boss", s3.remove(R, A, "taerar") && s3.active(R, A, kill).size() == 1);
    check("remove an unknown boss: false", !s3.remove(R, A, "Ysondre"));
    check("remove all of a character", s3.remove(R, A, "") && s3.active(R, A, kill).empty() &&
                                           s3.active(R, B, kill).size() == 1);
}

static void testFile() {
    printf("file\n");
    Store st;
    const std::string R = "N'Zoth";
    int64_t kill = utc(2026, 12, 3, 20, 15);
    st.record(R, "Duciel", parse("You are now locked out of Dark Reaver of Karazhan until the next weekly reset."), kill);
    st.record(R, "Duciel", parse("You are already locked out of Lord Kazzak until the next weekly reset."), kill + 5);
    st.record("Sun Reach", "Ewiel", parse("You are now locked out of Concavius until the next weekly reset."), kill);
    st.learn(R, utc(2026, 12, 4, 0, 36, 7), 437032);
    std::string text = st.serialize();
    Store back;
    int n = back.load(text.c_str());
    check("round trip: 3 locks and 1 schedule read", n == 4 && back.locks.size() == 3 && back.schedules.size() == 1);
    bool same = back.locks.size() == st.locks.size();
    for (size_t i = 0; same && i < st.locks.size(); i++) {
        const Lock &a = st.locks[i], &b = back.locks[i];
        same = a.realm == b.realm && a.character == b.character && a.boss == b.boss && a.since == b.since &&
               a.killed == b.killed;
    }
    check("  same locks (names with spaces and apostrophes, kill / seen)", same);
    check("  same schedule", back.schedule(R).anchor == st.schedule(R).anchor && back.schedule(R).source == SRC_WEEKLY);
    check("  serialized again: same text", back.serialize() == text);

    std::string crlf;
    for (char c : text) {
        if (c == '\n') crlf += '\r';
        crlf += c;
    }
    Store c;
    check("CRLF line ends", c.load(crlf.c_str()) == 4 && c.locks[0].boss == "Dark Reaver of Karazhan");

    Store bad;
    int read = bad.load("# comment\n"
                        "lock\tN'Zoth\tDuciel\tEmeriss\tnot-a-number\tkill\n"
                        "lock\tN'Zoth\tDuciel\t\t1796000000\tkill\n"
                        "lock\tN'Zoth\tDuciel\tEmeriss\n"
                        "reset\tN'Zoth\tx\traid\n"
                        "something else\n"
                        "\n"
                        "lock\tN'Zoth\tDuciel\tTaerar\t1796000000\tseen\n"
                        "reset\tN'Zoth\t1796176800\thour");
    check("broken lines skipped, good ones read (no final line end)",
          read == 2 && bad.locks.size() == 1 && bad.locks[0].boss == "Taerar" && !bad.locks[0].killed &&
              bad.schedule("N'Zoth").source == SRC_HOUR);
    Store empty;
    check("empty file / nullptr", empty.load("") == 0 && empty.load(nullptr) == 0);
}

int main() {
    printf("test_worldboss\n");
    testParse();
    testSchedule();
    testStore();
    testFile();
    printf(g_failures ? "FAILED (%d)\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
