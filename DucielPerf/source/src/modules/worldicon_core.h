// Spell icons in the world (DP_SpawnIcon, DP_AttachIcon, DP_UpdateIcon): the parts without the
// game, tested by tests/test_worldicon.cpp. Used by models.cpp.
//
//   normalize(s)            clamps and rounds a spec, so the same icon always has the same file
//   texturePath(in, i, ...) "Interface\Icons\X", "X.blp", "/"... -> the files to try
//   filePath(out, n, s)     Spells\DPRingI_<hash of the content>.m2
//   iconModel(s)            that file: a square (ringmodel::meshModel) that faces the camera
//   bottom(...)             where the icon's lower edge goes above its target
//   Follow                  the height of a unit's name, smoothed
//
// The model is built as the world markers' own icon (Raid_UI_FX_*.m2): bone 0 moves up and
// down on a global sequence (or does not move), bone 1, its child, is a spherical billboard
// (flag 8) and holds the square, in the plane across the model's x axis. The client animates
// both with every other model: nothing per frame in the DLL for the facing nor the floating.
// The file name is made from the content, so the client's cache of models by path never
// holds an old one, and a file freed and asked again is the same file.
#pragma once

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <vector>

#include "ringmodel.h"

namespace worldicon {

constexpr const char *PREFIX = "Spells\\DPRingI_";
constexpr int TEXTURE_MAX = 128;
constexpr float MIN_SIZE = 0.2f, MAX_SIZE = 20.0f;
constexpr float MIN_HEIGHT = -50.0f, MAX_HEIGHT = 50.0f;
constexpr float MAX_FLOAT = 5.0f;
constexpr uint32_t FLOAT_PERIOD_MS = 2200; // up and down: the world markers' icon
constexpr int FLOAT_KEYS = 33;             // of the cosine, joined by straight lines
constexpr float MAX_SECONDS = 86400.0f;

// What an addon gets when it does not say.
constexpr float DEFAULT_SIZE = 1.0f;         // yards
constexpr float DEFAULT_FLOAT = 0.25f;       // float = true: yards from the lowest to the highest point
constexpr float DEFAULT_HEIGHT_OVER = 0.25f; // over a unit's name or a game object: yards
constexpr float DEFAULT_HEIGHT_POINT = 2.0f; // over a point: as the world markers

struct Spec {
    char texture[TEXTURE_MAX]; // game path with its extension
    float size;                // width and height, yards
    float alpha;               // 0..1
    float bob;                 // `float`: yards, 0 = still
    float height;              // anchor to the icon's lower edge, yards; NAN: the anchor's default
    bool top;                  // drawn through walls
    bool untilDeath;           // on a unit: removed when it dies
};

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
inline float hundredth(float v) { return floorf(v * 100.0f + 0.5f) / 100.0f; }

inline Spec defaults() {
    Spec s = {};
    s.size = DEFAULT_SIZE;
    s.alpha = 1;
    s.height = NAN;
    return s;
}

// False: a value that is not a finite number.
inline bool normalize(Spec &s) {
    if (!isfinite(s.size) || !isfinite(s.alpha) || !isfinite(s.bob) || isinf(s.height)) return false;
    s.size = hundredth(clampf(s.size, MIN_SIZE, MAX_SIZE));
    s.alpha = floorf(clampf(s.alpha, 0, 1) * 100.0f + 0.5f) / 100.0f;
    s.bob = hundredth(clampf(s.bob, 0, MAX_FLOAT));
    if (!isnan(s.height)) s.height = clampf(s.height, MIN_HEIGHT, MAX_HEIGHT);
    return true;
}

// The same model file (the height, untilDeath and the duration are the slot's).
inline bool sameFile(const Spec &a, const Spec &b) {
    return strcmp(a.texture, b.texture) == 0 && a.size == b.size && a.alpha == b.alpha && a.bob == b.bob && a.top == b.top;
}

// The i-th file to try for a texture an addon gave: false when there is none left, or the
// path is empty or too long. "/" and "\" alike; .blp first, then .tga; a given extension only
// changes the order.
inline bool texturePath(const char *in, int i, char *out, size_t n) {
    if (!in || i < 0 || i > 1) return false;
    size_t len = strlen(in);
    bool tga = false;
    if (len >= 4 && in[len - 4] == '.') {
        char e[4] = {};
        for (int k = 0; k < 3; k++) e[k] = (char)(in[len - 3 + k] | 0x20);
        tga = strcmp(e, "tga") == 0;
        if (tga || strcmp(e, "blp") == 0) len -= 4;
    }
    if (len == 0 || len + 5 > n) return false;
    for (size_t k = 0; k < len; k++) out[k] = in[k] == '/' ? '\\' : in[k];
    strcpy(out + len, (i == 1) != tga ? ".tga" : ".blp");
    return true;
}

// The file's name: a 64-bit FNV-1a of what is in it (the texture in any case).
inline void filePath(char *out, size_t n, const Spec &s) {
    uint64_t h = 0xCBF29CE484222325ull;
    auto mix = [&h](const char *p) {
        for (; *p; p++) h = (h ^ (uint8_t)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p)) * 0x100000001B3ull;
    };
    char v[64];
    snprintf(v, sizeof v, "|%.2f|%.2f|%.2f|%d", (double)s.size, (double)s.alpha, (double)s.bob, s.top ? 1 : 0);
    mix(s.texture);
    mix(v);
    snprintf(out, n, "%s%016llX.m2", PREFIX, (unsigned long long)h);
}

