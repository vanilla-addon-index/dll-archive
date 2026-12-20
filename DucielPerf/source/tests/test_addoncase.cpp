// Test for the addon folder name rules (src/core/addoncase_core.h): which name
// the client gets for each folder of a fake Interface\AddOns tree.
#include <stdio.h>
#include <string.h>

#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "../src/core/addoncase_core.h"

using namespace addoncase;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-70s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

// Paths under Interface\AddOns -> content; names are case-sensitive, so two
// folders may differ only by case (a case-sensitive NTFS folder, Linux).
struct Tree {
    std::map<std::string, std::string> files;
    std::set<std::string> empty; // folders without files
    std::vector<std::string> reads;

    bool list(const std::string &path, std::vector<std::string> &dirs, std::vector<std::string> &out) {
        const std::string pre = path.empty() ? "" : path + "\\";
        std::set<std::string> d;
        if (path.empty()) d = empty;
        for (auto &f : files) {
            if (f.first.compare(0, pre.size(), pre) != 0) continue;
            std::string rest = f.first.substr(pre.size());
            size_t s = rest.find('\\');
            if (s == std::string::npos) out.push_back(rest);
            else d.insert(rest.substr(0, s));
        }
        dirs.assign(d.begin(), d.end());
        return path.empty() || !dirs.empty() || !out.empty();
    }
    // What the client registers for a folder.
    std::string given(const std::string &folder, Entry *out = nullptr, bool *differs = nullptr) {
        Entry e;
        bool d = addoncase::check(
            [this](const std::string &p, std::vector<std::string> &a, std::vector<std::string> &b) { return list(p, a, b); },
            [this](const std::string &path, size_t max, std::string &data) {
                reads.push_back(path);
                auto it = files.find(path);
                if (it == files.end()) return false;
                data = it->second.substr(0, max);
                return true;
            },
            folder, e);
        if (out) *out = e;
        if (differs) *differs = d;
        return d && e.verdict == RENAME ? e.name : folder;
    }
};

// One addon: folder, .toc name, code -> the name the client gets.
static std::string one(const char *folder, const char *toc, const char *code, Verdict *v = nullptr) {
    Tree t;
    t.files[std::string(folder) + "\\" + toc + ".toc"] = "## Interface: 11200\n";
    t.files[std::string(folder) + "\\main.lua"] = code;
    Entry e;
    std::string r = t.given(folder, &e);
    if (v) *v = e.verdict;
    return r;
}

