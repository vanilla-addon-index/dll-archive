// The recordings list (DucielReplay_List, 1.0): what a recording holds (its length, marks,
// character, zone: netrec::FileInfo) is only known by reading the whole file (scanFile), up
// to hundreds of MB. Read on the game's thread, the first opening of the window in a game
// froze it for up to 0.6 s. Now:
//
//   - list() only lists the folder (names, sizes, write times: no file is opened) and
//     answers from what is known; a recording not known yet (or changed) is listed PENDING
//     and read by a background thread (low CPU and I/O priority), which adds 1 to seq()
//     after each file: the addon then asks again.
//   - What is known is kept in Replays\list.cache (written by that thread after its reads),
//     so a new game knows every recording at once: only new or changed files are read.
//   - A file is known by its name, size and write time. One that changes again within
//     RESCAN_MS of its last read (another game recording into the same folder) keeps its
//     last reading until then, instead of being read over and over while it grows; one
//     that could not be read is tried again after RESCAN_MS.
//
// Win32 only, no game code: tested by tests/test_replaylist.cpp (also a benchmark on a
// folder of real recordings: test_replaylist.exe --bench <folder>).
#pragma once

#include <windows.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <vector>

#include "netrec_core.h"

namespace netrec_list {

constexpr int MAX = 100;               // the newest recordings listed (by name: the date)
constexpr DWORD RESCAN_MS = 30000;     // a file read less than this ago is not read again
constexpr uint32_t INDEX_VERSION = 1;  // + 1 when FileInfo or scanFile changes
constexpr const char *INDEX_NAME = "list.cache";

enum State : uint8_t {
    PENDING, // not known yet: being read
    READY,   // info is the file's (or, for a file that changed within RESCAN_MS, its last reading)
    FAILED,  // could not be read (opened elsewhere without sharing, gone): not listed
};

struct Item {
    char name[64];
    uint64_t size;  // now (the listing's)
    uint64_t mtime; // FILETIME
    State state;
    netrec::FileInfo info; // READY only (info.ok false: not a recording)
};

// One file's FileInfo, read in full (the file mapped, scanFile). The list's only reader; the
// benchmark also times it the way DucielReplay_List read every file before 1.0.
inline bool readInfo(const char *path, netrec::FileInfo *out) {
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    bool ok = false;
    if (GetFileSizeEx(f, &sz) && sz.QuadPart > 0 && (uint64_t)sz.QuadPart < (1ull << 31)) {
        HANDLE m = CreateFileMappingA(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
        const uint8_t *d = m ? (const uint8_t *)MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0) : nullptr;
        if (d) {
            *out = netrec::scanFile(d, (size_t)sz.QuadPart);
            ok = true;
            UnmapViewOfFile(d);
        }
        if (m) CloseHandle(m);
    } else if (sz.QuadPart == 0) { // just created elsewhere: not a recording yet
        memset(out, 0, sizeof *out);
        ok = true;
    }
    CloseHandle(f);
    return ok;
}

// The folder's *.bin (names under 64 characters), newest MAX, newest first. No file opened.
struct Listed {
    char name[64];
    uint64_t size, mtime;
};
inline int listFolder(const char *dir, Listed *out) {
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s*.bin", dir);
    int n = 0;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (strlen(fd.cFileName) >= sizeof out[0].name) continue;
            int i = n < MAX ? n++ : -1;
            if (i < 0) { // keep the newest MAX
                int oldest = 0;
                for (int j = 1; j < MAX; j++)
                    if (strcmp(out[j].name, out[oldest].name) < 0) oldest = j;
                if (strcmp(fd.cFileName, out[oldest].name) <= 0) continue;
                i = oldest;
            }
            strcpy(out[i].name, fd.cFileName);
            out[i].size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            out[i].mtime = ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    for (int i = 1; i < n; i++) // newest first
        for (int j = i; j > 0 && strcmp(out[j].name, out[j - 1].name) > 0; j--) {
            Listed t = out[j];
            out[j] = out[j - 1], out[j - 1] = t;
        }
    return n;
}

class Cache {
public:
    void init(const char *dir) {
        snprintf(dir_, sizeof dir_, "%s", dir);
        InitializeCriticalSection(&cs_);
        wake_ = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    }

