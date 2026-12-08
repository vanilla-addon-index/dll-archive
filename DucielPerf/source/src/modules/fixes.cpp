// Small client bug fixes (byte patches, no hooks).
//
// Exit error "ERROR #124 Memory Invalid Block, Object: SGroupPtr":
//   The client registers an atexit handler (0x6BD0C0) that frees the buffer
//   of a static SGroupPtr array (pointer at 0x00CE6738) with SMemFree. It runs
//   in the C runtime's exit sequence, after the game has shut down; when that
//   block is no longer valid by then, Storm raises a fatal error instead of
//   letting the process end (stack in every report: 0x6BD0D8 -> SMemFree ->
//   0x6452BE). Freeing memory while the process is exiting is pointless (the
//   OS reclaims it), so the handler is made to return immediately.
//
// Exit crash "ACCESS_VIOLATION at 0x76710E" (0.9.31, seen once on 2026-11-22):
//   A static initializer (0x7670A0) sets up the UI's layout queue (the global
//   list of frames waiting for a layout pass: link offset at 0xCF0BEC,
//   sentinel at 0xCF0BF0) and registers an atexit handler (0x7670F0) that
//   unlinks every frame still in it. When a frame in the queue has already
//   been freed during shutdown, the walk reads freed memory. Unlinking list
//   entries in a process that is ending is pointless too, so that handler
//   returns immediately as well. It has no other caller.
//
// Text freezes (0.9.42, setting hangfix): two loops that never end on some
// text, found through benilla's list of client bugs. SetText("|01") on any
// FontString, or SetText("|cffffffff") on an edit box then one RIGHT arrow,
// froze the game for good. Analysis and sites in texthang_core.h.
//
// Texture decode overflow (0.9.67, setting texguard): a texture larger than
// the client's shared 512x512 decode buffer was written past its end
// (crashes at 0x4492E5 and 0x5A87F1). Analysis in texbuf_core.h.
#include <windows.h>

#include <string.h>

#include "../core/core.h"
#include "../core/game.h"
#include "modules.h"
#include "texbuf_core.h"
#include "texthang_core.h"

