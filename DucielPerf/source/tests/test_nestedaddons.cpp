// Test for the nested addon rules (src/core/nestedaddons_core.h): which packs
// are found in a fake Interface\AddOns tree, and how paths are rewritten.
#include <stdio.h>
#include <string.h>

#include <map>
#include <set>
#include <string>
#include <vector>

#include "../src/core/nestedaddons_core.h"

using namespace nested;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-62s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

// A fake tree: paths under Interface\AddOns ("A\B\file.toc"); folders implied.
struct Tree {
    std::set<std::string> files;
    std::set<std::string> extraDirs;
    int calls = 0;
    void file(const std::string &p) { files.insert(p); }
    bool operator()(const std::string &path, std::vector<std::string> &dirs, std::vector<std::string> &out) {
        calls++;
        std::string pre = path.empty() ? "" : path + "\\";
        std::set<std::string> d;
        bool found = path.empty();
        auto scan = [&](const std::string &p, bool isFile) {
            if (p.compare(0, pre.size(), pre) != 0) return;
            found = true;
            std::string rest = p.substr(pre.size());
            size_t s = rest.find('\\');
            if (s == std::string::npos) {
                if (isFile) out.push_back(rest);
                else d.insert(rest);
            } else {
                d.insert(rest.substr(0, s));
            }
        };
        for (const std::string &f : files) scan(f, true);
        for (const std::string &f : extraDirs) scan(f, false);
        for (const std::string &x : d) dirs.push_back(x);
        return found;
    }
};

static const Pack *find(const Map *m, const char *name) {
    for (int i = 0; i < m->n; i++)
        if (!strcmp(m->p[i].name, name)) return &m->p[i];
    return nullptr;
}

