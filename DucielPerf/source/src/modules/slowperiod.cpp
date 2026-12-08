// Slow periods (0.9.29): rules in slowperiod_core.h. Fed by framestats'
// frame end; each event is one line in Logs\ducielperf_info.log (and
// Logs\ducielperf.log) with where the frame time went (when the frame counters
// are on), the game's GPU memory (DXGI, Windows 10+), RAM, the game's 32-bit
// address space and the window state.
#include "slowperiod.h"

#include <windows.h>
#include <dxgi1_4.h>
#include <stdio.h>

#include "../core/core.h"
#include "../core/infolog.h"
#include "gputimer.h"
#include "slowperiod_core.h"

namespace slowperiod {
namespace {

Detector g_det;
uint32_t g_seconds_slow;

// --- GPU memory ---------------------------------------------------------------------------

IDXGIAdapter3 *g_adapter;
bool g_gpu_tried;
char g_gpu_name[64];

// The adapter with the most dedicated memory (the one the game runs on, on a
// PC with an integrated GPU too).
void openGpu() {
    g_gpu_tried = true;
    HMODULE dxgi = LoadLibraryA("dxgi.dll");
    if (!dxgi) return;
    auto create = (HRESULT(WINAPI *)(REFIID, void **))GetProcAddress(dxgi, "CreateDXGIFactory1");
    IDXGIFactory1 *factory = nullptr;
    if (!create || FAILED(create(__uuidof(IDXGIFactory1), (void **)&factory)) || !factory) return;
    IDXGIAdapter1 *best = nullptr;
    SIZE_T best_mem = 0;
    DXGI_ADAPTER_DESC1 best_desc = {};
    IDXGIAdapter1 *a = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; i++) {
        DXGI_ADAPTER_DESC1 d;
        if (SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && d.DedicatedVideoMemory > best_mem) {
            if (best) best->Release();
            best = a, best_mem = d.DedicatedVideoMemory, best_desc = d;
        } else {
            a->Release();
        }
    }
    factory->Release();
    if (!best) return;
    if (FAILED(best->QueryInterface(__uuidof(IDXGIAdapter3), (void **)&g_adapter))) g_adapter = nullptr;
    best->Release();
    WideCharToMultiByte(CP_UTF8, 0, best_desc.Description, -1, g_gpu_name, sizeof g_gpu_name, nullptr, nullptr);
}

double gb(uint64_t b) { return (double)b / (1024.0 * 1024.0 * 1024.0); }

void gpuText(char *out, size_t n) {
    if (!g_gpu_tried) openGpu();
    DXGI_QUERY_VIDEO_MEMORY_INFO local = {}, shared = {};
    if (!g_adapter || FAILED(g_adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local))) {
        snprintf(out, n, "GPU memory: unknown");
        return;
    }
    g_adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &shared);
    snprintf(out, n, "GPU memory (game): %.2f GB of %.2f GB budget%s, %.2f GB in system memory (%s)",
             gb(local.CurrentUsage), gb(local.Budget), local.CurrentUsage > local.Budget ? " (over budget)" : "",
             gb(shared.CurrentUsage), g_gpu_name);
}

void memoryText(char *out, size_t n) {
    MEMORYSTATUSEX m = {};
    m.dwLength = sizeof m;
    if (!GlobalMemoryStatusEx(&m)) {
        snprintf(out, n, "RAM: unknown");
        return;
    }
    snprintf(out, n, "RAM %.1f GB free of %.1f GB; game address space %.2f of %.2f GB used", gb(m.ullAvailPhys),
             gb(m.ullTotalPhys), gb(m.ullTotalVirtual - m.ullAvailVirtual), gb(m.ullTotalVirtual));
}

void windowText(char *out, size_t n) {
    HWND w = GetForegroundWindow();
    DWORD pid = 0;
    if (w) GetWindowThreadProcessId(w, &pid);
    if (!w || pid != GetCurrentProcessId()) {
        snprintf(out, n, "window: in the background");
        return;
    }
    RECT c = {};
    GetClientRect(w, &c);
    MONITORINFO mi = {};
    mi.cbSize = sizeof mi;
    GetMonitorInfoA(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi);
    int cw = c.right - c.left, ch = c.bottom - c.top;
    int mw = mi.rcMonitor.right - mi.rcMonitor.left, mh = mi.rcMonitor.bottom - mi.rcMonitor.top;
    snprintf(out, n, "window %dx%d%s on a %dx%d screen", cw, ch,
             cw == mw && ch == mh ? " (full screen)" : IsZoomed(w) ? " (maximized)" : "", mw, mh);
}

// 0.9.38: other game clients running (they share the GPU).
void clientsText(char *out, size_t n) {
    const gputimer::SystemStats &s = gputimer::systemStats();
    if (!s.samples) {
        snprintf(out, n, "WoW clients: unknown");
        return;
    }
    snprintf(out, n, "%d WoW client%s running", s.wowClients, s.wowClients == 1 ? "" : "s");
}

void partsText(const Window &w, char *out, size_t n) {
    if (!w.counted) {
        snprintf(out, n, "frame counters off (framestats=1 shows where the time goes)");
        return;
    }
    size_t k = snprintf(out, n, "per frame:");
    for (int i = 0; i < PART_COUNT && k < n; i++)
        k += snprintf(out + k, n - k, "%s %s %.1f ms", i ? "," : "", k_part_names[i], w.part(i));
}

void report(const Report &r) {
    char parts[440], gpu[200], mem[160], win[120], cl[48];
    partsText(r.w, parts, sizeof parts);
    gpuText(gpu, sizeof gpu);
    memoryText(mem, sizeof mem);
    windowText(win, sizeof win);
    clientsText(cl, sizeof cl);
    const Window &w = r.w;
    char head[200];
    int slowPct = w.frames ? w.slow_frames * 100 / w.frames : 0;
    if (r.event == START)
        snprintf(head, sizeof head, "slow period: %.0f s at %.1f fps (%.0f ms per frame, worst %.0f ms, %d%% of frames over 50 ms)",
                 w.ms / 1000.0, w.fps(), w.frameMs(), w.worst, slowPct);
    else if (r.event == STILL)
        snprintf(head, sizeof head, "slow period: still slow after %.0f s, last %.0f s at %.1f fps (%.0f ms per frame, worst %.0f ms)",
                 r.duration_ms / 1000.0, w.ms / 1000.0, w.fps(), w.frameMs(), w.worst);
    else
        snprintf(head, sizeof head, "slow period ended after %.0f s: %.1f fps on average (%.0f ms per frame, worst %.0f ms)",
                 r.duration_ms / 1000.0, w.fps(), w.frameMs(), w.worst);
    infolog::event("%s; %s; %s; %s; %s; %s", head, parts, gpu, mem, win, cl);
    LOG("%s; %s; %s; %s; %s; %s", head, parts, gpu, mem, win, cl);
    if (r.event == END) g_seconds_slow += (uint32_t)(r.duration_ms / 1000.0);
}

bool foreground() {
    HWND w = GetForegroundWindow();
    DWORD pid = 0;
    if (w) GetWindowThreadProcessId(w, &pid);
    return w && pid == GetCurrentProcessId() && !IsIconic(w);
}

} // namespace

void onFrame(double frame_ms, const double *parts, bool in_world) {
    Report r;
    if (g_det.frame(frame_ms, parts, in_world && foreground(), &r)) report(r);
}

} // namespace slowperiod
