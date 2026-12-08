// Benchmark spikes (0.9.65; pure logic, tested by tests/test_benchspikes.cpp). Used by
// netrec.cpp: which frames of a benchmark window to keep in full (the slowest ones),
// and the per-counter comparison of the frames over a threshold with all frames.
// docs/bench-spikes.md.
#pragma once

#include <stdint.h>

namespace benchspikes {

// The K slowest values seen, by slot: offer(v) gives the slot to overwrite (-1: not
// among the K slowest). Slots are filled in order, then the fastest kept one is
// replaced. sorted() gives the slots slowest first.
template <int K> struct Slowest {
    double v[K];
    int n = 0;
    int cap = K; // at most K

    void clear() { n = 0; }
    int offer(double x) {
        if (cap <= 0) return -1;
        if (n < cap) {
            v[n] = x;
            return n++;
        }
        int lo = 0;
        for (int i = 1; i < n; i++)
            if (v[i] < v[lo]) lo = i;
        if (x <= v[lo]) return -1;
        v[lo] = x;
        return lo;
    }
    int sorted(int *out) const {
        for (int i = 0; i < n; i++) {
            int j = i;
            while (j > 0 && v[out[j - 1]] < v[i]) {
                out[j] = out[j - 1];
                j--;
            }
            out[j] = i;
        }
        return n;
    }
};

// Mean per frame of the frames over the threshold minus the mean of all frames: what a
// spike frame has more of. `spike` and `all` are totals, `ns` and `na` frame counts.
inline double excess(double spike, uint32_t ns, double all, uint32_t na) {
    if (!ns || !na) return 0;
    return spike / ns - all / na;
}

} // namespace benchspikes
