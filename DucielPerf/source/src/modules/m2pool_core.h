// Fork-join pool for the root models of the M2 scene animate (m2anim_threads,
// docs/m2-animlod.md "N worker threads"). Header-only, Windows threads, so the host test
// (tests/test_m2pool.cpp) runs the same code.
//
// One batch per frame: items[0..count) are claimed one at a time with an interlocked
// counter by the main thread (help) and by every worker that has woken up. join() returns
// only when every item has been run and no worker is still inside the batch:
//
//   worker state   IDLE -> ARMED (dispatch, main) -> RUNNING (the worker, CAS) -> IDLE
//                  ARMED -> IDLE (join, main, CAS): the worker had not woken up yet; it is
//                  cancelled and never touches this batch
//
// A cancelled worker's event stays set; it wakes later, finds its state not ARMED and
// waits again, or finds the next frame's batch armed and runs that one. So a late
// wake-up never delays the main thread by more than the item it is running, and nothing
// runs outside dispatch .. join. Items must be independent of each other.
//
// The x87 control word of the dispatching thread is given to the workers (fldcw before
// the batch when it differs): the client's x87 code must round the same way on every
// thread (docs/shadowcall.md, "The client's FPU control word").
#pragma once

#include <stdint.h>
#include <windows.h>

namespace m2pool {

constexpr int MAX_WORKERS = 15;
enum : LONG { IDLE = 0, ARMED = 1, RUNNING = 2 };

typedef void (*ItemFn)(void *ctx, uint32_t item);

inline uint16_t fpuCw() {
    uint16_t cw = 0;
#if defined(__i386__) || defined(__x86_64__)
    __asm__ volatile("fnstcw %0" : "=m"(cw));
#endif
    return cw;
}
inline void setFpuCw(uint16_t cw) {
#if defined(__i386__) || defined(__x86_64__)
    __asm__ volatile("fldcw %0" : : "m"(cw));
#else
    (void)cw;
#endif
}

class Pool {
  public:
    struct Worker {
        Pool *pool;
        int index;
        volatile LONG state;
        HANDLE ev, th;
        DWORD tid;
        volatile LONG64 items, batches; // totals since start
    };

    // Starts n worker threads (0..MAX_WORKERS); returns how many run.
    int start(int n) {
        stop();
        if (n < 0) n = 0;
        if (n > MAX_WORKERS) n = MAX_WORKERS;
        quit_ = 0;
        n_ = 0;
        for (int i = 0; i < n; i++) {
            Worker &w = w_[i];
            w.pool = this;
            w.index = i;
            w.state = IDLE;
            w.items = w.batches = 0;
            w.ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
            if (!w.ev) break;
            w.th = CreateThread(nullptr, 64 * 1024, &threadMain, &w, 0, &w.tid);
            if (!w.th) {
                CloseHandle(w.ev);
                break;
            }
            n_++;
        }
        return n_;
    }

    // Ends the threads (not during a batch).
    void stop() {
        if (!n_) return;
        InterlockedExchange(&quit_, 1);
        for (int i = 0; i < n_; i++) SetEvent(w_[i].ev);
        for (int i = 0; i < n_; i++) {
            WaitForSingleObject(w_[i].th, 5000);
            CloseHandle(w_[i].th);
            CloseHandle(w_[i].ev);
        }
        n_ = 0;
    }

    int workers() const { return n_; }
    const Worker &worker(int i) const { return w_[i]; }

    // Arms every worker for items[0..count). The array must stay valid until join().
    void dispatch(const uint32_t *items, LONG count, ItemFn fn, void *ctx) {
        items_ = items;
        count_ = count;
        fn_ = fn;
        ctx_ = ctx;
        cw_ = fpuCw();
        InterlockedExchange(&next_, 0); // full barrier: the batch is visible before ARMED
        for (int i = 0; i < n_; i++) {
            InterlockedExchange(&w_[i].state, ARMED);
            SetEvent(w_[i].ev);
        }
    }

    // The calling thread runs items until none is left; returns how many it ran.
    LONG help() { return runItems(); }

    // help(), then waits for the workers still inside the batch. Returns the number of
    // workers cancelled (never woke up for this batch).
    int join() {
        help();
        int cancelled = 0;
        for (int i = 0; i < n_; i++) {
            Worker &w = w_[i];
            if (InterlockedCompareExchange(&w.state, IDLE, ARMED) == ARMED) {
                cancelled++;
                continue;
            }
            // RUNNING: it holds at most the item it is on (every item is claimed by now).
            for (int spin = 0; w.state == RUNNING; spin++) {
                if (spin < 4096) YieldProcessor();
                else SwitchToThread();
            }
        }
        return cancelled;
    }

  private:
    LONG runItems() {
        LONG done = 0;
        for (;;) {
            LONG i = InterlockedIncrement(&next_) - 1;
            if (i >= count_) break;
            fn_(ctx_, items_[i]);
            done++;
        }
        return done;
    }

    static DWORD WINAPI threadMain(void *p) {
        Worker &w = *(Worker *)p;
        Pool &pool = *w.pool;
        uint16_t cw = fpuCw();
        for (;;) {
            WaitForSingleObject(w.ev, INFINITE);
            if (pool.quit_) break;
            if (InterlockedCompareExchange(&w.state, RUNNING, ARMED) != ARMED) continue; // cancelled
            if (pool.cw_ != cw) setFpuCw(cw = pool.cw_);
            LONG n = pool.runItems();
            w.items += n;
            w.batches++;
            InterlockedExchange(&w.state, IDLE);
        }
        return 0;
    }

    Worker w_[MAX_WORKERS] = {};
    int n_ = 0;
    volatile LONG quit_ = 0;
    // The batch (written by dispatch before the workers are armed).
    const uint32_t *items_ = nullptr;
    LONG count_ = 0;
    ItemFn fn_ = nullptr;
    void *ctx_ = nullptr;
    uint16_t cw_ = 0;
    alignas(64) volatile LONG next_ = 0;
};

} // namespace m2pool