namespace fixes {
namespace {

constexpr uintptr_t ADDR_SGROUPPTR_ATEXIT = 0x6BD0C0;

// mov eax,[0x00CE6738]; test eax,eax; jz +0x0F
const uint8_t k_expected[] = {0xA1, 0x38, 0x67, 0xCE, 0x00, 0x85, 0xC0, 0x74, 0x0F};

bool fixExitSGroupPtrFree() {
    if (memcmp((const void *)ADDR_SGROUPPTR_ATEXIT, k_expected, sizeof k_expected) != 0) {
        LOG("fixes: exit SGroupPtr handler has unexpected bytes, not patched");
        return false;
    }
    static const uint8_t ret = 0xC3;
    patch_bytes(ADDR_SGROUPPTR_ATEXIT, &ret, 1);
    return true;
}

// push ebx; push esi; push edi; xor edi,edi; mov ecx,[0xCF0BF4]
const uint8_t k_layout_expected[] = {0x53, 0x56, 0x57, 0x33, 0xFF, 0x8B, 0x0D, 0xF4, 0x0B, 0xCF, 0x00};
constexpr uintptr_t ADDR_LAYOUT_ATEXIT = 0x7670F0;

bool fixExitLayoutQueueWalk() {
    if (memcmp((const void *)ADDR_LAYOUT_ATEXIT, k_layout_expected, sizeof k_layout_expected) != 0) {
        LOG("fixes: exit layout-queue handler has unexpected bytes, not patched");
        return false;
    }
    static const uint8_t ret = 0xC3;
    patch_bytes(ADDR_LAYOUT_ATEXIT, &ret, 1);
    return true;
}

bool g_exit_fix;

// --- Text freezes ---------------------------------------------------------------------


bool fixCursorStep() {
    int bad = -2;
    if (!texthang::cursorApply(read_code, write_code, &bad)) {
        LOG("fixes: edit box cursor step has unexpected bytes at %s, not patched",
            bad >= 0 ? texthang::k_jumps[bad].name : "the end-of-text test");
        return false;
    }
    return true;
}

typedef int(__fastcall *NextCharFn)(const char *text, int *len);
typedef int(__stdcall *StrToIntFn)(const char *text);
typedef const char *(__fastcall *TextFn)(const char *text);

TextFn g_grammar_orig;
texthang::Stats g_grammar_stats;

const char *__fastcall grammarDetour(const char *text) {
    uint32_t stopped = g_grammar_stats.stopped;
    const char *out = texthang::expand(
        text, [](const char *p, int *len) { return ((NextCharFn)texthang::ADDR_NEXT_CHAR)(p, len); },
        [](const char *p) { return ((StrToIntFn)texthang::ADDR_STR_TO_INT)(p); },
        [](const char *p) { return ((TextFn)texthang::ADDR_PASS_KOREAN)(p); },
        [](const char *p) { return ((TextFn)texthang::ADDR_PASS_FRENCH)(p); }, &g_grammar_stats);
    if (stopped == 0 && g_grammar_stats.stopped != 0)
        LOG("fixes: a text with a |01 / |02 style escape was shown (the game would have frozen here)");
    return out;
}

bool fixGrammarLoop() {
    if (memcmp((const void *)texthang::ADDR_GRAMMAR, texthang::k_grammar_prologue,
               sizeof texthang::k_grammar_prologue) != 0) {
        LOG("fixes: grammar escape function has unexpected bytes (another DLL?), not hooked");
        return false;
    }
    return hook(texthang::ADDR_GRAMMAR, (TextFn)grammarDetour, &g_grammar_orig, "grammarEscapes");
}

bool g_hang_fix;

// --- Texture decode buffer guard --------------------------------------------------------

typedef void(__fastcall *LayoutFn)(uint32_t fmt, uint32_t w, uint32_t h, uint32_t buf);
typedef uint32_t(__fastcall *SizeFn)(uint32_t fmt, uint32_t w, uint32_t h);
typedef uint32_t(__fastcall *MipsFn)(uint32_t w, uint32_t h); // registers only, no stack arguments

LayoutFn g_layout_orig;
uint8_t *g_spare;       // VirtualAlloc'd, used only while a texture does not fit the shared buffer
uint32_t g_spare_size;
struct {
    unsigned redirected, refused; // log only the first few of each
} g_tex_stats;
bool g_tex_guard;

uint32_t clientSize(uint32_t fmt, uint32_t w, uint32_t h) { return ((SizeFn)texbuf::ADDR_SIZE)(fmt, w, h); }

void releaseSpare() {
    if (!g_spare) return;
    VirtualFree(g_spare, 0, MEM_RELEASE);
    g_spare = nullptr;
    g_spare_size = 0;
}

bool ensureSpare(uint32_t need) {
    if (g_spare && g_spare_size >= need) return true;
    releaseSpare();
    g_spare = (uint8_t *)VirtualAlloc(nullptr, need, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!g_spare) return false;
    g_spare_size = need;
    return true;
}

// The client decodes into the shared buffer from one thread at a time (one
// buffer for every texture), so the spare needs no lock either.
void __fastcall layoutDetour(uint32_t fmt, uint32_t w, uint32_t h, uint32_t buf) {
    uint32_t shared = *(volatile uint32_t *)texbuf::ADDR_SHARED;
    uint32_t cap_w = *(volatile uint32_t *)texbuf::ADDR_CAP_W, cap_h = *(volatile uint32_t *)texbuf::ADDR_CAP_H;
    uint32_t need = 0;
    texbuf::Action a = texbuf::decide(fmt, w, h, buf, shared, cap_w, cap_h, clientSize, &need);
    if (a == texbuf::SPARE && ensureSpare(need)) {
        texbuf::layoutInSpare(fmt, w, h, buf, g_spare, g_layout_orig, (MipsFn)texbuf::ADDR_MIPS);
        if (g_tex_stats.redirected++ < 8)
            LOG("texguard: %ux%u texture (format %u, %u KB) larger than the game's decode buffer (%ux%u): "
                "decoded in a buffer of its own",
                w, h, fmt, need / 1024, cap_w, cap_h);
        return;
    }
    if (a == texbuf::SPARE || a == texbuf::TOO_BIG) {
        if (g_tex_stats.refused++ < 8)
            LOG("texguard: %ux%u texture (format %u) does not fit the game's decode buffer (%ux%u) and %s; "
                "left to the game, which may crash",
                w, h, fmt, cap_w, cap_h, a == texbuf::TOO_BIG ? "is too large to take on" : "no memory was left");
    } else if (buf != 0 && buf == shared) {
        releaseSpare(); // the shared buffer is reused: what the spare held is no longer needed
    }
    g_layout_orig(fmt, w, h, buf);
}

bool fixTextureBuffer() {
    const char *bad = nullptr;
    if (!texbuf::codeMatches(read_code, &bad)) {
        LOG("fixes: texture decode guard: unexpected bytes at %s (another DLL?), not hooked", bad);
        return false;
    }
    return hook(texbuf::ADDR_LAYOUT, (LayoutFn)layoutDetour, &g_layout_orig, "textureLayout");
}
} // namespace

bool exitFixActive() { return g_exit_fix; }
bool hangFixActive() { return g_hang_fix; }
bool texGuardActive() { return g_tex_guard; }

bool install() {
    bool exit_fix = false, layout_fix = false;
    if (config_int("exitfix", 1)) {
        exit_fix = fixExitSGroupPtrFree();
        layout_fix = fixExitLayoutQueueWalk();
    }
    g_exit_fix = exit_fix || layout_fix;
    LOG("fixes: exit SGroupPtr error fix %s, exit layout-queue walk fix %s", exit_fix ? "on" : "off",
        layout_fix ? "on" : "off");

    bool cursor_fix = false, grammar_fix = false;
    if (config_int("hangfix", 1)) {
        cursor_fix = fixCursorStep();
        grammar_fix = fixGrammarLoop();
    }
    g_hang_fix = cursor_fix || grammar_fix;
    LOG("fixes: text freeze fixes: edit box cursor %s, grammar escapes %s", cursor_fix ? "on" : "off",
        grammar_fix ? "on" : "off");

    g_tex_guard = config_int("texguard", 1) && fixTextureBuffer();
    LOG("fixes: texture decode guard %s", g_tex_guard ? "on" : "off");
    return g_exit_fix || g_hang_fix || g_tex_guard;
}

} // namespace fixes
