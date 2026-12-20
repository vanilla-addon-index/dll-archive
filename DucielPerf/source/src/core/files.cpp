// In-memory file serving and embedded addon registration.
// Port of WeirdUtils src/main.zig (file hooks) and src/addons.zig.
//
// The game reads files through several layers; embedded files must be
// visible at each of them:
//   LoadFileWithTextureResourceFallback (0x648620)  - textures, addon files
//   openFileWithOptions (0x6477c0) + GetFileSize / ReadFile / Cleanup
//                                               - Storm file I/O (M2 models)
//   loadModelFromFileAsync (0x71d4e0)           - M2 async pipeline
//   CheckFileExistence (0x654DD0)               - "does this file exist?"
// Fake file contexts are tagged: type==0, handle(+0x04)==NULL, data(+0x30)!=0.
#include "files.h"

#include "addoncase.h"

#include <string.h>

#include "../modules/framestats.h"
#include "../modules/modules.h"
#include "core.h"
#include "embedded.h"
#include "game.h"

static const char *const ALLOC_TAG = "ducielperf";

// --- Lookup ----------------------------------------------------------------------

static inline char fold(char c) {
    if (c >= 'A' && c <= 'Z') return (char)(c + 32);
    if (c == '/') return '\\';
    return c;
}

bool filePathEquals(const char *a, const char *b) {
    for (;; a++, b++) {
        if (fold(*a) != fold(*b)) return false;
        if (*a == 0) return true;
    }
}

const EmbeddedFile *findEmbeddedFile(const char *path) {
    if (path == nullptr) return nullptr;
    for (size_t i = 0; i < g_embedded_file_count; i++) {
        const EmbeddedFile &f = g_embedded_files[i];
        if (f.module >= 0 && !g_module_active[f.module]) continue;
        if (filePathEquals(path, f.path)) return &f;
    }
    if (g_module_active[MOD_WORLDMARKERS])
        if (const EmbeddedFile *f = worldmarkers::findTopFile(path)) return f; // 0.9.59: markers on top
    return models::findGeneratedFile(path); // generated rings (Spells\DPRing*)
}

// --- Game function wrappers ----------------------------------------------------------

static uint8_t *allocGameBuffer(uint32_t size) {
    // SMemAlloc: __stdcall(size, srcName, srcLine, flags)
    return (uint8_t *)fn<void *(__stdcall *)(uint32_t, const char *, uint32_t, uint32_t)>(0x6462E0)(
        size, ALLOC_TAG, 0, 0);
}

static void initFileContext(uint8_t *ctx, uint32_t type) {
    // __thiscall(ctx, type)
    fn<void(__fastcall *)(uint8_t *, int, uint32_t)>(0x647290)(ctx, 0, type);
}

static bool isFakeFileContext(uint32_t ctx) {
    if (ctx < 0x10000) return false;
    return rd<uint32_t>(ctx) == 0 && rd<uint32_t>(ctx + 0x04) == 0 && rd<uint32_t>(ctx + 0x30) != 0;
}

// --- Hook: LoadFileWithTextureResourceFallback (0x648620), __stdcall, 7 args ---------

typedef uint32_t(__stdcall *LoadFileFn)(uint32_t, const char *, uint8_t **, uint32_t *, uint32_t, uint32_t, uint32_t);
static LoadFileFn o_loadFile;

static uint32_t __stdcall loadFileDetour(uint32_t unk, const char *path, uint8_t **buf_out, uint32_t *size_out,
                                         uint32_t extra_alloc, uint32_t flags, uint32_t async_ptr) {
    if (const EmbeddedFile *f = findEmbeddedFile(path)) {
        uint32_t len = (uint32_t)f->size();
        uint8_t *buf = allocGameBuffer(len + extra_alloc);
        if (!buf) return 0;
        memcpy(buf, f->data, len);
        if (extra_alloc) memset(buf + len, 0, extra_alloc);
        *buf_out = buf;
        if (size_out) *size_out = len;
        DLOG("served embedded: %s (%u bytes)", path, len);
        return 1;
    }
    return o_loadFile(unk, path, buf_out, size_out, extra_alloc, flags, async_ptr);
}

// --- Hook: openFileWithOptions (0x6477c0), __stdcall, 4 args --------------------------

typedef uint32_t(__stdcall *OpenFileFn)(uint32_t, const char *, uint32_t, uint32_t *);
static OpenFileFn o_openFile;

