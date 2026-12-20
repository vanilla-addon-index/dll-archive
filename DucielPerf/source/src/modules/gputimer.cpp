// GPU time per frame (0.9.38): D3D9 timestamp queries around each frame's
// commands, read a few frames later without waiting (counter gpuFrame).
//
// The client's D3D device: CGxDevice at [0xC0ED38] (its vtbl[0x68] is the D3D
// present 0x5A1910), IDirect3DDevice9 at +0x38A8 (0x5A19A0 calls its
// GetBackBuffer through it). Per frame, one slot of a small ring:
//   after Present (frame start):  DISJOINT Begin, TIMESTAMP t0
//   before the next present:      TIMESTAMP t1, TIMESTAMPFREQ, DISJOINT End
// The slots are read with GetData(flags 0): no flush, no wait. A slot whose
// results are not back when its turn comes again is skipped for that frame.
// The time is from the first command of the frame to the last on the GPU, idle
// gaps included (with a CPU-bound game, the GPU waits for commands inside it).
#include "gputimer.h"

#include <d3d9.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

#include "../core/core.h"
#include "../core/game.h"
#include "../core/infolog.h"

namespace gputimer {
namespace {

constexpr uintptr_t GX_DEVICE_PTR = 0x00C0ED38;
constexpr uintptr_t GX_PRESENT_D3D = 0x005A1910; // CGxDeviceD3d vtbl[0x68]
constexpr uintptr_t GX_D3DDEVICE = 0x38A8;
constexpr int SLOTS = 6;

struct Slot {
    IDirect3DQuery9 *disjoint, *freq, *t0, *t1;
    int state; // 0 free, 1 started (t0 issued), 2 ended (waiting for results)
    uint32_t seq; // frame number when started: read oldest first
};

Slot g_slots[SLOTS];
IDirect3DDevice9 *g_device; // the device the queries belong to
int g_cur = -1;             // slot started at the last frame start, or -1
int g_support = -1;         // -1 not tried, 0 not supported, 1 working
uint64_t g_measured, g_disjoint, g_skipped;
double g_last_ms;

IDirect3DDevice9 *clientDevice() {
    uint32_t gx = rd<uint32_t>(GX_DEVICE_PTR);
    if (gx < 0x10000) return nullptr;
    uint32_t vtbl = rd<uint32_t>(gx);
    if (vtbl < 0x10000 || rd<uint32_t>(vtbl + 0x68) != GX_PRESENT_D3D) return nullptr; // not the D3D device
    uint32_t d = rd<uint32_t>(gx + GX_D3DDEVICE);
    return d >= 0x10000 ? (IDirect3DDevice9 *)(uintptr_t)d : nullptr;
}

bool create(IDirect3DDevice9 *dev) {
    for (Slot &s : g_slots) {
        s = Slot{};
        if (FAILED(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMPDISJOINT, &s.disjoint)) ||
            FAILED(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &s.freq)) ||
            FAILED(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &s.t0)) ||
            FAILED(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &s.t1)))
            return false;
    }
    return true;
}

void release() {
    for (Slot &s : g_slots) {
        if (s.disjoint) s.disjoint->Release();
        if (s.freq) s.freq->Release();
        if (s.t0) s.t0->Release();
        if (s.t1) s.t1->Release();
        s = Slot{};
    }
}

// The device to use, creating the queries on first use (or after the device changed).
bool ready() {
    if (g_support == 0) return false;
    IDirect3DDevice9 *dev = clientDevice();
    if (!dev) return false;
    if (dev == g_device && g_support == 1) return true;
    if (g_device && dev != g_device) {
        // A new device: the old queries belonged to the old one (maybe gone), so they are dropped, not released.
        for (Slot &s : g_slots) s = Slot{};
        g_cur = -1;
    }
    g_device = dev;
    // Probe (a null query pointer only asks): the three types may be unsupported (D3DERR_NOTAVAILABLE).
    HRESULT hr = dev->CreateQuery(D3DQUERYTYPE_TIMESTAMP, nullptr);
    if (SUCCEEDED(hr)) hr = dev->CreateQuery(D3DQUERYTYPE_TIMESTAMPDISJOINT, nullptr);
    if (SUCCEEDED(hr)) hr = dev->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, nullptr);
    if (FAILED(hr) || !create(dev)) {
        release();
        g_support = 0;
        infolog::event("GPU timer: not available (D3D9 timestamp queries not supported, hr 0x%08lX)", (unsigned long)hr);
        LOG("gputimer: D3D9 timestamp queries not supported (hr 0x%08lX); gpuFrame stays 0", (unsigned long)hr);
        return false;
    }
    if (g_support != 1) {
        g_support = 1;
        infolog::event("GPU timer: on (D3D9 timestamp queries, %d frames in flight at most)", SLOTS);
        LOG("gputimer: on (D3D9 timestamp queries)");
    }
    return true;
}

