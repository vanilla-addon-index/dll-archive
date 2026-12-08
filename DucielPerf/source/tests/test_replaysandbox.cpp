// Test of the replay sandbox (src/modules/replaysandbox*.{h,cpp}): the path rules, then
// the real detours (MinHook on KernelBase, in this process) on a fake WoW folder in %TEMP%:
// CRT fopen / ofstream, CreateFileA/W, attributes, delete, move, folders, relative paths,
// live play untouched, the sandbox emptied when a replay starts.
#include <windows.h>
#include <stdio.h>
#include <string.h>

#include <fstream>
#include <string>

#include "../src/core/core.h"
#include "../src/modules/replaysandbox.h"
#include "../src/modules/replaysandbox_core.h"

using namespace rsandbox;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-74s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static bool relIs(const wchar_t *full, const wchar_t *game, Area want, const wchar_t *want_rel) {
    const wchar_t *rel = nullptr;
    Area a = classify(full, game, &rel);
    if (a != want) return false;
    return want == NONE || (rel && wcscmp(rel, want_rel) == 0);
}

static void testRules() {
    printf("path rules\n");
    const wchar_t *g = L"D:\\OctoWoW\\";
    check("CustomData file", relIs(L"D:\\OctoWoW\\CustomData\\Chronicle_A_ZulGurub_2026-11-26.txt", g, CUSTOMDATA,
                                   L"CustomData\\Chronicle_A_ZulGurub_2026-11-26.txt"));
    check("case ignored", relIs(L"d:\\octowow\\customdata\\a.txt", g, CUSTOMDATA, L"customdata\\a.txt"));
    check("forward slashes", relIs(L"D:/OctoWoW/CustomData/a.txt", g, CUSTOMDATA, L"CustomData/a.txt"));
    check("the CustomData folder itself", relIs(L"D:\\OctoWoW\\CustomData", g, CUSTOMDATA, L"CustomData"));
    check("subfolder", relIs(L"D:\\OctoWoW\\CustomData\\sub\\f.txt", g, CUSTOMDATA, L"CustomData\\sub\\f.txt"));
    check("CustomDataOld is another folder", relIs(L"D:\\OctoWoW\\CustomDataOld\\a", g, NONE, nullptr));
    check("Imports (ExportFile)", relIs(L"D:\\OctoWoW\\Imports\\AutoMarker_Config.txt", g, IMPORTS,
                                        L"Imports\\AutoMarker_Config.txt"));
    check("combat log", relIs(L"D:\\OctoWoW\\Logs\\WoWCombatLog.txt", g, LOGFILE, L"Logs\\WoWCombatLog.txt"));
    check("chat log, other case", relIs(L"D:\\OctoWoW\\logs\\wowchatlog.TXT", g, LOGFILE, L"logs\\wowchatlog.TXT"));
    check("ducielperf.log stays", relIs(L"D:\\OctoWoW\\Logs\\ducielperf.log", g, NONE, nullptr));
    check("WoWCombatLog.txt.bak stays", relIs(L"D:\\OctoWoW\\Logs\\WoWCombatLog.txt.bak", g, NONE, nullptr));
    check("SavedVariables stay (never saved from a replay)",
          relIs(L"D:\\OctoWoW\\WTF\\Account\\X\\SavedVariables\\A.lua", g, NONE, nullptr));
    check("the sandbox itself is not redirected again",
          relIs(L"D:\\OctoWoW\\Replays\\Sandbox\\CustomData\\a.txt", g, NONE, nullptr));
    check("\\\\?\\ long form", relIs(L"\\\\?\\D:\\OctoWoW\\CustomData\\a", g, CUSTOMDATA, L"CustomData\\a"));
    check("other drive", relIs(L"E:\\OctoWoW\\CustomData\\a", g, NONE, nullptr));
    check("other folder with the same start", relIs(L"D:\\OctoWoW2\\CustomData\\a", g, NONE, nullptr));
    check("null path", classify(nullptr, g, nullptr) == NONE);

    wchar_t out[64];
    check("join", join(out, 64, L"D:\\W\\Replays\\Sandbox\\", L"CustomData/a.txt") &&
                      wcscmp(out, L"D:\\W\\Replays\\Sandbox\\CustomData\\a.txt") == 0);
    check("join too long", !join(out, 16, L"D:\\W\\Replays\\Sandbox\\", L"CustomData\\a.txt"));

    check("read open: real file", !writeIntent(GENERIC_READ, OPEN_EXISTING));
    check("attributes query open: real file", !writeIntent(FILE_READ_ATTRIBUTES | SYNCHRONIZE, OPEN_EXISTING));
    check("no access (existence check): real file", !writeIntent(0, OPEN_EXISTING));
    check("write", writeIntent(GENERIC_WRITE, OPEN_EXISTING));
    check("append data", writeIntent(FILE_APPEND_DATA | SYNCHRONIZE, OPEN_EXISTING));
    check("delete access", writeIntent(DELETE, OPEN_EXISTING));
    check("read but OPEN_ALWAYS creates", writeIntent(GENERIC_READ, OPEN_ALWAYS));
    check("CREATE_ALWAYS", writeIntent(GENERIC_WRITE, CREATE_ALWAYS));
    check("TRUNCATE_EXISTING", writeIntent(GENERIC_WRITE, TRUNCATE_EXISTING));
    check("constants match windows.h",
          K_GENERIC_WRITE == GENERIC_WRITE && K_FILE_APPEND_DATA == FILE_APPEND_DATA && K_DELETE == DELETE &&
              K_OPEN_EXISTING == OPEN_EXISTING && K_TRUNCATE_EXISTING == TRUNCATE_EXISTING &&
              K_OPEN_ALWAYS == OPEN_ALWAYS && K_CREATE_ALWAYS == CREATE_ALWAYS && K_CREATE_NEW == CREATE_NEW &&
              K_MAXIMUM_ALLOWED == MAXIMUM_ALLOWED && K_WRITE_DAC == WRITE_DAC);

    check("append, only the real file: nothing copied", prepareWrite(OPEN_ALWAYS, false, true) == PREP_NONE);
    check("\"w\", only the real file: nothing copied", prepareWrite(CREATE_ALWAYS, false, true) == PREP_NONE);
    check("read-write OPEN_EXISTING, only the real file: copied", prepareWrite(OPEN_EXISTING, false, true) == PREP_COPY);
    check("TRUNCATE_EXISTING, only the real file: created", prepareWrite(TRUNCATE_EXISTING, false, true) == PREP_CREATE);
    check("in the sandbox already: as asked", prepareWrite(OPEN_EXISTING, true, true) == PREP_NONE);
    check("nowhere: as asked (not found)", prepareWrite(OPEN_EXISTING, false, false) == PREP_NONE);
    check("path hash ignores case and slashes", pathHash(L"CustomData/A.txt") == pathHash(L"customdata\\a.TXT"));
}

