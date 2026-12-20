// The recordings list (src/modules/netrec_list.h, 1.0): DucielReplay_List never reads a
// recording on the game's thread; a background thread reads the new or changed ones, and
// what is known is kept in Replays\list.cache for the next game. Synthetic recordings in a
// temporary folder.
//
//   test_replaylist.exe                  the checks
//   test_replaylist.exe --bench <folder> copies the folder's *.bin to a temporary folder (the
//       folder itself is never written) and times the list there: every file read in full on
//       the calling thread (DucielReplay_List's first call in a game before 1.0), list()
//       without and with the index.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#include "../src/modules/netrec_list.h"

using namespace netrec;
using netrec_list::Item;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static double nowMs() {
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return t.QuadPart * 1000.0 / f.QuadPart;
}

// --- Synthetic recordings ---------------------------------------------------------------------
struct File {
    std::vector<uint8_t> d;
    File() {
        d.resize(HEADER_BYTES);
        writeHeader(d.data());
    }
    void rec(uint8_t type, uint64_t us, const void *body, uint32_t n) {
        size_t at = d.size();
        d.resize(at + HEAD_BYTES + n);
        writeHead(&d[at], type, n, us);
        if (n) memcpy(&d[at + HEAD_BYTES], body, n);
    }
    void packet(uint64_t us, uint16_t op, uint32_t extra = 4) {
        std::vector<uint8_t> b(10 + extra, 0);
        b[8] = (uint8_t)op, b[9] = (uint8_t)(op >> 8);
        rec(REC_PACKET, us, b.data(), (uint32_t)b.size());
    }
    void note(uint64_t us, uint8_t kind, const char *text) {
        std::vector<uint8_t> b(1 + strlen(text));
        b[0] = kind;
        memcpy(&b[1], text, strlen(text));
        rec(REC_NOTE, us, b.data(), (uint32_t)b.size());
    }
    void mark(uint64_t us, uint32_t id, const char *name = "") {
        std::vector<uint8_t> b(4 + strlen(name));
        memcpy(&b[0], &id, 4);
        memcpy(&b[4], name, strlen(name));
        rec(REC_MARK, us, b.data(), (uint32_t)b.size());
    }
};

static File recording(const char *character, int marks, size_t bytes) {
    File f;
    f.packet(1000000, SMSG_LOGIN_VERIFY_WORLD);
    f.note(1000000, NOTE_CHARACTER, character);
    f.note(1000000, NOTE_ZONE, "Blackrock Mountain"); // the zone left, still given after the loading screen
    f.note(1100000, NOTE_ZONE, "Molten Core");
    uint64_t us = 2000000;
    for (int i = 0; i < marks; i++) {
        f.mark(us, MARK_START, "Lucifron");
        us += 30000000;
        f.mark(us, MARK_STOP);
        us += 1000000;
    }
    while (f.d.size() < bytes) f.packet(us += 1000, 0x0A9, 200);
    f.note(us += 60000000, NOTE_ZONE, "Orgrimmar"); // ended outside the raid
    return f;
}

static bool writeFile(const std::string &path, const std::vector<uint8_t> &d) {
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) return false;
    bool ok = fwrite(d.data(), 1, d.size(), f) == d.size();
    fclose(f);
    return ok;
}

static std::string tempDir(const char *tag) {
    char t[MAX_PATH];
    GetTempPathA(MAX_PATH, t);
    char d[MAX_PATH];
    snprintf(d, sizeof d, "%sdreplay_%s_%lu\\", t, tag, GetCurrentProcessId());
    CreateDirectoryA(d, nullptr);
    return d;
}
static void removeDir(const std::string &dir) {
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileA((dir + fd.cFileName).c_str());
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(dir.c_str());
}

static bool waitIdle(netrec_list::Cache &c) {
    for (int i = 0; i < 2000; i++) {
        if (c.idle()) return true;
        Sleep(5);
    }
    return false;
}
static const Item *findItem(const std::vector<Item> &v, const char *name) {
    for (const Item &it : v)
        if (strcmp(it.name, name) == 0) return &it;
    return nullptr;
}
static int countState(const std::vector<Item> &v, netrec_list::State s) {
    int n = 0;
    for (const Item &it : v) n += it.state == s;
    return n;
}

