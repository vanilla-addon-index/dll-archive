// Test for the fork-join pool of m2anim_threads (src/modules/m2pool_core.h).
//
// Many "frames" with 0..600 items each, on 0, 1, 3 and 7 workers: every item must run
// exactly once per frame, no item may run after join() returned (a closed flag the item
// checks), small batches must see workers cancelled (main done before they woke) without
// any item lost, and the workers must run under the dispatching thread's x87 control
// word (0x027F, the client's; the host test starts at 0x037F).
#include <stdio.h>
#include <string.h>

#include "../src/modules/m2pool_core.h"

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-66s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static uint32_t g_seed = 11;
static uint32_t rnd(uint32_t n) {
    g_seed = g_seed * 1103515245u + 12345u;
    return n ? (g_seed >> 8) % n : 0;
}

struct Ctx {
    volatile LONG runs[1024];
    volatile LONG closed;
    volatile LONG lateRuns;
    volatile LONG badCw;
    uint16_t wantCw;
    volatile LONG work; // per item busy loop length
};

static void item(void *p, uint32_t i) {
    Ctx &c = *(Ctx *)p;
    if (c.closed) InterlockedIncrement(&c.lateRuns);
    if (m2pool::fpuCw() != c.wantCw) InterlockedIncrement(&c.badCw);
    volatile uint32_t x = i;
    for (LONG k = 0; k < c.work; k++) x = x * 2654435761u + 1;
    InterlockedIncrement(&c.runs[i]);
}

static void runCase(int workers, int frames, uint32_t maxItems, LONG work) {
    static Ctx c;
    memset((void *)&c, 0, sizeof c);
    c.work = work;
    m2pool::Pool pool;
    int started = pool.start(workers);
    char buf[128];
    snprintf(buf, sizeof buf, "%d workers started", workers);
    check(buf, started == workers);

    const uint16_t cw0 = m2pool::fpuCw();
    m2pool::setFpuCw(0x027F);
    c.wantCw = 0x027F;

    static uint32_t items[1024];
    long long total = 0, wrong = 0, cancelled = 0;
    for (int f = 0; f < frames; f++) {
        uint32_t n = rnd(maxItems + 1);
        for (uint32_t i = 0; i < n; i++) items[i] = i;
        for (uint32_t i = 0; i < n; i++) c.runs[i] = 0;
        c.closed = 0;
        pool.dispatch(items, (LONG)n, &item, &c);
        cancelled += pool.join();
        InterlockedExchange(&c.closed, 1);
        for (uint32_t i = 0; i < n; i++)
            if (c.runs[i] != 1) wrong++;
        total += n;
    }
    // Give late workers time to wake up and find nothing (they must not run an item).
    Sleep(20);
    long long workerItems = 0;
    for (int i = 0; i < pool.workers(); i++) workerItems += pool.worker(i).items;
    pool.stop();
    m2pool::setFpuCw(cw0);

    snprintf(buf, sizeof buf, "%d workers, %d frames: every item exactly once (%lld items)", workers, frames, total);
    check(buf, wrong == 0);
    snprintf(buf, sizeof buf, "%d workers: no item after join", workers);
    check(buf, c.lateRuns == 0);
    snprintf(buf, sizeof buf, "%d workers: x87 control word 0x027F on every thread", workers);
    check(buf, c.badCw == 0);
    printf("    (%lld items on workers, %lld worker wake-ups cancelled)\n", workerItems, cancelled);
    if (workers > 0 && maxItems >= 200 && work > 0) {
        snprintf(buf, sizeof buf, "%d workers: workers took part", workers);
        check(buf, workerItems > 0);
    }
    if (workers > 0 && maxItems <= 1) {
        snprintf(buf, sizeof buf, "%d workers, tiny batches: late workers cancelled", workers);
        check(buf, cancelled > 0);
    }
}

int main() {
    printf("m2pool\n");
    runCase(0, 300, 600, 200);
    runCase(1, 2000, 600, 200);
    runCase(3, 2000, 600, 200);
    runCase(7, 2000, 600, 200);
    runCase(3, 5000, 1, 0);    // main finishes before the workers wake up
    runCase(7, 3000, 20, 2000);
    // Start and stop repeatedly (the live switch).
    {
        m2pool::Pool p;
        bool ok = true;
        for (int i = 0; i < 20; i++) ok = ok && p.start(i % 5) == i % 5;
        p.stop();
        check("start / stop 20 times", ok && p.workers() == 0);
    }
    printf(g_failures ? "FAILED: %d\n" : "all ok\n", g_failures);
    return g_failures ? 1 : 0;
}
