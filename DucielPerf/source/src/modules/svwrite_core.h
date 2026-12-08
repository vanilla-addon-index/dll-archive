// Buffered SavedVariables writing: the core, shared by the DLL
// (perf_svwrite.cpp) and the test (tests/test_svwrite.cpp).
//
// The client serializes each saved variable with one OS write per value
// (0x42A5D0 -> WriteFile), so an 8 MB SavedVariables file takes hundreds of
// thousands of system calls and several seconds at logout or /reload.
// While one variable is being written (0x7043F0), writes to that file are
// collected in a buffer and written in large chunks; the buffer is flushed
// before the variable function returns and before the file is closed, so the
// file content and the order of writes are unchanged.
//
// Api provides:
//   static bool write(uint32_t handle, const char *data, uint32_t size); // the original OS write
#pragma once

#include <stdint.h>
#include <string.h>

namespace svwrite {

constexpr uint32_t BUFFER_SIZE = 256 * 1024;
constexpr uint32_t DIRECT_SIZE = 64 * 1024; // larger single writes bypass the buffer

template <class Api> struct Writer {
    char *buf = nullptr; // BUFFER_SIZE bytes, provided by the caller
    uint32_t len = 0;
    uint32_t handle = 0;
    bool active = false;
    // statistics
    uint64_t buffered_writes = 0, flushes = 0, failures = 0;

    void flush() {
        if (!len) return;
        flushes++;
        if (!Api::write(handle, buf, len)) failures++;
        len = 0;
    }

    // Start collecting writes to `h` (a variable is about to be written).
    void begin(uint32_t h) {
        if (active) flush();
        handle = h;
        active = true;
        len = 0;
    }

    void end() {
        if (!active) return;
        flush();
        active = false;
    }

    // Called for every OS write. Returns true when the write was taken over
    // (buffered); false when the caller must do the original write itself
    // (after this function flushed what came before it).
    bool write(uint32_t h, const char *data, uint32_t size, uint32_t *written) {
        if (!active || h != handle || !buf) return false;
        if (size >= DIRECT_SIZE) {
            flush(); // keep the order: earlier bytes first
            return false;
        }
        if (len + size > BUFFER_SIZE) flush();
        if (size) memcpy(buf + len, data, size);
        len += size;
        buffered_writes++;
        if (written) *written = size;
        return true;
    }

    // Any other operation on the handle (close): flush first.
    void touch(uint32_t h) {
        if (active && h == handle) {
            flush();
            active = false;
        }
    }
};

} // namespace svwrite
