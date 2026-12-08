// Faster MPQ decompression: libdeflate instead of the client's 2004 zlib.
// Port of WeirdUtils src/weirdperformance/inflate_hook.zig.
//
// DecompressData_WithOptions (0x661A80) is __stdcall(out, outSize*, in,
// inSize, flags). The first input byte is the MPQ compression mask; for pure
// zlib blocks (mask 0x02) we decode with libdeflate, otherwise (or on any
// libdeflate error) the original runs.
//
// The game decompresses on several threads and a libdeflate decompressor
// holds per-call state, so each thread gets its own (thread_local).
#include "../core/core.h"
#include "../core/game.h"
#include "libdeflate.h"
#include "framestats.h"
#include "perf.h"

namespace perf {
namespace {

constexpr uintptr_t ADDR_DECOMPRESS = 0x661A80;
constexpr uint8_t MPQ_COMPRESSION_ZLIB = 0x02;

typedef uint32_t(__stdcall *DecompressFn)(uint8_t *out, uint32_t *out_size, const uint8_t *in, uint32_t in_size,
                                          uint32_t flags);
DecompressFn o_decompress;

thread_local libdeflate_decompressor *t_decompressor;

libdeflate_decompressor *decompressor() {
    if (!t_decompressor) t_decompressor = libdeflate_alloc_decompressor();
    return t_decompressor;
}

uint32_t decompressImpl(uint8_t *out, uint32_t *out_size, const uint8_t *in, uint32_t in_size,
                                    uint32_t flags) {
    // zlib header CMF: low nibble 8 = deflate
    if (out && out_size && in && in_size > 3 && *out_size > 0 && in[0] == MPQ_COMPRESSION_ZLIB && (in[1] & 0x0F) == 0x08) {
        if (libdeflate_decompressor *d = decompressor()) {
            size_t produced = 0;
            if (libdeflate_zlib_decompress(d, in + 1, in_size - 1, out, *out_size, &produced) == LIBDEFLATE_SUCCESS) {
                *out_size = (uint32_t)produced;
                return 1;
            }
        }
    }
    return o_decompress(out, out_size, in, in_size, flags);
}

uint32_t __stdcall decompressDetour(uint8_t *out, uint32_t *out_size, const uint8_t *in, uint32_t in_size,
                                    uint32_t flags) {
    int64_t t = fstats::begin(fstats::DECOMPRESS);
    uint32_t r = g_sw_inflate.on ? decompressImpl(out, out_size, in, in_size, flags)
                                 : o_decompress(out, out_size, in, in_size, flags);
    fstats::end(fstats::DECOMPRESS, t, out_size ? *out_size : 0);
    return r;
}

} // namespace

Switch g_sw_inflate;

bool installInflate() {
    if (!config_int("inflate", 1)) {
        LOG("perf: decompression left unchanged (inflate=0 in ducielperf.cfg)");
        return false;
    }
    libdeflate_decompressor *probe = libdeflate_alloc_decompressor();
    if (!probe) {
        LOG("perf: libdeflate unavailable, decompression left unchanged");
        return false;
    }
    libdeflate_free_decompressor(probe);
    g_sw_inflate.installed = g_sw_inflate.on =
        hook(ADDR_DECOMPRESS, &decompressDetour, &o_decompress, "DecompressData_WithOptions");
    return g_sw_inflate.installed;
}

} // namespace perf