// The square stands on the model's origin: its centre is the billboard's pivot, half its
// size up. Corners, texture corners and triangles as the world markers' icon.
inline std::vector<uint8_t> iconModel(const Spec &s) {
    const float h = s.size * 0.5f;
    ringmodel::Mesh m;
    m.v = {{0, -h, 2 * h, 0, 0}, {0, -h, 0, 0, 1}, {0, h, 2 * h, 1, 0}, {0, h, 0, 1, 1}};
    m.t = {0, 1, 2, 3, 2, 1};
    ringmodel::Billboard b;
    b.pivot = h;
    b.half = h;
    b.bob = s.bob;
    b.periodMs = FLOAT_PERIOD_MS;
    b.keys = FLOAT_KEYS;
    return ringmodel::onTop(ringmodel::meshModel(m, {1, 1, 1, s.alpha}, s.texture, &b), s.top);
}

// --- Where it stands --------------------------------------------------------------------

enum Anchor : uint8_t { POINT, UNIT, OBJECT };

// The name over a unit (and its raid icon) is drawn at one size on the screen whatever the
// distance, so in yards it grows with it: an icon `height` above the name leaves
// NAME_PER_YARD more for each yard to the camera.
constexpr float NAME_PER_YARD = 0.03f;
constexpr float NAME_MAX = 3.0f;

// Height of the icon's lower edge above its anchor (the name's point of a unit, the top of a
// game object, the point given).
inline float bottom(const Spec &s, Anchor a, float cameraYards) {
    const float h = isnan(s.height) ? (a == POINT ? DEFAULT_HEIGHT_POINT : DEFAULT_HEIGHT_OVER) : s.height;
    if (a != UNIT || !(cameraYards > 0)) return h;
    return h + fminf(cameraYards * NAME_PER_YARD, NAME_MAX);
}

// A unit's name point relative to the unit. The client's is the pose of this frame: it moves
// with each step and breath. Followed with a time constant, taken at once the first time.
constexpr float FOLLOW_MS = 200.0f;
struct Follow {
    float x, y, z;
    uint32_t at;
    uint8_t state; // 0: nothing yet, 1: from the model at rest, 2: from the client
    void set(const float *o, uint32_t now, bool live) {
        const uint8_t st = live ? 2 : 1;
        if (state == st) {
            const float k = 1.0f - expf(-(float)(uint32_t)(now - at) / FOLLOW_MS);
            x += (o[0] - x) * k, y += (o[1] - y) * k, z += (o[2] - z) * k;
        } else if (st > state) {
            x = o[0], y = o[1], z = o[2], state = st;
        } // the client's is not to be had now (not drawn last frame): the last one stays
        at = now;
    }
};

// An offset from a unit's feet (or a game object's base) that can be one.
inline bool sane(const float *o) {
    return fabsf(o[0]) < 60 && fabsf(o[1]) < 60 && o[2] > -10 && o[2] < 100; // NaN fails
}

// --- Duration ---------------------------------------------------------------------------

// GetTickCount at which an icon shown for `seconds` from now ends; 0: never (0, negative or
// not a number of seconds).
inline uint32_t expiry(float seconds, uint32_t now) {
    if (!(seconds > 0)) return 0;
    const uint32_t at = now + (uint32_t)(clampf(seconds, 0.001f, MAX_SECONDS) * 1000.0f);
    return at ? at : 1;
}
inline bool expired(uint32_t at, uint32_t now) { return at && (int32_t)(now - at) >= 0; }

} // namespace worldicon
