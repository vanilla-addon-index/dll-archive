// Addon folder names (setting addoncase, 1.2): an addon whose folder is not
// written with the case its .toc has (Interface\AddOns\pfquest with
// pfQuest.toc) is registered under the .toc's name, so ADDON_LOADED,
// GetAddOnInfo and the paths give the name the addon expects. Nothing on disk
// is renamed. Rules: addoncase_core.h. Why: docs/addon-folder-case.md.
//
//   0x51D7B0  the callback of the scan of the folders on disk (0x42AD10),
//             __fastcall(record, ctx): registers one folder. Hooked: the
//             folder's name is corrected in the scan's record (its own
//             buffer) first. ScanAddOns (0x51C760) passes it at each account
//             login, and ClassicAPI when it looks for folders added since
//             (its Rescan.cpp). The scan inside the MPQs has another
//             callback: the Blizzard addons never come here.
//   0x51C740  AddOns_Init, already hooked in files.cpp: calls scanBegin().
#include "addoncase.h"

#include <windows.h>

#include <string>
#include <vector>

#include "addoncase_core.h"
#include "core.h"
#include "game.h"
#include "lua.h"
#include "nestedaddons.h"
#include "timing.h"

namespace addoncase {
namespace {

constexpr uintptr_t FN_CALLBACK = 0x51D7B0;
constexpr uint32_t REC_ATTRIBUTES = 4; // 0x10 = a directory
constexpr uint32_t REC_NAME = 8;       // char[0x104] in the record

typedef uint32_t(__fastcall *CallbackFn)(uint8_t *, uint32_t);
CallbackFn o_callback = nullptr;

int g_want = 0;               // setting (applies at the next scan)
std::vector<Entry> g_entries; // since the account login; main thread only
int g_folders = 0;            // folders checked
double g_ms = 0;

bool readFile(const std::string &path, size_t max, std::string &data) {
    std::string full = std::string(nested::ROOT) + path;
    HANDLE f = CreateFileA(full.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size;
    bool ok = GetFileSizeEx(f, &size) != 0;
    if (ok) {
        data.resize(size.QuadPart > (LONGLONG)max ? max : (size_t)size.QuadPart);
        DWORD got = 0;
        ok = data.empty() || ReadFile(f, &data[0], (DWORD)data.size(), &got, nullptr) != 0;
        data.resize(ok ? got : 0);
    }
    CloseHandle(f);
    return ok;
}

uint32_t __fastcall callbackDetour(uint8_t *record, uint32_t ctx) {
    char *name = record ? (char *)record + REC_NAME : nullptr;
    // An addon the client already has (from the MPQs, or before a rescan) keeps its name.
    if (g_want && name && (record[REC_ATTRIBUTES] & 0x10) && name[0] != '.' && !nested::listed(name)) {
        const int64_t t0 = timing::now();
        Entry e;
        bool differs = check(&nested::listFolder, &readFile, name, e);
        double ms = timing::msSince(t0);
        g_folders++, g_ms += ms;
        if (differs) {
            g_entries.push_back(e);
            unsigned kb = (unsigned)(e.bytesRead >> 10);
            if (e.verdict == RENAME) {
                memcpy(name, e.name.data(), e.name.size()); // same length
                LOG("addoncase: %s -> %s (the folder is written %s, its .toc %s.toc; %u KB of code read, %.1f ms)",
                    e.folder.c_str(), e.name.c_str(), e.folder.c_str(), e.name.c_str(), kb, ms);
            } else {
                LOG("addoncase: %s left as it is (its .toc is %s.toc): %s", e.folder.c_str(), e.name.c_str(),
                    verdictText(e.verdict));
            }
        }
    }
    return o_callback(record, ctx);
}

bool installHook() {
    if (o_callback) return true;
    if (!hook_set_enabled(FN_CALLBACK, (void *)&callbackDetour, (void **)&o_callback, true, "AddonFolderFound"))
        return false;
    LOG("addoncase: on (folder names are checked at the account login)");
    return true;
}

// DucielPerf_GetAddonCase() -> { on, active, folders, ms, list = { {folder, name, corrected, why}... } }
int __fastcall luaGet(lua_State L) {
    lua::newtable(L);
    auto num = [&](const char *k, double v) {
        lua::pushstring(L, k);
        lua::pushnumber(L, v);
        lua::settable(L, -3);
    };
    auto str = [&](const char *k, const char *v) {
        lua::pushstring(L, k);
        lua::pushstring(L, v);
        lua::settable(L, -3);
    };
    num("on", g_want);
    num("active", g_folders > 0 ? 1 : 0);
    num("folders", g_folders);
    num("ms", g_ms);
    lua::pushstring(L, "list");
    lua::newtable(L);
    int i = 0;
    for (const Entry &e : g_entries) {
        lua::pushnumber(L, ++i);
        lua::newtable(L);
        str("folder", e.folder.c_str());
        str("name", e.name.c_str());
        num("corrected", e.verdict == RENAME);
        str("why", verdictText(e.verdict));
        lua::settable(L, -3);
    }
    lua::settable(L, -3);
    return 1;
}

} // namespace

void scanBegin() {
    g_entries.clear();
    g_folders = 0, g_ms = 0;
}

bool install() {
    g_want = config_int("addoncase", 1) != 0;
    if (g_want && !installHook()) g_want = 0;
    return true;
}

int wanted() { return g_want; }
bool setWanted(bool on) {
    if (on && !installHook()) return false;
    g_want = on;
    return true;
}

void registerLua() { lua::registerFunction("DucielPerf_GetAddonCase", &luaGet); }

} // namespace addoncase