// --- Live: the detours on a fake WoW folder ---------------------------------------------

static std::wstring g_dir; // fake WoW folder, trailing backslash

static std::wstring P(const wchar_t *rel) { return g_dir + rel; }
static std::wstring SB(const wchar_t *rel) { return g_dir + L"Replays\\Sandbox\\" + rel; }
static std::string A(const std::wstring &w) {
    char b[1024];
    WideCharToMultiByte(CP_ACP, 0, w.c_str(), -1, b, sizeof b, nullptr, nullptr);
    return b;
}

// Sandbox paths are never redirected; real-folder paths are checked with the sandbox off
// (realText, realExists), as live play sees them.
static std::string slurp(const std::wstring &p) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) return "<none>";
    char b[256];
    DWORD n = 0;
    ReadFile(h, b, sizeof b - 1, &n, nullptr);
    CloseHandle(h);
    b[n] = 0;
    return b;
}
static void put(const std::wstring &p, const char *text) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD n;
    WriteFile(h, text, (DWORD)strlen(text), &n, nullptr);
    CloseHandle(h);
}
static bool exists(const std::wstring &p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

// The real folder through a junction to it (g_alias): a path the sandbox does not know, so
// these see the real files while the replay runs (switching the sandbox off and on again
// would empty it).
static std::wstring g_alias;
static std::string realText(const wchar_t *rel) { return slurp(g_alias + rel); }
static bool realExists(const wchar_t *rel) { return exists(g_alias + rel); }

// mklink /J (no rights needed); both paths without a trailing backslash.
static bool junction(const std::wstring &link, const std::wstring &target) {
    std::string cmd = "cmd /c mklink /J \"" + A(link) + "\" \"" + A(target) + "\" >nul 2>nul";
    return system(cmd.c_str()) == 0;
}

static void appendC(const std::wstring &p, const char *text, const char *mode = "ab") {
    FILE *f = fopen(A(p).c_str(), mode);
    if (f) fputs(text, f), fclose(f);
}

static void removeTree(const std::wstring &dir) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            std::wstring n = fd.cFileName;
            if (n == L"." || n == L"..") continue;
            std::wstring p = dir + n;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) removeTree(p + L"\\");
                RemoveDirectoryW(p.c_str());
            } else {
                DeleteFileW(p.c_str());
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}