static uint32_t __stdcall openFileDetour(uint32_t archive, const char *path, uint32_t flags, uint32_t *handle_out) {
    if (const EmbeddedFile *f = findEmbeddedFile(path)) {
        uint8_t *ctx = allocGameBuffer(0x60);
        if (!ctx) {
            *handle_out = 0;
            return 0;
        }
        memset(ctx, 0, 0x60);
        initFileContext(ctx, 0);
        wr<uint32_t>((uintptr_t)ctx + 0x30, (uint32_t)(uintptr_t)f->data);
        wr<uint32_t>((uintptr_t)ctx + 0x34, (uint32_t)f->size());
        size_t plen = strlen(path) + 1;
        if (uint8_t *pbuf = allocGameBuffer((uint32_t)plen)) {
            memcpy(pbuf, path, plen);
            wr<uint32_t>((uintptr_t)ctx + 0x0C, (uint32_t)(uintptr_t)pbuf);
        }
        *handle_out = (uint32_t)(uintptr_t)ctx;
        DLOG("fake ctx @%p: %s", ctx, path);
        return 2;
    }
    return o_openFile(archive, path, flags, handle_out);
}

// --- Hook: GetFileSizeFromHandle (0x6487f0), __stdcall, 2 args -------------------------

typedef uint32_t(__stdcall *GetFileSizeFn)(uint32_t, uint32_t *);
static GetFileSizeFn o_getFileSize;

static uint32_t __stdcall getFileSizeDetour(uint32_t ctx, uint32_t *high_out) {
    if (isFakeFileContext(ctx)) {
        if (high_out) *high_out = 0;
        return rd<uint32_t>(ctx + 0x34);
    }
    return o_getFileSize(ctx, high_out);
}

// --- Hook: ReadFileFromMultipleSources (0x648460), __stdcall, 6 args -------------------

typedef uint32_t(__stdcall *ReadFileFn)(uint32_t, uint8_t *, uint32_t, uint32_t *, uint32_t, uint32_t);
static ReadFileFn o_readFile;

static uint32_t __stdcall readFileDetour(uint32_t ctx, uint8_t *buffer, uint32_t size, uint32_t *read_out,
                                         uint32_t async_ptr, uint32_t p6) {
    if (isFakeFileContext(ctx)) {
        uint32_t data = rd<uint32_t>(ctx + 0x30);
        uint32_t data_size = rd<uint32_t>(ctx + 0x34);
        uint32_t n = size < data_size ? size : data_size;
        memcpy(buffer, (const void *)(uintptr_t)data, n);
        if (read_out) *read_out = n;
        if (async_ptr) {
            uint32_t ev = rd<uint32_t>(async_ptr + 4);
            if (ev) SetEvent((HANDLE)(uintptr_t)ev);
        }
        return 1;
    }
    int64_t t = fstats::begin(fstats::FILE_READ);
    uint32_t r = o_readFile(ctx, buffer, size, read_out, async_ptr, p6);
    fstats::end(fstats::FILE_READ, t, size);
    return r;
}

// CleanupFileHandleResources (0x648730), __stdcall(ctx). Not hooked: it
// already handles fake contexts correctly (NULL-safe checks, then frees).
static void cleanupFileHandle(uint32_t ctx) { fn<void(__stdcall *)(uint32_t)>(0x648730)(ctx); }

// --- Hook: loadModelFromFileAsync (0x71d4e0), __thiscall(model, fileHandle, useCallback) -

typedef uint32_t(__fastcall *LoadModelFn)(uint32_t, int, uint32_t, uint32_t);
static LoadModelFn o_loadModel;

static uint32_t __fastcall loadModelDetour(uint32_t model, int edx, uint32_t file_handle, uint32_t use_callback) {
    if (isFakeFileContext(file_handle)) {
        uint32_t data = rd<uint32_t>(file_handle + 0x30);
        uint32_t data_size = rd<uint32_t>(file_handle + 0x34);

        uint32_t flags = rd<uint32_t>(model + 0x08);
        wr<uint32_t>(model + 0x08, use_callback ? (flags | 2) : (flags & ~2u));
        wr<uint32_t>(model + 0x134, data_size);

        // Model buffer allocator (named setCullMode in the original): __fastcall(size) -> buffer
        uint32_t buffer = fn<uint32_t(__fastcall *)(uint32_t)>(0x71f9a0)(data_size);
        if (buffer == 0) return 0;
        wr<uint32_t>(model + 0x130, buffer);
        memcpy((void *)(uintptr_t)buffer, (const void *)(uintptr_t)data, data_size);
        wr<uint32_t>(model + 0x0C, 0); // no async task

        // Same order as the game's onModelLoadComplete: close the file context
        // before processLoadedModelData, which starts texture loads.
        cleanupFileHandle(file_handle);
        fn<uint32_t(__fastcall *)(uint32_t)>(0x71d640)(model); // processLoadedModelData
        DLOG("sync-loaded embedded model (%u bytes)", data_size);
        return 1;
    }
    int64_t t = fstats::begin(fstats::MODEL_OPEN);
    uint32_t r = o_loadModel(model, edx, file_handle, use_callback);
    fstats::end(fstats::MODEL_OPEN, t);
    return r;
}

