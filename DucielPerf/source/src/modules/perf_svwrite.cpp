// Buffered SavedVariables writing (see svwrite_core.h).
//
//   OsWriteFile        0x42A5D0  __fastcall(handle, data, [size, written*]), ret 8 -> BOOL (WriteFile)
//   OsCloseFile        0x42A4D0  __fastcall(handle)                  (CloseHandle)
//   WriteSavedVariable 0x7043F0  __fastcall(handle, name)            one "name = value" entry
// The addon-saving loop (0x51F7BB..0x51F81D) creates the file, calls
// 0x7043F0 for each variable, writes a final line ending and closes it.
// Only writes made inside 0x7043F0 on the main thread are buffered.
//
// Switch off with "svwrite=0" in ducielperf.cfg.
#include <string.h>

#include "../core/core.h"
#include "../core/game.h"
#include "perf.h"
#include "svwrite_core.h"
#include "../core/timing.h"

namespace perf {
namespace {

constexpr uintptr_t ADDR_OS_WRITE = 0x42A5D0;
constexpr uintptr_t ADDR_OS_CLOSE = 0x42A4D0;
constexpr uintptr_t ADDR_WRITE_VARIABLE = 0x7043F0;

typedef uint32_t(__fastcall *OsWriteFn)(uint32_t h, const char *data, uint32_t size, uint32_t *written);
typedef void(__fastcall *OsCloseFn)(uint32_t h);
typedef uint32_t(__fastcall *WriteVariableFn)(uint32_t h, const char *name);
OsWriteFn o_write;
OsCloseFn o_close;
WriteVariableFn o_writeVariable;

struct ClientApi {
    static bool write(uint32_t h, const char *data, uint32_t size) {
        uint32_t written = 0;
        return o_write(h, data, size, &written) != 0 && written == size;
    }
};

svwrite::Writer<ClientApi> g_writer;
DWORD g_main_tid; // thread that saves (set on first variable)
bool g_failure_logged;

uint32_t __fastcall writeDetour(uint32_t h, const char *data, uint32_t size, uint32_t *written) {
    if (g_writer.active && timing::threadId() == g_main_tid && g_writer.write(h, data, size, written)) return 1;
    return o_write(h, data, size, written);
}

void __fastcall closeDetour(uint32_t h) {
    if (g_writer.active && timing::threadId() == g_main_tid) g_writer.touch(h);
    o_close(h);
}

uint32_t __fastcall writeVariableDetour(uint32_t h, const char *name) {
    if (!g_sw_svwrite.on) return o_writeVariable(h, name); // write/close then see !active
    g_main_tid = timing::threadId();
    g_writer.begin(h);
    uint32_t r = o_writeVariable(h, name);
    g_writer.end();
    if (g_writer.failures && !g_failure_logged) {
        g_failure_logged = true;
        LOG("perf: a buffered SavedVariables write failed (disk full?)");
    }
    return r;
}

} // namespace

Switch g_sw_svwrite;

bool installSvWrite() {
    if (!config_int("svwrite", 1)) {
        LOG("perf: SavedVariables writes left unchanged (svwrite=0 in ducielperf.cfg)");
        return false;
    }
    static const uint8_t k_write[] = {0x55, 0x8B, 0xEC, 0x85, 0xD2, 0x75, 0x0D};      // 0x42A5D0
    static const uint8_t k_close[] = {0x51, 0xFF, 0x15, 0x5C, 0xF1, 0x7F, 0x00};      // 0x42A4D0
    static const uint8_t k_variable[] = {0x55, 0x8B, 0xEC, 0x51, 0x53, 0x56, 0x57}; // 0x7043F0
    if (memcmp((const void *)ADDR_OS_WRITE, k_write, sizeof k_write) != 0 ||
        memcmp((const void *)ADDR_OS_CLOSE, k_close, sizeof k_close) != 0 ||
        memcmp((const void *)ADDR_WRITE_VARIABLE, k_variable, sizeof k_variable) != 0) {
        LOG("perf: unexpected file-write code (patched by another DLL?); SavedVariables writes left unchanged");
        return false;
    }
    g_writer.buf = (char *)HeapAlloc(GetProcessHeap(), 0, svwrite::BUFFER_SIZE);
    if (!g_writer.buf) return false;
    // All three or none.
    if (!hook(ADDR_OS_WRITE, &writeDetour, &o_write, "OsWriteFile")) return false;
    if (!hook(ADDR_OS_CLOSE, &closeDetour, &o_close, "OsCloseFile")) {
        hook_remove(ADDR_OS_WRITE);
        return false;
    }
    if (!hook(ADDR_WRITE_VARIABLE, &writeVariableDetour, &o_writeVariable, "WriteSavedVariable")) {
        hook_remove(ADDR_OS_WRITE);
        hook_remove(ADDR_OS_CLOSE);
        return false;
    }
    g_sw_svwrite.installed = g_sw_svwrite.on = true;
    return true;
}

} // namespace perf
