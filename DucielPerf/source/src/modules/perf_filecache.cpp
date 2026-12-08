// MPQ file-lookup cache for File_FindInArchive (0x6549a0).
// Re-implementation of WeirdUtils src/weirdperformance/filecache.zig.
//
// File_FindInArchive walks the chain of open MPQ archives and hashes the
// file name in each until it finds the file. The result for a given name does
// not change during a session, so we remember it:
//   positive entries: outer archive, inner archive, block-table index
//   negative entries: "not in any archive" (only for searches of all archives)
// Archive handles are re-validated on every hit (0x650780) and the block
// entry pointer is recomputed from the archive's current block table, so a
// closed or reloaded archive falls back to the real lookup.
//
// Differences from WeirdUtils: the cache is protected by an SRW lock (the
// game also looks files up from its loading threads), and is allocated once.
//
// Layout: 32768 sets x 2 ways, LRU per set, full names stored and compared.
#include <string.h>

#include "../core/core.h"
#include "../core/game.h"
#include "framestats.h"
#include "perf.h"

namespace perf {
namespace {

constexpr uintptr_t ADDR_FILE_FIND_IN_ARCHIVE = 0x6549a0; // __fastcall(arch, name, [flags, inner*, outer*, block*, diskPath*])
constexpr uintptr_t FN_VALIDATE_ARCHIVE = 0x650780;       // __fastcall(archive, 0) -> archive or 0
constexpr uintptr_t FN_SET_LAST_ERROR = 0x64e850;         // __stdcall(code)
constexpr uintptr_t ARCHIVE_BLOCK_TABLE = 0x290;
constexpr uint32_t BLOCK_ENTRY_SIZE = 0x2C;

constexpr uint32_t NAME_MAX = 128; // longest name in the client's MPQs is 122
constexpr uint32_t NUM_SETS = 32768;
constexpr uint32_t WAYS = 2;

struct Entry {
    uint32_t outer, inner, block_index;
    uint8_t negative;
    uint8_t name_len; // 0 = empty
    char name[NAME_MAX];
};

struct Set {
    Entry way[WAYS];
    uint8_t lru; // way to evict next
};

Set *g_sets;
SRWLOCK g_lock = SRWLOCK_INIT;

typedef uint32_t(__fastcall *FileFindFn)(uint32_t arch, const char *name, uint32_t flags, uint32_t *out_inner,
                                         uint32_t *out_outer, uint32_t *out_block, uint32_t out_disk_path);
FileFindFn o_fileFind;

uint32_t hashName(const char *s, size_t *len_out) {
    uint32_t h = 0x811c9dc5; // FNV-1a
    size_t n = 0;
    for (; s[n]; n++) {
        h ^= (uint8_t)s[n];
        h *= 0x01000193;
    }
    *len_out = n;
    return h ^ (h >> 16);
}

// Copies the matching entry to *out. Returns false on miss.
bool lookup(uint32_t h, const char *name, size_t len, Entry *out) {
    if (len == 0 || len > NAME_MAX) return false;
    Set &set = g_sets[h & (NUM_SETS - 1)];
    bool found = false;
    AcquireSRWLockExclusive(&g_lock); // exclusive: a hit updates the LRU bit
    for (uint32_t w = 0; w < WAYS; w++) {
        const Entry &e = set.way[w];
        if (e.name_len == len && memcmp(e.name, name, len) == 0) {
            *out = e;
            set.lru = (uint8_t)(w ^ 1);
            found = true;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    return found;
}

void insert(uint32_t h, const char *name, size_t len, uint32_t outer, uint32_t inner, uint32_t block, bool negative) {
    if (len == 0 || len > NAME_MAX) return;
    uint32_t block_index = 0;
    if (block != 0 && inner != 0) {
        uint32_t base = rd<uint32_t>(inner + ARCHIVE_BLOCK_TABLE);
        if (base != 0 && block >= base) block_index = (block - base) / BLOCK_ENTRY_SIZE;
    }
    Set &set = g_sets[h & (NUM_SETS - 1)];
    AcquireSRWLockExclusive(&g_lock);
    uint32_t target = set.lru;
    for (uint32_t w = 0; w < WAYS; w++) {
        if (set.way[w].name_len == len && memcmp(set.way[w].name, name, len) == 0) {
            target = w; // refresh an existing entry
            break;
        }
        if (set.way[w].name_len == 0) target = w;
    }
    Entry &e = set.way[target];
    e.outer = outer;
    e.inner = inner;
    e.block_index = block_index;
    e.negative = negative ? 1 : 0;
    memcpy(e.name, name, len);
    e.name_len = (uint8_t)len;
    set.lru = (uint8_t)(target ^ 1);
    ReleaseSRWLockExclusive(&g_lock);
}

uint32_t validArchive(uint32_t a) {
    return a ? fn<uint32_t(__fastcall *)(uint32_t, uint32_t)>(FN_VALIDATE_ARCHIVE)(a, 0) : 0;
}

uint32_t blockEntry(uint32_t archive, uint32_t index) {
    if (!archive) return 0;
    uint32_t base = rd<uint32_t>(archive + ARCHIVE_BLOCK_TABLE);
    return base ? base + index * BLOCK_ENTRY_SIZE : 0;
}

// Fills the outputs from a positive entry. Returns false if an archive is no
// longer valid (caller then does the real lookup).
bool serveHit(const Entry &e, uint32_t *out_inner, uint32_t *out_outer, uint32_t *out_block) {
    uint32_t outer = 0, inner = 0;
    if (out_outer && e.outer) {
        outer = validArchive(e.outer);
        if (!outer) return false;
    }
    if (out_inner && e.inner) {
        inner = validArchive(e.inner);
        if (!inner) return false;
    }
    if (out_outer) *out_outer = outer;
    if (out_inner) *out_inner = inner;
    if (out_block) *out_block = blockEntry(e.inner, e.block_index);
    return true;
}

uint32_t fileFindImpl(uint32_t arch, const char *name, uint32_t flags, uint32_t *out_inner,
                                   uint32_t *out_outer, uint32_t *out_block, uint32_t out_disk_path) {
    if (!name) return o_fileFind(arch, name, flags, out_inner, out_outer, out_block, out_disk_path);

    size_t len;
    uint32_t h = hashName(name, &len);
    Entry e;
    if (lookup(h, name, len, &e)) {
        if (e.negative) {
            if (arch == 0) {
                if (out_outer) *out_outer = 0;
                if (out_inner) *out_inner = 0;
                if (out_block) *out_block = 0;
                fn<void(__stdcall *)(uint32_t)>(FN_SET_LAST_ERROR)(2); // file not found
                return 0;
            }
        } else if (arch == 0 ? out_outer != nullptr : (arch == e.outer || arch == e.inner)) {
            if (serveHit(e, out_inner, out_outer, out_block)) return 1;
        }
    }

    uint32_t ret = o_fileFind(arch, name, flags, out_inner, out_outer, out_block, out_disk_path);
    if (arch != 0 && ret == 1 && out_inner && out_block) insert(h, name, len, arch, *out_inner, *out_block, false);
    else if (arch == 0 && ret == 0) insert(h, name, len, 0, 0, 0, true);
    return ret;
}

uint32_t __fastcall fileFindDetour(uint32_t arch, const char *name, uint32_t flags, uint32_t *out_inner,
                                   uint32_t *out_outer, uint32_t *out_block, uint32_t out_disk_path) {
    int64_t t = fstats::begin(fstats::FILE_FIND);
    uint32_t r = g_sw_filecache.on ? fileFindImpl(arch, name, flags, out_inner, out_outer, out_block, out_disk_path)
                                   : o_fileFind(arch, name, flags, out_inner, out_outer, out_block, out_disk_path);
    fstats::end(fstats::FILE_FIND, t);
    return r;
}

} // namespace

Switch g_sw_filecache;

bool installFileCache() {
    if (!config_int("filecache", 1)) {
        LOG("perf: file cache off (filecache=0 in ducielperf.cfg)");
        return false;
    }
    g_sets = (Set *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(Set) * NUM_SETS);
    if (!g_sets) {
        LOG("perf: file cache allocation failed");
        return false;
    }
    g_sw_filecache.installed = g_sw_filecache.on =
        hook(ADDR_FILE_FIND_IN_ARCHIVE, &fileFindDetour, &o_fileFind, "File_FindInArchive");
    return g_sw_filecache.installed;
}

} // namespace perf