static void testList() {
    printf("The recordings list:\n");
    std::string dir = tempDir("list");
    const char *names[5] = {"2026-12-01_100000.bin", "2026-12-02_100000.bin", "2026-12-03_100000.bin",
                            "2026-12-04_100000.bin", "2026-12-05_100000.bin"};
    for (int i = 0; i < 5; i++) writeFile(dir + names[i], recording(i == 4 ? "Duciel - Nordanaar" : "Alt", i, 20000).d);
    writeFile(dir + "2026-11-30_090000.bin", std::vector<uint8_t>(64, 0x55)); // not a recording
    writeFile(dir + "bench.txt", std::vector<uint8_t>(10, 'x'));

    auto *c1 = new netrec_list::Cache; // a game (never deleted: its thread lives on)
    c1->init(dir.c_str());
    std::vector<Item> items;
    int n = c1->list(&items, nullptr);
    check("first list: the 6 *.bin, newest first, none read yet",
          n == 6 && strcmp(items[0].name, names[4]) == 0 && countState(items, netrec_list::PENDING) == 6);
    check("read in the background", waitIdle(*c1) && c1->reads() == 6 && c1->seq() == 6);
    c1->list(&items, nullptr);
    const Item *a = findItem(items, names[4]);
    check("then known: character, zone, marks",
          countState(items, netrec_list::READY) == 6 && a && a->info.ok && a->info.mark_count == 8 &&
              strcmp(a->info.character, "Duciel - Nordanaar") == 0 && strcmp(a->info.zone, "Molten Core") == 0);
    const Item *junk = findItem(items, "2026-11-30_090000.bin");
    check("a file that is not a recording: known as such", junk && junk->state == netrec_list::READY && !junk->info.ok);
    c1->list(&items, nullptr);
    Sleep(50);
    check("nothing changed: nothing read again", waitIdle(*c1) && c1->reads() == 6);
    check("the index written", GetFileAttributesA((dir + netrec_list::INDEX_NAME).c_str()) != INVALID_FILE_ATTRIBUTES);

    // The next game: everything known from the index, nothing read.
    auto *c2 = new netrec_list::Cache;
    c2->init(dir.c_str());
    double t0 = nowMs();
    c2->list(&items, nullptr);
    double ms = nowMs() - t0;
    printf("  (next game's first list: %.2f ms)\n", ms);
    check("next game: all known at once from list.cache",
          c2->loadedIndex() && countState(items, netrec_list::READY) == 6 && findItem(items, names[4])->info.mark_count == 8);
    Sleep(50);
    check("next game: nothing read", waitIdle(*c2) && c2->reads() == 0);

    // A recording changed (appended to): its last reading shown while it is read again.
    File more = recording("Alt", 1, 20000);
    more.mark(900000000, MARK_START, "Ragnaros");
    writeFile(dir + names[1], more.d);
    c2->list(&items, nullptr);
    const Item *b = findItem(items, names[1]);
    check("changed: its last reading listed meanwhile", b && b->state == netrec_list::READY && b->info.mark_count == 2);
    waitIdle(*c2);
    c2->list(&items, nullptr);
    b = findItem(items, names[1]);
    check("changed: read again", c2->reads() == 1 && b->info.mark_count == 3 && c2->seq() == 1);
    // Changed again within RESCAN_MS (another game recording into the folder): not read again yet.
    more.mark(950000000, MARK_STOP);
    writeFile(dir + names[1], more.d);
    c2->list(&items, nullptr);
    Sleep(50);
    waitIdle(*c2);
    c2->list(&items, nullptr);
    b = findItem(items, names[1]);
    check("changed again at once: last reading kept, not read again",
          c2->reads() == 1 && b->state == netrec_list::READY && b->info.mark_count == 3 && b->size == more.d.size());

    // The file being recorded: listed, never read.
    writeFile(dir + "2026-12-06_100000.bin", recording("Duciel - Nordanaar", 0, 20000).d);
    c2->list(&items, "2026-12-06_100000.bin");
    Sleep(50);
    waitIdle(*c2);
    check("the recording in progress: listed first, not read",
          strcmp(items[0].name, "2026-12-06_100000.bin") == 0 && items[0].state == netrec_list::PENDING &&
              c2->reads() == 1);
    // Stopped: read at once.
    c2->list(nullptr, nullptr);
    waitIdle(*c2);
    c2->list(&items, nullptr);
    check("stopped: read, then listed", c2->reads() == 2 && items[0].state == netrec_list::READY && items[0].info.ok);

    // Deleted: gone from the list and from the index.
    DeleteFileA((dir + names[0]).c_str());
    n = c2->list(&items, nullptr);
    waitIdle(*c2);
    auto *c3 = new netrec_list::Cache;
    c3->init(dir.c_str());
    c3->list(&items, nullptr);
    check("deleted: gone from the list and the index", n == 6 && !findItem(items, names[0]) && c3->indexEntries() == 6);

    // An index of an earlier version (1: its zones are the last noted): ignored, read again.
    FILE *ix = fopen((dir + netrec_list::INDEX_NAME).c_str(), "r+b");
    uint32_t old = 1;
    check("index opened", ix && fseek(ix, 4, SEEK_SET) == 0 && fwrite(&old, 4, 1, ix) == 1);
    if (ix) fclose(ix);
    auto *c5 = new netrec_list::Cache;
    c5->init(dir.c_str());
    c5->list(&items, nullptr);
    check("old index: ignored, all read again", !c5->loadedIndex() && waitIdle(*c5) && c5->reads() == 6);
    c5->list(&items, nullptr);
    const Item *z = findItem(items, names[4]);
    check("a raid recording ended outside: listed in the raid", z && strcmp(z->info.zone, "Molten Core") == 0);

    // A damaged index: ignored, the files read again.
    writeFile(dir + netrec_list::INDEX_NAME, std::vector<uint8_t>(40, 7));
    auto *c4 = new netrec_list::Cache;
    c4->init(dir.c_str());
    c4->list(&items, nullptr);
    check("damaged index: ignored, all read again",
          !c4->loadedIndex() && countState(items, netrec_list::PENDING) == 6 && waitIdle(*c4) && c4->reads() == 6);
    removeDir(dir);
}