    // Lists the folder (no file read here) into out (when given), newest first. skip: a file
    // not read (the one being recorded); it is listed PENDING.
    int list(std::vector<Item> *out, const char *skip) {
        if (!loaded_) loadIndex();
        static Listed found[MAX];
        int n = listFolder(dir_, found);
        bool wake = false;
        DWORD now = GetTickCount();
        EnterCriticalSection(&cs_);
        std::vector<Known> keep;
        keep.reserve(n);
        for (int i = 0; i < n; i++) {
            const Listed &l = found[i];
            if (skip && strcmp(l.name, skip) == 0) continue;
            Known *k = find(l.name);
            if (!k) {
                keep.emplace_back();
                Known &e = keep.back();
                memset(&e, 0, sizeof e);
                strcpy(e.name, l.name);
                e.size = l.size, e.mtime = l.mtime, e.pending = true;
                wake = true;
                continue;
            }
            keep.push_back(*k);
            Known &e = keep.back();
            if (e.pending) continue;
            if (e.have && e.size == l.size && e.mtime == l.mtime) continue; // known
            if (!e.never && now - e.read_at < RESCAN_MS) continue; // changed again, or unreadable: later
            e.size = l.size, e.mtime = l.mtime, e.pending = true;
            wake = true;
        }
        if (keep.size() != known_.size()) dirty_ = true, wake = true; // files gone: the index is written again
        known_.swap(keep);
        if (out) {
            out->resize(n);
            for (int i = 0; i < n; i++) {
                Item &it = (*out)[i];
                const Listed &l = found[i];
                memcpy(it.name, l.name, sizeof it.name);
                it.size = l.size, it.mtime = l.mtime;
                const Known *k = (skip && strcmp(l.name, skip) == 0) ? nullptr : find(l.name);
                if (k && k->have) it.state = READY, it.info = k->info;
                else it.state = (!k || k->pending) ? PENDING : FAILED;
            }
        }
        LeaveCriticalSection(&cs_);
        if (wake) {
            if (!thread_) thread_ = CreateThread(nullptr, 0, &worker, this, 0, nullptr);
            SetEvent(wake_);
        }
        return n;
    }

    uint32_t seq() const { return (uint32_t)seq_; } // + 1 after each file read
    uint32_t reads() const { return (uint32_t)reads_; }
    bool loadedIndex() const { return index_entries_ > 0; }
    int indexEntries() const { return index_entries_; }

    // Nothing left to read and the index written (tests, the benchmark).
    bool idle() {
        EnterCriticalSection(&cs_);
        bool busy = dirty_ || working_ || saving_;
        for (size_t i = 0; i < known_.size() && !busy; i++) busy = known_[i].pending;
        LeaveCriticalSection(&cs_);
        return !busy;
    }

private:
    struct Known {
        char name[64];
        uint64_t size, mtime; // as listed when it was (last) queued
        bool pending;         // to read
        bool have;            // info holds a reading
        bool never;           // from the index: its read time is unknown (no RESCAN_MS wait)
        DWORD read_at;        // GetTickCount of the last reading
        netrec::FileInfo info;
    };
    struct IndexHead {
        char magic[4]; // "DRLC"
        uint32_t version, entry_bytes, count;
    };
    struct IndexRec {
        char name[64];
        uint64_t size, mtime;
        netrec::FileInfo info;
    };

    char dir_[MAX_PATH];
    CRITICAL_SECTION cs_;
    HANDLE wake_ = nullptr, thread_ = nullptr;
    std::vector<Known> known_; // under cs_
    bool dirty_ = false;       // under cs_: the index is to be written
    bool working_ = false;     // under cs_: a file is being read
    bool saving_ = false;      // under cs_: the index is being written
    bool loaded_ = false;
    int index_entries_ = 0;
    volatile LONG seq_ = 0, reads_ = 0;

    Known *find(const char *name) {
        for (size_t i = 0; i < known_.size(); i++)
            if (strcmp(known_[i].name, name) == 0) return &known_[i];
        return nullptr;
    }

    void indexPath(char *out, size_t n) const { snprintf(out, n, "%s%s", dir_, INDEX_NAME); }

