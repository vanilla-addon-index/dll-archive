// Text building without the C library (1.0.1): used by the crash report, which runs in the
// game's crash filter (no heap, no locale, no locks), and by the network journal, whose
// lines also go into that report. Tested by tests/test_netlog.cpp and tests/test_crashlog.cpp.
//
//   Text  a fixed buffer the caller owns; what does not fit is dropped (`full` set)
#pragma once

#include <stdint.h>

namespace crashsafe {

struct Text {
    char *p;
    uint32_t cap, n;
    bool full;

    Text(char *buf, uint32_t size) : p(buf), cap(size), n(0), full(false) {
        if (cap) p[0] = 0;
    }
    void c(char ch) {
        if (n + 1 < cap) p[n++] = ch, p[n] = 0;
        else full = true;
    }
    void s(const char *str) {
        if (!str) return;
        while (*str) c(*str++);
    }
    void sn(const char *str, uint32_t len) {
        for (uint32_t i = 0; i < len && str[i]; i++) c(str[i]);
    }
    // `digits` hexadecimal digits (upper case), more when the value needs them.
    void hex(uint32_t v, int digits = 8) {
        char t[8];
        int k = 0;
        do t[k++] = "0123456789ABCDEF"[v & 15], v >>= 4;
        while (v && k < 8);
        while (k < digits && k < 8) t[k++] = '0';
        while (k) c(t[--k]);
    }
    void dec(uint64_t v, int width = 0, char pad = ' ') {
        char t[20];
        int k = 0;
        do t[k++] = (char)('0' + v % 10), v /= 10;
        while (v && k < 20);
        for (int i = k; i < width; i++) c(pad);
        while (k) c(t[--k]);
    }
    void sdec(int64_t v) {
        if (v < 0) c('-'), v = -v;
        dec((uint64_t)v);
    }
    // A value in tenths, as "12.3" / "-0.5".
    void tenths(int64_t v) {
        if (v < 0) c('-'), v = -v;
        dec((uint64_t)(v / 10));
        c('.');
        c((char)('0' + v % 10));
    }
    // Spaces up to column `col` of the current line (at least one).
    void padTo(uint32_t col) {
        uint32_t start = n;
        while (start && p[start - 1] != '\n') start--;
        uint32_t at = n - start;
        do c(' '), at++;
        while (at < col);
    }
    void nl() { c('\n'); }
};

// Calendar date of a Unix time (UTC), without gmtime (days-from-civil inverse).
struct Date {
    int year, month, day, hour, min, sec;
};
inline Date dateOf(uint32_t unix_s) {
    Date d;
    uint32_t days = unix_s / 86400, rem = unix_s % 86400;
    d.hour = (int)(rem / 3600), d.min = (int)(rem / 60 % 60), d.sec = (int)(rem % 60);
    int64_t z = (int64_t)days + 719468;
    int64_t era = z / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    d.day = (int)(doy - (153 * mp + 2) / 5 + 1);
    d.month = (int)(mp < 10 ? mp + 3 : mp - 9);
    d.year = (int)(y + (d.month <= 2));
    return d;
}

// "2026-12-09 12:34:56"
inline void putDate(Text &t, const Date &d) {
    t.dec((uint64_t)d.year, 4, '0'), t.c('-'), t.dec((uint64_t)d.month, 2, '0'), t.c('-'), t.dec((uint64_t)d.day, 2, '0');
    t.c(' ');
    t.dec((uint64_t)d.hour, 2, '0'), t.c(':'), t.dec((uint64_t)d.min, 2, '0'), t.c(':'), t.dec((uint64_t)d.sec, 2, '0');
}

// "12:34:56.789" from milliseconds since midnight (wraps at 24 h).
inline void putClock(Text &t, int64_t ms_of_day) {
    const int64_t day = 86400000;
    ms_of_day %= day;
    if (ms_of_day < 0) ms_of_day += day;
    t.dec((uint64_t)(ms_of_day / 3600000), 2, '0'), t.c(':');
    t.dec((uint64_t)(ms_of_day / 60000 % 60), 2, '0'), t.c(':');
    t.dec((uint64_t)(ms_of_day / 1000 % 60), 2, '0'), t.c('.');
    t.dec((uint64_t)(ms_of_day % 1000), 3, '0');
}

} // namespace crashsafe
