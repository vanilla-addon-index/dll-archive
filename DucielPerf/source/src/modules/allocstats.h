// Memory allocation in freezes (allocstats, 1.0.1, setting allocstats, off by default).
// Measurement only: the allocations themselves are unchanged. See allocstats.cpp.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "allocstats_core.h"

namespace allocstats {

// Main thread (settings). On: hooks NtAllocateVirtualMemory, NtFreeVirtualMemory,
// RtlAllocateHeap, RtlReAllocateHeap, SMemAlloc and SMemReAlloc. Off: removes them.
bool setOn(bool on);
int isOn();

// Watchdog thread: the current frame has run long enough to measure the heap and
// SMemAlloc paths too (the virtual memory paths are measured in every frame).
void arm(int64_t frame_start);
// Main thread, at every frame end (framestats onFrameEnd): `slow` when the frame
// reached the watchdog threshold (its records are kept for the report), else dropped.
void frameEnd(bool slow, int64_t frame_start, int64_t frame_end);
// Watchdog thread, writing the report of the slow frame that started at frame_start:
// appends the allocation section (and adds the frame to the session totals).
size_t formatFreeze(char *out, size_t cap, int64_t frame_start, double frame_ms, ModuleNameFn name,
                    FormatAddrFn fmt);

void registerLua(); // DucielPerf_AllocStats

#ifdef DP_TEST
// Tests: the client's allocator addresses (WoW.exe is not mapped) and a record made
// as if a hook had seen it, on the main thread.
void testSetStormTargets(uintptr_t smem_alloc, uintptr_t smem_realloc);
void testRecord(uint8_t path, uint8_t flags, uint32_t site, uint32_t via, uint64_t bytes, int64_t ticks);
size_t testSessionText(char *out, size_t cap, ModuleNameFn name, FormatAddrFn fmt);
#endif

} // namespace allocstats