    void loadIndex() {
        loaded_ = true;
        char path[MAX_PATH];
        indexPath(path, sizeof path);
        HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return;
        IndexHead h;
        DWORD got = 0;
        if (ReadFile(f, &h, sizeof h, &got, nullptr) && got == sizeof h && memcmp(h.magic, "DRLC", 4) == 0 &&
            h.version == INDEX_VERSION && h.entry_bytes == sizeof(IndexRec) && h.count <= 4 * MAX) {
            std::vector<IndexRec> recs(h.count);
            DWORD want = (DWORD)(h.count * sizeof(IndexRec));
            if (!want || (ReadFile(f, recs.data(), want, &got, nullptr) && got == want)) {
                EnterCriticalSection(&cs_);
                for (uint32_t i = 0; i < h.count; i++) {
                    recs[i].name[sizeof recs[i].name - 1] = 0;
                    if (find(recs[i].name)) continue;
                    known_.emplace_back();
                    Known &k = known_.back();
                    memset(&k, 0, sizeof k);
                    memcpy(k.name, recs[i].name, sizeof k.name);
                    k.size = recs[i].size, k.mtime = recs[i].mtime;
                    k.have = true, k.never = true;
                    k.info = recs[i].info;
                }
                index_entries_ = (int)h.count;
                LeaveCriticalSection(&cs_);
            }
        }
        CloseHandle(f);
    }

    // Written whole to a file of this process, then moved over the index (games sharing the
    // folder never read half of one).
    void saveIndex() {
        EnterCriticalSection(&cs_);
        std::vector<IndexRec> recs;
        for (size_t i = 0; i < known_.size(); i++) {
            const Known &k = known_[i];
            if (!k.have || k.pending) continue;
            recs.emplace_back();
            IndexRec &r = recs.back();
            memset(&r, 0, sizeof r);
            memcpy(r.name, k.name, sizeof r.name);
            r.size = k.size, r.mtime = k.mtime, r.info = k.info;
        }
        dirty_ = false, saving_ = true;
        LeaveCriticalSection(&cs_);
        writeIndex(recs);
        EnterCriticalSection(&cs_);
        saving_ = false;
        LeaveCriticalSection(&cs_);
    }

    void writeIndex(const std::vector<IndexRec> &recs) {
        IndexHead h;
        memcpy(h.magic, "DRLC", 4);
        h.version = INDEX_VERSION, h.entry_bytes = sizeof(IndexRec), h.count = (uint32_t)recs.size();
        char path[MAX_PATH], tmp[MAX_PATH];
        indexPath(path, sizeof path);
        snprintf(tmp, sizeof tmp, "%s.%lu.tmp", path, GetCurrentProcessId());
        HANDLE f = CreateFileA(tmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return;
        DWORD w = 0;
        DWORD want = (DWORD)(recs.size() * sizeof(IndexRec));
        bool ok = WriteFile(f, &h, sizeof h, &w, nullptr) && w == sizeof h;
        if (ok && want) ok = WriteFile(f, recs.data(), want, &w, nullptr) && w == want;
        CloseHandle(f);
        if (!ok || !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) DeleteFileA(tmp);
    }

    static DWORD WINAPI worker(void *p) {
        SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN); // low CPU and I/O priority
        Cache *c = (Cache *)p;
        for (;;) {
            WaitForSingleObject(c->wake_, INFINITE);
            c->drain();
        }
    }

    void drain() {
        for (;;) {
            EnterCriticalSection(&cs_);
            Known *k = nullptr;
            for (size_t i = 0; i < known_.size() && !k; i++)
                if (known_[i].pending) k = &known_[i];
            char name[64];
            if (k) memcpy(name, k->name, sizeof name), working_ = true;
            bool save = !k && dirty_;
            LeaveCriticalSection(&cs_);
            if (!k) {
                if (save) saveIndex();
                return;
            }
            char path[MAX_PATH];
            snprintf(path, sizeof path, "%s%s", dir_, name);
            netrec::FileInfo fi;
            bool ok = readInfo(path, &fi);
            InterlockedIncrement(&reads_);
            EnterCriticalSection(&cs_);
            if (Known *e = find(name)) { // still listed (the list may have changed meanwhile)
                e->pending = false, e->never = false;
                e->read_at = GetTickCount();
                e->have = ok;
                if (ok) e->info = fi;
                dirty_ = true;
            }
            working_ = false;
            LeaveCriticalSection(&cs_);
            InterlockedIncrement(&seq_);
        }
    }
};

} // namespace netrec_list
