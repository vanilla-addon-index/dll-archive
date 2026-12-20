// ducielperf.dll entry point.
//
// Everything is set up in DLL_PROCESS_ATTACH: modules claim their mutexes and
// queue hooks, the core queues its hooks, then all hooks are enabled at once.
// If anything fails the DLL still loads (returns TRUE) so the game starts;
// details go to Logs\ducielperf.log.
#include <windows.h>

#include "core/core.h"
#include "core/dptracy.h"
#include "core/files.h"
#include "core/scripts.h"
#include "core/infolog.h"
#include "core/addoncase.h"
#include "core/nestedaddons.h"
#include "core/settings.h"
#include "core/shadowcall.h"
#include "modules/framestats.h"
#include "modules/fxcache.h"
#include "modules/modules.h"
#include "modules/ossched.h"
#include "modules/netrec.h"
#include "modules/netlog.h"
#include "modules/perf.h"
#include "modules/crashlog.h"

bool g_module_active[MOD_COUNT];

static const char *const k_module_names[MOD_COUNT] = {"worldmarkers", "interact", "clickthrough", "transmogfix",
                                                      "perf",         "fixes",    "alloctrack",  "framestats",
                                                      "models",       "replay"};

static bool enabled(const char *module) {
    if (config_int(module, 1)) return true;
    LOG("module %s switched off in ducielperf.cfg", module);
    return false;
}

static void startup() {
    log_open();
    LOG("ducielperf %s loading", DP_VERSION);
    if (!hooks_init()) return;
    config_cache_begin(); // ducielperf.cfg read once for every module's settings
    ossched::install();   // OS scheduling: P-cores, power throttling, timer, working set (os_* keys)
    dptracy::init();      // tracy=1, Tracy builds only; before framestats sets the site timer targets

    // Feature modules can be left out with "<name>=0" in ducielperf.cfg
    // (in-game: /ducielperf, applies at the next start).
    g_module_active[MOD_WORLDMARKERS] = enabled("worldmarkers") && worldmarkers::install();
    g_module_active[MOD_INTERACT] = enabled("interact") && interact::install();
    g_module_active[MOD_CLICKTHROUGH] = enabled("clickthrough") && clickthrough::install();
    g_module_active[MOD_TRANSMOGFIX] = enabled("transmogfix") && transmogfix::install();
    g_module_active[MOD_PERF] = perf::install();
    shadowtargets::install(); // shadow call targets (docs/shadowcall.md): settings shadow_<name>, off by default
    fxcache::install();       // ground effect query cache (docs/m2-draw.md), setting fxcache, off by default
    g_module_active[MOD_FIXES] = fixes::install();
    itemqueue::install(); // 1.3.1: crash when the world is left with item changes in the game's queue
    glyphcache::install(); // setting glyphcache; must run before the game creates its graphics device
    g_module_active[MOD_ALLOCTRACK] = alloctrack::install();
    // 0.9.64 world record / replay; before framestats, which then leaves 0x537AA0 to it.
    g_module_active[MOD_REPLAY] = enabled("replay") && netrec::install();
    netlog::install(g_module_active[MOD_REPLAY]); // 1.0.1: network journal (setting netlog), fed by netrec's hooks
    g_module_active[MOD_FRAMESTATS] = fstats::install();
    g_module_active[MOD_MODELS] = enabled("models") && models::install(g_module_active[MOD_WORLDMARKERS]);

    // 1.0.1: Logs\ducielperf_crash.log before the game's own crash report (setting crashlog)
    crashlog::install(&fstats::g_main_tid, &netlog::formatForCrash);

    nested::install(); // nested addon packs (setting nestedaddons, on by default); before the info log's settings line

    addoncase::install(); // addon folders with the wrong case (setting addoncase, on by default)

    settings_init();
    infolog::startup(); // Logs\ducielperf_info.log: header and settings
    bool core_ok = scripts_install();
    core_ok &= files_install(); // embedded addons (the DucielPerf settings addon is always served)

    config_cache_end();

    if (!hooks_enable_all()) {
        LOG("hooks could not be enabled; ducielperf is inactive");
        return;
    }
    for (int i = 0; i < MOD_COUNT; i++)
        LOG("module %-13s %s", k_module_names[i], g_module_active[i] ? "active" : "inactive");
    LOG(core_ok ? "ready" : "ready, but some hooks failed (see above)");
}

static void shutdown(bool process_exiting) {
    // On process exit the game is being torn down: touch nothing.
    if (!process_exiting) {
        if (g_module_active[MOD_WORLDMARKERS]) worldmarkers::remove();
        if (g_module_active[MOD_MODELS]) models::remove();
        perf::ptrCheckRemove();
        itemqueue::remove();
        hooks_disable_all();
        hooks_uninit();
        module_mutexes_release();
        ossched::remove();
    }
    log_close();
}

// Exported for other DLLs/tools. (Exporting one symbol explicitly also stops
// MinGW from auto-exporting every internal symbol.)
extern "C" __declspec(dllexport) const char *__cdecl DucielPerf_GetVersion() { return DP_VERSION; }

extern "C" BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    switch (reason) {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(instance);
        startup();
        break;
    case DLL_PROCESS_DETACH:
        shutdown(reserved != nullptr);
        break;
    }
    return TRUE;
}