static void testLive() {
    printf("detours on a fake WoW folder\n");
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    wchar_t d[MAX_PATH];
    _snwprintf(d, MAX_PATH, L"%lsdp_sandbox_%lu\\", tmp, GetCurrentProcessId());
    g_dir = d;
    removeTree(g_dir);
    CreateDirectoryW(g_dir.c_str(), nullptr);
    for (const wchar_t *s : {L"CustomData", L"Imports", L"Logs", L"WTF", L"Replays"})
        CreateDirectoryW(P(s).c_str(), nullptr);
    put(P(L"CustomData\\real.txt"), "REAL");
    put(P(L"Imports\\cfg.txt"), "CFG");
    put(P(L"CustomData\\big.txt"), "BIG");
    g_alias = g_dir.substr(0, g_dir.size() - 1) + L"_alias\\";
    RemoveDirectoryW(g_alias.c_str());
    if (!junction(g_alias.substr(0, g_alias.size() - 1), g_dir.substr(0, g_dir.size() - 1)) ||
        realText(L"CustomData\\real.txt") != "REAL") {
        check("junction to the fake WoW folder (mklink /J)", false);
        return;
    }

    if (!hooks_init()) {
        check("MinHook initialised", false);
        return;
    }
    bool inst = replaysandbox::install(g_dir.c_str(), false);
    check("installed", inst && hooks_enable_all());
    if (!inst) return;

    // Live play: nothing redirected.
    appendC(P(L"CustomData\\live.txt"), "L");
    check("live play: CustomData written in place", slurp(P(L"CustomData\\live.txt")) == "L" &&
                                                         !exists(SB(L"CustomData\\live.txt")));
    // Left over from an earlier replay, emptied when the next one starts.
    CreateDirectoryW(SB(L"").c_str(), nullptr);
    CreateDirectoryW(SB(L"CustomData").c_str(), nullptr);
    put(SB(L"CustomData\\old.txt"), "OLD");

    // A junction inside the sandbox: emptying removes the link, not what it points to.
    CreateDirectoryW(P(L"keep").c_str(), nullptr);
    put(P(L"keep\\precious.txt"), "KEEP");
    bool linked = junction(SB(L"link"), P(L"keep")) && exists(SB(L"link\\precious.txt"));

    replaysandbox::setReplaying(true);
    check("on while replaying", replaysandbox::active());

    appendC(P(L"CustomData\\Chronicle_A_ZulGurub.txt"), "FIGHT\n");
    check("append to a new file: in the sandbox", slurp(SB(L"CustomData\\Chronicle_A_ZulGurub.txt")) == "FIGHT\n");
    check("... not in the real folder", !realExists(L"CustomData\\Chronicle_A_ZulGurub.txt"));
    check("sandbox emptied at the replay's first file access", !exists(SB(L"CustomData\\old.txt")));
    if (linked)
        check("a junction in the sandbox removed, its target kept",
              !exists(SB(L"link")) && slurp(P(L"keep\\precious.txt")) == "KEEP");
    else
        printf("  (mklink /J not available: junction check skipped)\n");

    appendC(P(L"CustomData\\real.txt"), "Y");
    check("append to an existing real file: a new sandbox file, nothing copied",
          slurp(SB(L"CustomData\\real.txt")) == "Y");
    check("... the real file unchanged", realText(L"CustomData\\real.txt") == "REAL");
    check("read back during the replay: the sandbox's file", slurp(P(L"CustomData\\real.txt")) == "Y");

    check("read of a file only the real folder has: the real one", slurp(P(L"Imports\\cfg.txt")) == "CFG");
    check("GetFileAttributesW of a real-only file", exists(P(L"Imports\\cfg.txt")));
    WIN32_FILE_ATTRIBUTE_DATA ad;
    check("GetFileAttributesExW of a sandbox-only file",
          GetFileAttributesExW(P(L"CustomData\\Chronicle_A_ZulGurub.txt").c_str(), GetFileExInfoStandard, &ad) &&
              ad.nFileSizeLow == 6);
    check("GetFileAttributesA of a sandbox-only file",
          GetFileAttributesA(A(P(L"CustomData\\Chronicle_A_ZulGurub.txt")).c_str()) != INVALID_FILE_ATTRIBUTES);

    {
        std::ofstream o(A(P(L"CustomData/sub/deep.txt")), std::ios::app); // nampower: std::ofstream
        o << "DEEP";
    }
    check("ofstream, forward slashes, new subfolder: in the sandbox",
          slurp(SB(L"CustomData\\sub\\deep.txt")) == "DEEP" && !realExists(L"CustomData\\sub"));

    wchar_t cwd[MAX_PATH];
    GetCurrentDirectoryW(MAX_PATH, cwd);
    SetCurrentDirectoryW(g_dir.c_str());
    appendC(L"CustomData\\rel.txt", "R", "wb");
    SetCurrentDirectoryW(cwd);
    check("relative path from the game folder: in the sandbox",
          slurp(SB(L"CustomData\\rel.txt")) == "R" && !realExists(L"CustomData\\rel.txt"));

    HANDLE h = CreateFileA(A(P(L"Logs\\WoWCombatLog.txt")).c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                           OPEN_ALWAYS, 0, nullptr);
    DWORD n;
    WriteFile(h, "COMBAT", 6, &n, nullptr);
    CloseHandle(h);
    check("combat log (CreateFileA): in the sandbox",
          slurp(SB(L"Logs\\WoWCombatLog.txt")) == "COMBAT" && !realExists(L"Logs\\WoWCombatLog.txt"));
    appendC(P(L"Logs\\other.log"), "O");
    appendC(P(L"WTF\\x.txt"), "W");
    check("other Logs and WTF files: in place",
          realText(L"Logs\\other.log") == "O" && realText(L"WTF\\x.txt") == "W" && !exists(SB(L"WTF")));

    h = CreateFileW(P(L"Imports\\cfg.txt").c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0,
                    nullptr);
    char b[16] = {};
    ReadFile(h, b, 3, &n, nullptr);
    WriteFile(h, "Z", 1, &n, nullptr);
    CloseHandle(h);
    check("read-write open of a real-only file: copied, read, written in the sandbox",
          strcmp(b, "CFG") == 0 && slurp(SB(L"Imports\\cfg.txt")) == "CFGZ" && realText(L"Imports\\cfg.txt") == "CFG");

    check("delete: the sandbox's copy", DeleteFileW(P(L"CustomData\\real.txt").c_str()) &&
                                            !exists(SB(L"CustomData\\real.txt")) &&
                                            realText(L"CustomData\\real.txt") == "REAL");
    check("delete of a real-only file: reported done, the real file kept",
          DeleteFileA(A(P(L"CustomData\\big.txt")).c_str()) && realText(L"CustomData\\big.txt") == "BIG");
    check("delete of a file nowhere: fails as usual", !DeleteFileW(P(L"CustomData\\none.txt").c_str()) &&
                                                          GetLastError() == ERROR_FILE_NOT_FOUND);

    appendC(P(L"CustomData\\tmp.txt"), "T", "wb");
    check("move inside CustomData (write then rename): in the sandbox",
          MoveFileExW(P(L"CustomData\\tmp.txt").c_str(), P(L"CustomData\\final.txt").c_str(),
                      MOVEFILE_REPLACE_EXISTING) &&
              slurp(SB(L"CustomData\\final.txt")) == "T" && !exists(SB(L"CustomData\\tmp.txt")) &&
              !realExists(L"CustomData\\final.txt"));
    std::wstring outside = g_dir + L"outside.txt";
    put(outside, "OUT");
    check("move from outside into CustomData (MoveFileA): in the sandbox",
          MoveFileA(A(outside).c_str(), A(P(L"CustomData\\in.txt")).c_str()) &&
              slurp(SB(L"CustomData\\in.txt")) == "OUT" && !realExists(L"CustomData\\in.txt"));
    check("move of a real-only file: copied into the sandbox, the real one kept",
          MoveFileExW(P(L"CustomData\\big.txt").c_str(), P(L"CustomData\\big2.txt").c_str(), 0) &&
              slurp(SB(L"CustomData\\big2.txt")) == "BIG" && realText(L"CustomData\\big.txt") == "BIG");

    check("CreateDirectoryW: in the sandbox", CreateDirectoryW(P(L"CustomData\\newdir").c_str(), nullptr) &&
                                                  exists(SB(L"CustomData\\newdir")) &&
                                                  !realExists(L"CustomData\\newdir"));
    check("CreateDirectoryA, nested: in the sandbox",
          CreateDirectoryA(A(P(L"Imports\\a\\b")).c_str(), nullptr) && exists(SB(L"Imports\\a\\b")));
    check("\\\\?\\ path: in the sandbox", (appendC(L"\\\\?\\" + P(L"CustomData\\long.txt"), "LONG"), true) &&
                                               slurp(SB(L"CustomData\\long.txt")) == "LONG");
    check("files counted", replaysandbox::redirectedFiles() >= 10);

    // Live play again.
    replaysandbox::setReplaying(false);
    check("off after the replay", !replaysandbox::active());
    appendC(P(L"CustomData\\after.txt"), "A", "wb");
    check("after the replay: written in place", slurp(P(L"CustomData\\after.txt")) == "A" &&
                                                     !exists(SB(L"CustomData\\after.txt")));
    check("after the replay: the real file read", slurp(P(L"CustomData\\real.txt")) == "REAL");
    check("the replay's files stay in the sandbox until the next one",
          exists(SB(L"CustomData\\Chronicle_A_ZulGurub.txt")));

    // The next replay starts from an empty sandbox.
    replaysandbox::setReplaying(true);
    check("next replay: a real file read, not the last replay's copy", slurp(P(L"Imports\\cfg.txt")) == "CFG");
    check("next replay: the sandbox emptied",
          !exists(SB(L"CustomData\\Chronicle_A_ZulGurub.txt")) && !exists(SB(L"Imports\\cfg.txt")) &&
              !exists(SB(L"CustomData\\sub")));
    replaysandbox::setReplaying(false);

    hooks_disable_all();
    RemoveDirectoryW(g_alias.substr(0, g_alias.size() - 1).c_str()); // the junction only
    removeTree(g_dir);
}

int main() {
    testRules();
    testLive();
    printf(g_failures ? "test_replaysandbox: %d FAILED\n" : "test_replaysandbox: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