// Reads one ended slot if all its results are back. -1 not yet, 0 unusable, 1 *ms set.
int collect(Slot &s, double *ms) {
    BOOL disjoint = FALSE;
    UINT64 freq = 0, a = 0, b = 0;
    HRESULT hr = s.disjoint->GetData(&disjoint, sizeof disjoint, 0);
    if (hr == S_FALSE) return -1;
    if (hr != S_OK) return 0; // device lost: drop it
    if ((hr = s.freq->GetData(&freq, sizeof freq, 0)) == S_FALSE) return -1;
    if (hr != S_OK) return 0;
    if ((hr = s.t1->GetData(&b, sizeof b, 0)) == S_FALSE) return -1;
    if (hr != S_OK) return 0;
    if ((hr = s.t0->GetData(&a, sizeof a, 0)) == S_FALSE) return -1;
    if (hr != S_OK) return 0;
    if (disjoint || freq == 0 || b < a) {
        g_disjoint++;
        return 0;
    }
    *ms = (double)(b - a) * 1000.0 / (double)freq;
    return 1;
}

} // namespace

void beforePresent() {
    // ready() first: after a restart of the graphics (RestartGx) the device is new and it ends the started slot.
    if (!ready() || g_cur < 0) return;
    Slot &s = g_slots[g_cur];
    s.t1->Issue(D3DISSUE_END);
    s.freq->Issue(D3DISSUE_END);
    s.disjoint->Issue(D3DISSUE_END);
    s.state = 2;
    g_cur = -1;
}

int afterPresent(double *ms_out, int max) {
    if (!ready()) return 0;
    static uint32_t frame_seq;
    int n = 0;
    for (;;) { // the ended slots, oldest first, until one is not back yet
        Slot *old = nullptr;
        for (Slot &s : g_slots)
            if (s.state == 2 && (!old || (int32_t)(s.seq - old->seq) < 0)) old = &s;
        if (!old) break;
        double ms = 0;
        int r = collect(*old, &ms);
        if (r < 0) break;
        old->state = 0;
        if (r > 0 && n < max) {
            ms_out[n++] = ms;
            g_measured++;
            g_last_ms = ms;
        }
    }
    for (Slot &s : g_slots) { // start the next frame in a free slot
        if (s.state != 0) continue;
        s.disjoint->Issue(D3DISSUE_BEGIN);
        s.t0->Issue(D3DISSUE_END);
        s.state = 1;
        s.seq = ++frame_seq;
        g_cur = (int)(&s - g_slots);
        return n;
    }
    g_skipped++; // all slots waiting: this frame is not measured
    return n;
}

int support() { return g_support; }
double lastMs() { return g_last_ms; }
uint64_t measured() { return g_measured; }
uint64_t disjointFrames() { return g_disjoint; }
uint64_t skippedFrames() { return g_skipped; }

} // namespace gputimer

// --- System context (0.9.38), sampled at most once a second, when read (1.0) -------------
// wowClients: processes with a WoW game window (class GxWindowClassD3d or
// GxWindowClassOpenGl), this one included. foreground: this client's window
// is the foreground window; minimized: it is minimized. One EnumWindows per
// second (a few hundred windows, well under a millisecond). GPU load and
// clocks need a vendor SDK or performance counters: not read.
namespace gputimer {
namespace {
struct Clients {
    DWORD pids[32];
    int n;
    HWND own;
};
BOOL CALLBACK countClient(HWND w, LPARAM lp) {
    Clients *c = (Clients *)lp;
    char cls[32];
    if (!GetClassNameA(w, cls, sizeof cls)) return TRUE;
    if (strcmp(cls, "GxWindowClassD3d") != 0 && strcmp(cls, "GxWindowClassOpenGl") != 0) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid == GetCurrentProcessId() && !c->own) c->own = w;
    for (int i = 0; i < c->n; i++)
        if (c->pids[i] == pid) return TRUE;
    if (c->n < 32) c->pids[c->n++] = pid;
    return TRUE;
}
SystemStats g_sys;
uint32_t g_sys_at;
} // namespace

void sampleSystem() {
    uint32_t now = GetTickCount();
    if (g_sys.samples && now - g_sys_at < 1000) return;
    g_sys_at = now;
    Clients c = {};
    EnumWindows(&countClient, (LPARAM)&c);
    g_sys.wowClients = c.n;
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    g_sys.foreground = fg && pid == GetCurrentProcessId();
    g_sys.minimized = c.own && IsIconic(c.own);
    g_sys.samples++;
}

const SystemStats &systemStats() {
    sampleSystem();
    return g_sys;
}

} // namespace gputimer