int main() {
    printf("test_addoncase\n");
    Verdict v;

    // The reported case: pfQuest in a folder "pfquest".
    const char *pfquest = "if event == \"ADDON_LOADED\" then\n if arg1 == \"pfQuest\" or arg1 == \"pfQuest-tbc\" then";
    {
        Tree t;
        t.files["pfquest\\pfQuest.toc"] = "";
        t.files["pfquest\\pfQuest-tbc.toc"] = "";
        t.files["pfquest\\pfQuest-wotlk.toc"] = "";
        t.files["pfquest\\updatenotify.lua"] = pfquest;
        t.files["pfquest\\db\\units.lua"] = "big";
        t.files["pfquest-icons\\pfquest-icons.toc"] = "";
        t.files["pfUI\\pfUI.toc"] = "";
        t.files["pfUI\\pfUI.lua"] = "if arg1 == \"pfui\" then";
        t.files["NoToc\\x.lua"] = "";
        t.files["Other\\Else.toc"] = "";
        t.files["readme.txt"] = "";
        t.empty.insert("Blizzard_AuctionUI"); // from the MPQs: an empty folder on disk
        check("right case, no .toc, other .toc, Blizzard folder: untouched, code not read",
              t.given("pfUI") == "pfUI" && t.given("NoToc") == "NoToc" && t.given("Other") == "Other" &&
                  t.given("Blizzard_AuctionUI") == "Blizzard_AuctionUI" && t.given("pfquest-icons") == "pfquest-icons" &&
                  t.reads.empty());
        Entry e;
        check("pfquest gets pfQuest, same length", t.given("pfquest", &e) == "pfQuest" && e.name.size() == e.folder.size());
        check("reading stops at the first comparison", t.reads.size() == 1 && t.reads[0] == "pfquest\\updatenotify.lua");
        check("no such folder, empty name", t.given("gone") == "gone" && t.given("").empty());
    }

    // Which of the two is right.
    check("Rabuffs\\RABuffs.toc, only paths in the code: RABuffs",
          one("Rabuffs", "RABuffs", "SetTexture(\"Interface\\\\AddOns\\\\RABuffs\\\\bar.tga\")") == "RABuffs");
    check("no trace in the code: the .toc's", one("dbm", "DBM", "x = 1") == "DBM");
    check("the .toc's name in a variable", one("foobar", "FooBar", "local ADDON = 'FooBar'\nif arg1 == ADDON") == "FooBar");
    check("a wrong .toc, the code compares with the folder's name",
          one("AtlasLoot", "Atlasloot", "if ( arg1 ~= 'AtlasLoot' ) then", &v) == "AtlasLoot" && v == CODE);
    check("same, the name on the left", one("AtlasLoot", "Atlasloot", "\"AtlasLoot\"==arg1", &v) == "AtlasLoot" && v == CODE);
    check("same, the folder's name in a variable",
          one("AtlasLoot", "Atlasloot", "local A = \"AtlasLoot\"", &v) == "AtlasLoot" && v == CODE);
    check("compared with both: the .toc's",
          one("pfquest", "pfQuest", "if strlower(m) == \"pfquest\" then\nif arg1 == \"pfQuest\" then") == "pfQuest");
    check("folder's spelling as a slash command, .toc's compared",
          one("pfquest", "pfQuest", "SlashCmdList[\"pfquest\"] = f\nif arg1 == \"pfQuest\" then") == "pfQuest");
    check("a .toc in lower case, no comparison: the folder's",
          one("AtlasLoot", "atlasloot", "SlashCmdList[\"atlasloot\"] = f", &v) == "AtlasLoot" && v == LOWER_TOC);
    check("a .toc in lower case, the code compares with it: the .toc's",
          one("Aux-Addon", "aux-addon", "if arg1 == 'aux-addon' then") == "aux-addon");
    check("the name inside a longer string or word does not count",
          one("foobar", "FooBar", "msg = \"foobar is loaded\" x.foobar = 1 y = \"myfoobar\"") == "FooBar");
    check("an XML script counts",
          [] {
              Tree t;
              t.files["AtlasLoot\\ATLASLOOT.TOC"] = "";
              t.files["AtlasLoot\\ui\\Frame.XML"] = "<OnEvent>if arg1 == \"AtlasLoot\" then</OnEvent>";
              Entry e;
              return t.given("AtlasLoot", &e) == "AtlasLoot" && e.verdict == CODE;
          }());

    // Two names that differ only by case.
    {
        Tree t;
        t.files["pfquest\\pfQuest.toc"] = "";
        t.files["pfquest\\a.lua"] = pfquest;
        t.files["pfQuest\\pfQuest.toc"] = "";
        t.files["dual\\Dual.toc"] = "";
        t.files["dual\\DUAL.toc"] = "";
        t.files["three\\Three.toc"] = "";
        t.files["three\\three.toc"] = "";
        Entry a, b;
        bool differs = true;
        check("two folders: both untouched", t.given("pfquest", &a) == "pfquest" && t.given("pfQuest") == "pfQuest" &&
                                                 a.verdict == TWO_FOLDERS);
        check("two .toc files: untouched", t.given("dual", &b) == "dual" && b.verdict == TWO_TOCS);
        check("a .toc with the folder's spelling beside another: untouched",
              t.given("three", nullptr, &differs) == "three" && !differs);
        check("no code read for them", t.reads.empty());
    }

    // Letters outside ASCII are not folded (nor by the client).
    check("accents: only ASCII letters may differ", one("\xC9PEE", "\xE9pee", "") == "\xC9PEE");
    check("accents: kept, ASCII corrected", one("\xC9pee", "\xC9PEE", "") == "\xC9PEE");

    // Edges of a file.
    check("a file that is only the comparison", one("a", "A", "\"A\"==x") == "A");
    check("cut files", one("ab", "AB", "==\"ab") == "AB" && one("ab", "AB", "ab\"") == "AB" && one("ab", "AB", "") == "AB");

    // The read cap.
    {
        Tree t;
        t.files["pfquest\\pfQuest.toc"] = "";
        t.files["pfquest\\a.lua"] = std::string(MAX_READ, ' ') + pfquest;
        t.files["pfquest\\b.lua"] = pfquest;
        Entry e;
        check("the read cap holds", t.given("pfquest", &e) == "pfQuest" && e.bytesRead == MAX_READ && t.reads.size() == 1);
    }

    printf(g_failures ? "test_addoncase: %d FAILED\n" : "test_addoncase: ok\n", g_failures);
    return g_failures ? 1 : 0;
}
