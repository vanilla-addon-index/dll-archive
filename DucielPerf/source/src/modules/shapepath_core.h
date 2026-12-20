// Shape spec -> generated file path and back (no game dependencies: tests/test_ringmodel.cpp).
//
//   normalizeSpec(s)          rounds and clamps so the same request always gives the same path
//   shapePath(out, n, s)      Spells\DPRingS_<kind>_<a>_<b>_<c>_<RRGGBB>_<FILL><EDGE>[suffixes].m2
//   parseShapePath(rest, &s)  the spec back from the path after "Spells\DPRing" (only paths
//                             shapePath hands out: anything else is not ours)
//
// Suffixes, each only when not the default, so a spec without them keeps its old path:
//   _R<deg>                    rotation (whole degrees 1-359)
//   _S<w>_<gap>_<deg>_<AA>     0.9.63: stripes, yards (0.1), angle 0-179, stripe alpha (1/255)
//   _D<dash>_<gap>             0.9.63: dashed edge, yards (0.1)
//   _E<AA>                     0.9.63: fill fading to this alpha (1/255) at the far end
//   _F<yards>                  1.1: that fade measured from the contour, over these yards (0.1)
//   _L<rays>_<from>_<to>_<FL>  1.1: line of sight: directions per turn, eye and target heights
//                              (yards, 0.1; 0 = the units' own), CWorld::Intersect flags (hex)
//   _Z<zcut>                   1.1: ground more than zcut yards (0.1) above or below not drawn
//   _T                         0.9.59: drawn through walls
#pragma once
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ringmodel.h"

