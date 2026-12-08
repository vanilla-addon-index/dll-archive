// Nested addons (setting nestedaddons, 0.9.28): load-on-demand packs kept
// inside their parent addon's folder (BigWigs\Raids\MC\BigWigs_MC.toc) are
// listed and loaded like top-level addons, without folder junctions. Rules: nestedaddons_core.h. Addresses: docs/nested-addons.md.
//
//   0x51C78F  call 0x42AD10: AddOns_Init's scan of the folders on disk.
//             Redirected (call rel32) to scanDetour: the scan, then the packs
//             are found and registered with AddOn_Register (0x51C9B0), before
//             the client's LoadWith pass, like real folders.
//   0x647E60  path resolver under openFileWithOptions and the file-exists
//             check: Interface\AddOns\<pack>\... is rewritten to the pack's
//             real folder.
// The scan runs at each account login; the setting applies then.
#include "nestedaddons.h"

#include <windows.h>

#include <string>
#include <vector>

#include "../modules/callsite_core.h"
#include "core.h"
#include "game.h"
#include "lua.h"
#include "nestedaddons_core.h"
#include "timing.h"

namespace nested {
namespace {

constexpr uintptr_t SCAN_SITE = 0x51C78F;    // call 0x42AD10 in AddOns_Init's scan
constexpr uintptr_t FN_SCAN_DISK = 0x42AD10; // __fastcall(dir, pattern, [cb, ctx, flag]), ret 0xC
constexpr uintptr_t FN_REGISTER = 0x51C9B0;  // AddOn_Register, __fastcall(name)
constexpr uintptr_t FN_RESOLVE = 0x647E60;   // __fastcall(path, out, [size, flags, a, b]), ret 0x10
constexpr uintptr_t ADDON_LIST_BASE = 0xBE1B64, ADDON_LIST_HEAD = 0xBE1B6C;

int g_want = 0;                    // setting (applies at the next scan)
bool g_installed = false;          // both hooks in place
Map *volatile g_map = nullptr;     // current packs; read by the file functions
int g_last_count = -1, g_last_registered = 0, g_last_listings = 0;
double g_last_ms = 0;

typedef uint32_t(__fastcall *ScanFn)(const char *, const char *, uint32_t, uint32_t, uint32_t);
uintptr_t g_scan_original = FN_SCAN_DISK;

typedef int(__fastcall *ResolveFn)(const char *, char *, uint32_t, uint32_t, void *, void *);
ResolveFn o_resolve;

// Interface\AddOns\<path>: subfolders and files.
bool listFolder(const std::string &path, std::vector<std::string> &dirs, std::vector<std::string> &files) {
    std::string pattern = std::string(ROOT) + path + (path.empty() ? "*" : "\\*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        if (fd.cFileName[0] == '.') continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) dirs.push_back(fd.cFileName);
        else files.push_back(fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return true;
}

// Already in the client's list (an addon from the MPQs, or registered earlier)?
bool listed(const char *name) {
    uint32_t base = rd<uint32_t>(ADDON_LIST_BASE);
    uint32_t node = rd<uint32_t>(ADDON_LIST_HEAD);
    for (int guard = 0; node != 0 && (node & 1) == 0 && guard < 100000; guard++) {
        const char *n = (const char *)(uintptr_t)rd<uint32_t>(node + 0x14);
        if (n && equalsNoCase(n, name)) return true;
        node = rd<uint32_t>(base + 4 + node);
    }
    return false;
}

void addPacks() {
    const int64_t t0 = timing::now();
    int listings = 0;
    Map *m = discover(&listFolder, &listings);
    // Drop names the client already has (only real top-level folders are
    // excluded by discover).
    int k = 0;
    for (int i = 0; i < m->n; i++)
        if (!listed(m->p[i].name)) m->p[k++] = m->p[i];
    m->n = k;
    g_map = m; // before registering: AddOn_Register reads the .toc through the rewrite
    int registered = 0;
    for (int i = 0; i < m->n; i++) {
        fn<void(__fastcall *)(const char *)>(FN_REGISTER)(m->p[i].name);
        if (listed(m->p[i].name)) registered++;
        else LOG("nestedaddons: %s (%s) not registered: its .toc could not be read", m->p[i].name, m->p[i].rel);
    }
    g_last_ms = timing::msSince(t0);
    g_last_count = m->n, g_last_registered = registered, g_last_listings = listings;
    LOG("nestedaddons: %d packs registered (%d found), %d folders listed, %.1f ms", registered, m->n, listings,
        g_last_ms);
    for (int i = 0; i < m->n && i < 64; i++) LOG("nestedaddons:   %s -> Interface\\AddOns\\%s", m->p[i].name, m->p[i].rel);
}

uint32_t __fastcall scanDetour(const char *dir, const char *pattern, uint32_t cb, uint32_t ctx, uint32_t flag) {
    uint32_t r = ((ScanFn)g_scan_original)(dir, pattern, cb, ctx, flag);
    if (g_want) {
        addPacks();
    } else if (g_map) {
        g_map = nullptr; // turned off: the next session has no packs
        g_last_count = -1;
        LOG("nestedaddons: off, no packs added");
    }
    return r;
}

int __fastcall resolveDetour(const char *path, char *out, uint32_t size, uint32_t flags, void *a, void *b) {
    Map *m = g_map;
    char buf[MAX_PATH + 64];
    if (m && rewrite(m, path, buf, sizeof buf)) return o_resolve(buf, out, size, flags, a, b);
    return o_resolve(path, out, size, flags, a, b);
}


// DucielPerf_GetNestedAddons() -> { on, active, count, registered, listings, ms, packs = { {name, folder}... } }
int __fastcall luaGet(lua_State L) {
    lua::newtable(L);
    auto num = [&](const char *k, double v) {
        lua::pushstring(L, k);
        lua::pushnumber(L, v);
        lua::settable(L, -3);
    };
    num("on", g_want);
    num("active", g_installed && g_map != nullptr ? 1 : 0);
    num("count", g_last_count < 0 ? 0 : g_last_count);
    num("registered", g_last_registered);
    num("listings", g_last_listings);
    num("ms", g_last_ms);
    lua::pushstring(L, "packs");
    lua::newtable(L);
    if (Map *m = g_map) {
        for (int i = 0; i < m->n; i++) {
            lua::pushnumber(L, i + 1);
            lua::newtable(L);
            lua::pushstring(L, "name");
            lua::pushstring(L, m->p[i].name);
            lua::settable(L, -3);
            lua::pushstring(L, "folder");
            std::string folder = std::string(ROOT) + m->p[i].rel;
            lua::pushstring(L, folder.c_str());
            lua::settable(L, -3);
            lua::settable(L, -3);
        }
    }
    lua::settable(L, -3);
    return 1;
}

// The call-site patch and the path hook. Only when the setting is on (at
// startup, or when switched on in game: main thread, the scan runs at login).
bool installHooks() {
    if (g_installed) return true;
    uintptr_t orig = 0;
    callsite::Result r = callsite::set((uint8_t *)SCAN_SITE, SCAN_SITE, true, FN_SCAN_DISK, (uintptr_t)&scanDetour,
                                       &orig, write_code);
    if (r == callsite::NOT_A_CALL) {
        LOG("nestedaddons: no call at 0x%X, not installed", (unsigned)SCAN_SITE);
        return false;
    }
    g_scan_original = orig;
    if (r == callsite::CHAINED) LOG("nestedaddons: addon scan call %s", callsite::resultText(r));
    if (!hook_set_enabled(FN_RESOLVE, (void *)&resolveDetour, (void **)&o_resolve, true, "FilePathResolve")) {
        // Without the rewrite the packs cannot load: give the call back.
        callsite::set((uint8_t *)SCAN_SITE, SCAN_SITE, false, FN_SCAN_DISK, (uintptr_t)&scanDetour, &orig,
                      write_code);
        LOG("nestedaddons: path hook failed, not installed");
        return false;
    }
    g_installed = true;
    LOG("nestedaddons: on (packs are added at the account login)");
    return true;
}

} // namespace

bool install() {
    g_want = config_int("nestedaddons", 1) != 0;
    if (g_want && !installHooks()) g_want = 0;
    return true;
}

int wanted() { return g_want; }
bool setWanted(bool on) {
    if (on && !installHooks()) return false;
    g_want = on;
    return true;
}

void registerLua() { lua::registerFunction("DucielPerf_GetNestedAddons", &luaGet); }

} // namespace nested