// 100 recordings: the list's cost on the calling thread, before and after.
static void testMany() {
    printf("100 recordings of 1 MB:\n");
    std::string dir = tempDir("many");
    File f = recording("Duciel - Nordanaar", 3, 1 << 20);
    char name[64];
    for (int i = 0; i < 100; i++) {
        snprintf(name, sizeof name, "2026-11-%02d_%06d.bin", 1 + i % 28, 100000 + i);
        writeFile(dir + name, f.d);
    }
    netrec_list::Listed found[netrec_list::MAX];
    double t0 = nowMs();
    int n = netrec_list::listFolder(dir.c_str(), found);
    int ok = 0;
    for (int i = 0; i < n; i++) {
        FileInfo fi;
        ok += netrec_list::readInfo((dir + found[i].name).c_str(), &fi) && fi.ok;
    }
    double before = nowMs() - t0;
    auto *c = new netrec_list::Cache;
    c->init(dir.c_str());
    std::vector<Item> items;
    t0 = nowMs();
    c->list(&items, nullptr);
    double first = nowMs() - t0;
    bool idle = waitIdle(*c);
    auto *c2 = new netrec_list::Cache;
    c2->init(dir.c_str());
    t0 = nowMs();
    c2->list(&items, nullptr);
    double indexed = nowMs() - t0;
    printf("  every file read on the calling thread (before 1.0): %.1f ms\n", before);
    printf("  list(), no index (files read in the background): %.2f ms\n", first);
    printf("  list(), the next game (list.cache): %.2f ms\n", indexed);
    check("100 listed, read in the background, all known from the index",
          n == 100 && ok == 100 && idle && c->reads() == 100 && countState(items, netrec_list::READY) == 100);
    removeDir(dir);
}

static int bench(const char *src) {
    std::string from = src;
    if (from.back() != '\\' && from.back() != '/') from += '\\';
    std::string dir = tempDir("bench");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((from + "*.bin").c_str(), &fd);
    int files = 0;
    double mb = 0;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (CopyFileA((from + fd.cFileName).c_str(), (dir + fd.cFileName).c_str(), FALSE)) {
                files++;
                mb += (((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow) / 1048576.0;
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    printf("%d recordings, %.0f MB, copied to %s\n", files, mb, dir.c_str());
    for (int pass = 0; pass < 3; pass++) {
        netrec_list::Listed found[netrec_list::MAX];
        double t0 = nowMs();
        int n = netrec_list::listFolder(dir.c_str(), found);
        for (int i = 0; i < n; i++) {
            FileInfo fi;
            netrec_list::readInfo((dir + found[i].name).c_str(), &fi);
        }
        printf("  before 1.0, every file read on the game's thread (pass %d): %.1f ms\n", pass + 1, nowMs() - t0);
    }
    auto *c = new netrec_list::Cache;
    c->init(dir.c_str());
    std::vector<Item> items;
    double t0 = nowMs();
    c->list(&items, nullptr);
    printf("  1.0, first list without list.cache: %.2f ms on the game's thread", nowMs() - t0);
    waitIdle(*c);
    printf(", %.0f ms in the background\n", nowMs() - t0);
    for (int pass = 0; pass < 3; pass++) {
        auto *c2 = new netrec_list::Cache;
        c2->init(dir.c_str());
        t0 = nowMs();
        c2->list(&items, nullptr);
        double a = nowMs() - t0;
        t0 = nowMs();
        c2->list(&items, nullptr);
        printf("  1.0, a game's first list with list.cache: %.2f ms, the next one: %.2f ms\n", a, nowMs() - t0);
    }
    removeDir(dir);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "--bench") == 0) return bench(argv[2]);
    testList();
    testMany();
    if (g_failures) {
        printf("test_replaylist: %d FAILED\n", g_failures);
        return 1;
    }
    printf("test_replaylist: all passed\n");
    return 0;
}