int main() {
    printf("test_nestedaddons\n");

    check("pack names", isPackOf("BigWigs", "BigWigs_MC") && isPackOf("BigWigs", "bigwigs_BWL") &&
                            !isPackOf("BigWigs", "BigWigs") && !isPackOf("BigWigs", "BigWigs_") &&
                            !isPackOf("BigWigs", "BigWigsMC") && !isPackOf("BigWigs", "Big_MC") &&
                            !isPackOf("", "_MC"));
    check("toc names", tocName("BigWigs_MC.toc") == "BigWigs_MC" && tocName("x.TOC") == "x" &&
                           tocName("x.lua").empty() && tocName(".toc").empty());

    // The BigWigs layout: packs in Raids\<X>, named by their .toc.
    Tree t;
    t.file("BigWigs\\BigWigs.toc");
    t.file("BigWigs\\Core.lua");
    t.file("BigWigs\\Raids\\MC\\BigWigs_MC.toc");
    t.file("BigWigs\\Raids\\MC\\Ragnaros.lua");
    t.file("BigWigs\\Raids\\BWL\\BigWigs_BWL.toc");
    t.file("BigWigs\\Raids\\AQ40\\BigWigs_AQ40.toc");
    t.file("BigWigs\\Raids\\Naxx\\BigWigs_Naxx.toc");
    t.file("BigWigs\\Raids\\Naxx\\Deep\\BigWigs_Deeper.toc"); // three levels in: not a pack
    t.file("BigWigs\\Libs\\AceLibrary\\AceLibrary.toc");      // not <A>_: not a pack
    t.file("BigWigs\\BigWigs_Extra\\BigWigs_Extra.toc");      // level 1
    t.file("BigWigs\\Raids\\Other\\SomethingElse_X.toc");     // another addon's name
    // A junction is already there for BWL: the real top-level folder wins.
    t.file("BigWigs_BWL\\BigWigs_BWL.toc");
    // Another addon with the same pack name inside: the first one found wins.
    t.file("pfUI\\pfUI.toc");
    t.file("pfUI\\modules\\pfUI_Modules.toc");
    t.file("pfUI\\libs\\a\\b.lua");
    t.extraDirs.insert("Empty");
    int listings = 0;
    Map *m = discover(std::ref(t), &listings);
    check("BigWigs_MC found in Raids\\MC", find(m, "BigWigs_MC") && !strcmp(find(m, "BigWigs_MC")->rel, "BigWigs\\Raids\\MC"));
    check("AQ40 and Naxx found", find(m, "BigWigs_AQ40") && find(m, "BigWigs_Naxx"));
    check("level-1 pack found", find(m, "BigWigs_Extra") && !strcmp(find(m, "BigWigs_Extra")->rel, "BigWigs\\BigWigs_Extra"));
    check("junction (real top-level folder) wins", !find(m, "BigWigs_BWL"));
    check("three levels in: not found", !find(m, "BigWigs_Deeper"));
    check("names of other addons not taken", !find(m, "SomethingElse_X") && !find(m, "AceLibrary"));
    check("other parents' packs found", find(m, "pfUI_Modules") && !strcmp(find(m, "pfUI_Modules")->rel, "pfUI\\modules"));
    check("exactly those packs", m->n == 5);
    check("listings counted", listings == t.calls && listings > 0);

    // Rewrite.
    char out[260];
    check("toc path", rewrite(m, "Interface\\AddOns\\BigWigs_MC\\BigWigs_MC.toc", out, sizeof out) &&
                          !strcmp(out, "Interface\\AddOns\\BigWigs\\Raids\\MC\\BigWigs_MC.toc"));
    check("file path, mixed case and slashes",
          rewrite(m, "interface/addons/bigwigs_mc/Ragnaros.lua", out, sizeof out) &&
              !strcmp(out, "Interface\\AddOns\\BigWigs\\Raids\\MC/Ragnaros.lua"));
    check("folder alone", rewrite(m, "Interface\\AddOns\\BigWigs_MC", out, sizeof out) &&
                              !strcmp(out, "Interface\\AddOns\\BigWigs\\Raids\\MC"));
    check("longer name not matched", !rewrite(m, "Interface\\AddOns\\BigWigs_MCX\\a.lua", out, sizeof out));
    check("parent not rewritten", !rewrite(m, "Interface\\AddOns\\BigWigs\\Core.lua", out, sizeof out));
    check("junction pack not rewritten", !rewrite(m, "Interface\\AddOns\\BigWigs_BWL\\BigWigs_BWL.toc", out, sizeof out));
    check("other paths untouched", !rewrite(m, "Textures\\x.blp", out, sizeof out) &&
                                       !rewrite(m, "Interface\\AddOn\\BigWigs_MC\\x", out, sizeof out) &&
                                       !rewrite(m, "WTF\\Account\\X\\SavedVariables\\BigWigs_MC.lua", out, sizeof out));
    strcpy(out, "keep");
    check("too long: false, out untouched",
          !rewrite(m, "Interface\\AddOns\\BigWigs_MC\\BigWigs_MC.toc", out, 30) && !strcmp(out, "keep"));
    check("no map / empty map", !rewrite(nullptr, "Interface\\AddOns\\BigWigs_MC\\a", out, sizeof out) &&
                                    !rewrite(new Map(), "Interface\\AddOns\\BigWigs_MC\\a", out, sizeof out));

    // No AddOns folder at all.
    auto none = [](const std::string &, std::vector<std::string> &, std::vector<std::string> &) { return false; };
    Map *e = discover(none);
    check("no AddOns folder: no packs", e->n == 0);

    // Many addons: the listing cap holds.
    Tree big;
    for (int i = 0; i < 3000; i++) big.file("A" + std::to_string(i) + "\\x\\y.lua");
    int bl = 0;
    discover(std::ref(big), &bl);
    check("listing cap", bl <= MAX_LISTINGS);

    printf(g_failures ? "test_nestedaddons: %d FAILED\n" : "test_nestedaddons: ok\n", g_failures);
    return g_failures ? 1 : 0;
}