namespace shapepath {

constexpr float MIN_SIZE = 0.5f, MAX_SIZE = 100.0f;

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
inline float tenth(float v) { return (float)((int)(v * 10.0f + 0.5f)) / 10.0f; }
inline uint8_t byte01(float v) { return (uint8_t)((v < 0 ? 0 : v > 1 ? 1 : v) * 255.0f + 0.5f); }
inline float unbyte(float v) { return byte01(v) / 255.0f; }
inline bool upperIs(char c, char want) { return c == want || c == want + 32; }

inline bool normalizeSpec(ringmodel::ShapeSpec &s) {
    s.r = unbyte(s.r), s.g = unbyte(s.g), s.bl = unbyte(s.bl);
    s.fill = unbyte(s.fill), s.edge = unbyte(s.edge);
    // Whole degrees in 0..359: -90 and 270 are the same shape and share a file.
    int rot = (int)floorf(clampf(s.rot, -360, 360) + 0.5f) % 360;
    s.rot = (float)(rot < 0 ? rot + 360 : rot);
    switch (s.kind) {
    case ringmodel::CIRCLE:
        s.a = tenth(clampf(s.a, MIN_SIZE, MAX_SIZE));
        s.b = tenth(clampf(s.b, 0, s.a - 0.5f));
        s.c = 0;
        s.stripeAngle += s.rot; // a turned circle only shows in its stripes
        s.rot = 0;              // a full circle looks the same turned
        break;
    case ringmodel::CONE:
        s.a = tenth(clampf(s.a, MIN_SIZE, MAX_SIZE));
        s.b = (float)(int)(clampf(s.b, 1, 360) + 0.5f);
        s.c = tenth(clampf(s.c, 0, s.a - 0.5f));
        break;
    case ringmodel::RECT:
        s.a = tenth(clampf(s.a, 0, MAX_SIZE));
        s.b = tenth(clampf(s.b, 0, MAX_SIZE));
        s.c = tenth(clampf(s.c, MIN_SIZE, MAX_SIZE));
        if (s.a + s.b < MIN_SIZE) s.a = MIN_SIZE - s.b;
        break;
    default:
        return false;
    }
    // 0.9.63 patterns. Stripes: angle in whole degrees 0..179 (a stripe centred on the
    // point looks the same turned half a turn).
    if (s.stripe >= 0.05f) {
        s.stripe = tenth(clampf(s.stripe, 0.1f, MAX_SIZE));
        s.stripeGap = tenth(clampf(s.stripeGap, 0.1f, MAX_SIZE));
        int a = (int)floorf(clampf(s.stripeAngle, -720, 720) + 0.5f) % 180;
        s.stripeAngle = (float)(a < 0 ? a + 180 : a);
        s.stripeFill = unbyte(s.stripeFill);
    } else {
        s.stripe = s.stripeGap = s.stripeAngle = s.stripeFill = 0;
    }
    if (s.dash >= 0.05f && s.edge > 0) {
        s.dash = tenth(clampf(s.dash, 0.1f, MAX_SIZE));
        s.dashGap = tenth(clampf(s.dashGap, 0.1f, MAX_SIZE));
    } else {
        s.dash = s.dashGap = 0;
    }
    s.fillEnd = s.fillEnd < 0 ? -1.0f : unbyte(s.fillEnd);
    if (s.fillEnd == s.fill) s.fillEnd = -1; // no fade: the old path
    // 1.1 fadeIn: only with a fade; off: 0 (the old path).
    s.fadeIn = s.fillEnd >= 0 && s.fadeIn >= 0.05f ? tenth(clampf(s.fadeIn, 0.1f, MAX_SIZE)) : 0;
    // 1.1 line of sight: circles and cones only. Off: every field 0 (the old path).
    if (s.los) {
        if (s.kind == ringmodel::RECT) return false;
        s.losRays = s.losRays > 0 ? (s.losRays < ringmodel::LOS_RAYS_MIN   ? ringmodel::LOS_RAYS_MIN
                                     : s.losRays > ringmodel::LOS_RAYS_MAX ? ringmodel::LOS_RAYS_MAX
                                                                           : s.losRays)
                                  : ringmodel::losAutoRays(s.a);
        s.losFrom = s.losFrom > 0 ? tenth(clampf(s.losFrom, 0.1f, 30)) : 0;
        s.losTo = s.losTo > 0 ? tenth(clampf(s.losTo, 0.1f, 30)) : 0;
        s.losFlags &= ringmodel::LOS_ALLOWED_FLAGS;
        if (!s.losFlags) s.losFlags = ringmodel::LOS_DEFAULT_FLAGS;
    } else {
        s.losRays = 0, s.losFrom = s.losTo = 0, s.losFlags = 0;
    }
    s.zCut = s.zCut > 0 ? tenth(clampf(s.zCut, 0.1f, MAX_SIZE)) : 0;
    // 1.1: lift (draped shapes); the default (DRAPE_LIFT) as 0: the old path.
    s.lift = s.lift > 0 ? tenth(clampf(s.lift, 0.1f, ringmodel::LIFT_MAX)) : 0;
    if (s.lift == tenth(ringmodel::DRAPE_LIFT)) s.lift = 0;
    return true;
}

inline void shapePath(char *out, size_t n, const ringmodel::ShapeSpec &s) {
    int k = snprintf(out, n, "Spells\\DPRingS_%c_%g_%g_%g_%02X%02X%02X_%02X%02X", s.kind, (double)s.a, (double)s.b,
                     (double)s.c, byte01(s.r), byte01(s.g), byte01(s.bl), byte01(s.fill), byte01(s.edge));
    auto add = [&](int w) { k = w < 0 || (size_t)(k + w) >= n ? (int)n : k + w; };
    if (k < 0 || (size_t)k >= n) return;
    if (s.rot != 0) add(snprintf(out + k, n - k, "_R%d", (int)s.rot));
    if ((size_t)k < n && s.stripe > 0)
        add(snprintf(out + k, n - k, "_S%g_%g_%d_%02X", (double)s.stripe, (double)s.stripeGap, (int)s.stripeAngle,
                     byte01(s.stripeFill)));
    if ((size_t)k < n && s.dash > 0) add(snprintf(out + k, n - k, "_D%g_%g", (double)s.dash, (double)s.dashGap));
    if ((size_t)k < n && s.fillEnd >= 0) add(snprintf(out + k, n - k, "_E%02X", byte01(s.fillEnd)));
    if ((size_t)k < n && s.fadeIn > 0) add(snprintf(out + k, n - k, "_F%g", (double)s.fadeIn));
    if ((size_t)k < n && s.los)
        add(snprintf(out + k, n - k, "_L%d_%g_%g_%X", s.losRays, (double)s.losFrom, (double)s.losTo, s.losFlags));
    if ((size_t)k < n && s.zCut > 0) add(snprintf(out + k, n - k, "_Z%g", (double)s.zCut));
    if ((size_t)k < n && s.lift > 0) add(snprintf(out + k, n - k, "_H%g", (double)s.lift));
    if ((size_t)k < n) snprintf(out + k, n - k, "%s.m2", s.top ? "_T" : "");
}

inline bool sameSpec(const ringmodel::ShapeSpec &a, const ringmodel::ShapeSpec &b) {
    return a.kind == b.kind && a.a == b.a && a.b == b.b && a.c == b.c && a.r == b.r && a.g == b.g && a.bl == b.bl &&
           a.fill == b.fill && a.edge == b.edge && a.rot == b.rot && a.top == b.top && a.stripe == b.stripe &&
           a.stripeGap == b.stripeGap && a.stripeAngle == b.stripeAngle && a.stripeFill == b.stripeFill &&
           a.dash == b.dash && a.dashGap == b.dashGap && a.fillEnd == b.fillEnd && a.los == b.los &&
           a.losRays == b.losRays && a.losFrom == b.losFrom && a.losTo == b.losTo && a.losFlags == b.losFlags &&
           a.zCut == b.zCut && a.lift == b.lift && a.fadeIn == b.fadeIn;
}

// A size as %g writes it: digits, then optionally a dot and digits. sscanf's %f would
// also take "1." out of "1.m2".
inline bool readSize(const char *&p, float *out) {
    const char *q = p;
    while (*q >= '0' && *q <= '9') q++;
    if (q == p) return false;
    if (q[0] == '.' && q[1] >= '0' && q[1] <= '9')
        for (q++; *q >= '0' && *q <= '9';) q++;
    *out = (float)atof(p);
    p = q;
    return true;
}

// rest: the path after "Spells\DPRing" ("S_...").
inline bool parseShapePath(const char *rest, ringmodel::ShapeSpec *s) {
    *s = ringmodel::ShapeSpec{};
    char kind = 0;
    unsigned int rgb = 0, fill = 0, edge = 0;
    int used = 0;
    if (sscanf(rest, "S_%c_%f_%f_%f_%6x_%2x%2x%n", &kind, &s->a, &s->b, &s->c, &rgb, &fill, &edge, &used) != 7)
        return false;
    rest += used;
    if (rest[0] == '_' && upperIs(rest[1], 'R')) {
        int rot = 0;
        if (sscanf(rest + 2, "%d%n", &rot, &used) != 1 || rot == 0) return false;
        s->rot = (float)rot, rest += 2 + used;
    }
    if (rest[0] == '_' && upperIs(rest[1], 'S')) {
        int angle = 0;
        unsigned int a = 0;
        used = 0;
        if (sscanf(rest + 2, "%f_%f_%d_%2x%n", &s->stripe, &s->stripeGap, &angle, &a, &used) != 4 || !used) return false;
        s->stripeAngle = (float)angle, s->stripeFill = (float)a / 255.0f, rest += 2 + used;
    }
    if (rest[0] == '_' && upperIs(rest[1], 'D')) {
        rest += 2;
        if (!readSize(rest, &s->dash) || *rest++ != '_' || !readSize(rest, &s->dashGap)) return false;
    }
    if (rest[0] == '_' && upperIs(rest[1], 'E')) {
        unsigned int a = 0;
        used = 0;
        if (sscanf(rest + 2, "%2x%n", &a, &used) != 1 || used != 2) return false;
        s->fillEnd = (float)a / 255.0f, rest += 4;
    }
    if (rest[0] == '_' && upperIs(rest[1], 'F')) { // 1.1
        rest += 2;
        if (!readSize(rest, &s->fadeIn) || s->fadeIn <= 0) return false;
    }
    if (rest[0] == '_' && upperIs(rest[1], 'L')) { // 1.1
        int k = 0;
        unsigned int flags = 0;
        used = 0;
        if (sscanf(rest + 2, "%d%n", &k, &used) != 1 || !used) return false;
        rest += 2 + used;
        if (*rest++ != '_' || !readSize(rest, &s->losFrom) || *rest++ != '_' || !readSize(rest, &s->losTo) ||
            *rest++ != '_')
            return false;
        used = 0;
        if (sscanf(rest, "%x%n", &flags, &used) != 1 || !used) return false;
        rest += used;
        s->los = true, s->losRays = k, s->losFlags = flags;
    }
    if (rest[0] == '_' && upperIs(rest[1], 'Z')) { // 1.1
        rest += 2;
        if (!readSize(rest, &s->zCut) || s->zCut <= 0) return false;
    }
    if (rest[0] == '_' && upperIs(rest[1], 'H')) { // 1.1
        rest += 2;
        if (!readSize(rest, &s->lift) || s->lift <= 0) return false;
    }
    if (rest[0] == '_' && upperIs(rest[1], 'T')) s->top = true, rest += 2; // 0.9.59
    if (strlen(rest) != 3 || rest[0] != '.' || !upperIs(rest[1], 'M') || rest[2] != '2') return false;
    s->kind = kind >= 'a' ? (char)(kind - 32) : kind;
    s->r = (float)(rgb >> 16) / 255.0f, s->g = (float)((rgb >> 8) & 0xFF) / 255.0f, s->bl = (float)(rgb & 0xFF) / 255.0f;
    s->fill = (float)fill / 255.0f, s->edge = (float)edge / 255.0f;
    // Only paths this DLL hands out (already normalized): anything else is not ours.
    ringmodel::ShapeSpec n = *s;
    return normalizeSpec(n) && sameSpec(n, *s);
}

// --- 1.2: the icon melted in a ground shape (ShapeSpec::icon) ---------------------------
// Kept out of the file name (the flat shape has none): iconKey goes in the fits' key.

constexpr float ICON_FADE_PART = 0.3f;   // iconFade when not given, of the radius of the icon seen
constexpr float ICON_REFACE_DEG = 15.0f; // an update leaves an icon turned less than this from where it would face

// v in lo..hi; lo for a NaN.
inline float within(float v, float lo, float hi) { return v >= lo ? (v <= hi ? v : hi) : lo; }
// Whole degrees in 0..359; 0 for a NaN.
inline float wholeDegrees(float v) {
    if (!(fabsf(v) < 1e6f)) return 0;
    const int d = (int)floorf(v + 0.5f) % 360;
    return (float)(d < 0 ? d + 360 : d);
}

// After normalizeSpec (the fade comes from the shape's size). An icon that shows nothing: none,
// every field 0, so the spec is that of the shape alone. iconFade < 0: not given.
inline void normalizeIcon(ringmodel::ShapeSpec &s) {
    s.icon[sizeof s.icon - 1] = 0;
    s.iconAlpha = unbyte(within(s.iconAlpha, 0, 1));
    if (!s.icon[0] || s.iconAlpha <= 0) {
        memset(s.icon, 0, sizeof s.icon);
        s.iconSize = s.iconAlpha = s.iconFade = s.iconTurn = s.iconRotation = s.iconR = s.iconG = s.iconB = 0;
        s.iconAdd = s.iconFace = false;
        return;
    }
    s.iconSize = (float)(int)(within(s.iconSize, 0.1f, 3) * 100.0f + 0.5f) / 100.0f;
    float cx, r;
    ringmodel::iconCircle(s, &cx, &r);
    if (s.iconFade < 0) s.iconFade = r * fminf(s.iconSize, 1) * ICON_FADE_PART;
    s.iconFade = tenth(within(s.iconFade, 0.1f, MAX_SIZE));
    s.iconTurn = wholeDegrees(s.iconTurn);
    s.iconRotation = wholeDegrees(s.iconRotation);
    s.iconR = unbyte(within(s.iconR, 0, 1)), s.iconG = unbyte(within(s.iconG, 0, 1)), s.iconB = unbyte(within(s.iconB, 0, 1));
}

// iconTurn of an iconFace icon seen along (dx, dy) (from the camera to the shape's point, world)
// on a shape drawn turned by `facing` (radians): its top away from the camera, plus iconRotation.
// Right above or under the camera: iconRotation alone.
inline float faceTurn(const ringmodel::ShapeSpec &s, float dx, float dy, float facing) {
    if (!(fabsf(dx) + fabsf(dy) > 0.1f)) return s.iconRotation;
    return wholeDegrees((atan2f(dy, dx) - facing) * 57.29578f - s.rot + s.iconRotation);
}

// An update of a shape: does its icon stay turned as it is? (asked the same, and it would turn
// by less than ICON_REFACE_DEG: an addon updating a colour does not make it twitch, and the same
// spec again changes nothing while the camera stays about where it was)
inline bool keepsTurn(const ringmodel::ShapeSpec &was, const ringmodel::ShapeSpec &now) {
    return ringmodel::hasIcon(was) && ringmodel::hasIcon(now) && was.iconFace && now.iconFace &&
           was.iconRotation == now.iconRotation && fabsf(remainderf(now.iconTurn - was.iconTurn, 360.0f)) < ICON_REFACE_DEG;
}

// "|I<hash>" of the icon, "" without one (the key is then the same as before icons).
inline void iconKey(char *out, size_t n, const ringmodel::ShapeSpec &s) {
    if (n) out[0] = 0;
    if (!ringmodel::hasIcon(s)) return;
    char v[96];
    snprintf(v, sizeof v, "|%.2f|%.3f|%.1f|%.0f|%.3f,%.3f,%.3f|%d", (double)s.iconSize, (double)s.iconAlpha, (double)s.iconFade,
             (double)s.iconTurn, (double)s.iconR, (double)s.iconG, (double)s.iconB, s.iconAdd ? 1 : 0);
    uint64_t h = 0xCBF29CE484222325ull;
    for (const char *p : {(const char *)s.icon, (const char *)v})
        for (; *p; p++) h = (h ^ (uint8_t)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p)) * 0x100000001B3ull;
    snprintf(out, n, "|I%016llX", (unsigned long long)h);
}

} // namespace shapepath