// --- Hook: CheckFileExistence (0x654DD0), __fastcall(name, flags, [out]) ----------------
// Without it, embedded addons' Bindings.xml are skipped at load time.

typedef uint32_t(__fastcall *CheckFileExistenceFn)(const char *, uint32_t, uint32_t);
static CheckFileExistenceFn o_checkFileExistence;

static uint32_t __fastcall checkFileExistenceDetour(const char *name, uint32_t flags, uint32_t out) {
    if (name && findEmbeddedFile(name)) return 1;
    return o_checkFileExistence(name, flags, out);
}

// File_FindInArchive (0x6549a0) has two conditional jumps that skip the call
// to CheckFileExistence; NOP them so the hook above always runs.
static void nopFileExistenceGates() {
    static const uint8_t nops[2] = {0x90, 0x90};
    if (rd<uint8_t>(0x654b5c) == 0x74 && rd<uint8_t>(0x654b5d) == 0x25) patch_bytes(0x654b5c, nops, 2);
    if (rd<uint8_t>(0x654b6a) == 0x75 && rd<uint8_t>(0x654b6b) == 0x17) patch_bytes(0x654b6a, nops, 2);
}

// --- Hook: SetupAddonProcessing (0x51C740), __fastcall(mgr) -----------------------------
// After the game scans Interface\AddOns\, register the embedded addons.

typedef void(__fastcall *SetupAddonsFn)(uint32_t);
static SetupAddonsFn o_setupAddons;

static void hideAddonFromList(const char *name) {
    uint32_t list_base = rd<uint32_t>(0x00be1b64);
    uint32_t node = rd<uint32_t>(0x00be1b6c);
    while (node != 0 && (node & 1) == 0) {
        const char *node_name = (const char *)(uintptr_t)rd<uint32_t>(node + 0x14);
        if (node_name && strcmp(node_name, name) == 0) {
            wr<uint8_t>(node + 0x29, 1);
            return;
        }
        node = rd<uint32_t>(list_base + 4 + node);
    }
    LOG("could not find addon %s in the addon list", name);
}

static void __fastcall setupAddonsDetour(uint32_t mgr) {
    addoncase::scanBegin(); // forget the folder names corrected for the last list
    o_setupAddons(mgr);
    for (size_t i = 0; i < g_embedded_addon_count; i++) {
        const EmbeddedAddon &a = g_embedded_addons[i];
        if (a.module >= 0 && !g_module_active[a.module]) continue;
        fn<void(__fastcall *)(const char *)>(0x0051c9b0)(a.name); // LoadAddonTOC
        if (a.hidden) hideAddonFromList(a.name);
    }
}

// --- Install --------------------------------------------------------------------------

bool files_install() {
    bool ok = true;
    ok &= hook(0x648620, &loadFileDetour, &o_loadFile, "LoadFileWithTextureResourceFallback");
    ok &= hook(0x6477c0, &openFileDetour, &o_openFile, "openFileWithOptions");
    ok &= hook(0x6487f0, &getFileSizeDetour, &o_getFileSize, "GetFileSizeFromHandle");
    ok &= hook(0x648460, &readFileDetour, &o_readFile, "ReadFileFromMultipleSources");
    ok &= hook(0x71d4e0, &loadModelDetour, &o_loadModel, "loadModelFromFileAsync");
    ok &= hook(0x654DD0, &checkFileExistenceDetour, &o_checkFileExistence, "CheckFileExistence");
    ok &= hook(0x51C740, &setupAddonsDetour, &o_setupAddons, "SetupAddonProcessing");
    nopFileExistenceGates();
    return ok;
}
