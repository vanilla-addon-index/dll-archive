// Ground shape fits: which goes first and how many a frame (1.1, pure logic, tested by
// tests/test_shapemerge.cpp's gsim). Used by models.cpp's tickModels.
//
// A ground shape (DP_SpawnGroundShape, DP_AttachGroundShape) is shown flat until the world
// update fits it to the ground: at the height of its point, so under any rock. The fits run
// in the world update after the per-model work (units' positions, entities, the merged
// shapes' group), within budgets. Until 11 Dec 2026 (drapeVersion 3):
// - the time budget was the whole update's (3 ms from its start): in Molten Core, with 22
//   rings on Garr's pack and three game clients open, the work before the fits took ~3 ms
//   on most frames, so the fits hardly ever started (5 shapes of 22 fitted after minutes);
// - the shapes waiting longest went first, flat or already fitted alike;
// - a first fit laid the edges too (~270 rays more for a ring of 23 yards, 1.1 relief).
// Now:
// - the fits always have GROUND_RAY_MS from their own start (the ray budget's time); past
//   it, more start only while the update is under its REFIT_BUDGET_MS. The work before them
//   no longer starves them; their own cost per frame is the same as before;
// - shapes never fitted (shown flat) go before the others (fitted, moved or changed);
// - an attached shape's first fit is the grid's only (fit key `~`); its edges come with the
//   fit made once its unit stands still (EDGE_STILL_MS), after the first fits of the others;
// - a fit cut short by the ray budget PENDING_TURNS times in a row goes behind the others
//   waiting (its rays kept in the cache), so one long fit cannot keep the others waiting.
#pragma once

#include <stdint.h>

namespace fitsched {

constexpr int FITS_PER_FRAME = 4;      // fits made (each a creation too)
constexpr int CREATES_PER_FRAME = 4;   // entities created by the update
constexpr double REFIT_BUDGET_MS = 3.0; // the update's time, from its start
constexpr double GROUND_RAY_MS = 2.0;   // rays cast a frame, from the fits' start
constexpr int PENDING_TURNS = 4;        // fits cut short in a row before the others go first

// a before b: never fitted first, then the one waiting longest (its next fit time).
inline bool before(bool aFitted, uint32_t aNext, bool bFitted, uint32_t bNext) {
    if (aFitted != bFitted) return !aFitted;
    return (int32_t)(aNext - bNext) < 0;
}

// May another fit start? made: fits made this frame; created: entities created by the
// update; updateMs: since the update started; fitsMs: since the fits started. The first one
// always may (fitsMs 0).
inline bool mayStart(int made, int created, double updateMs, double fitsMs) {
    if (made >= FITS_PER_FRAME || created >= CREATES_PER_FRAME) return false;
    return fitsMs < GROUND_RAY_MS || updateMs < REFIT_BUDGET_MS;
}

// Does this fit lay the edges on the ground (ringmodel::drapeMeshEdges)? A spawned shape
// always; an attached one once fitted and its unit still for EDGE_STILL_MS (still).
inline bool edges(bool attached, bool fitted, bool still) { return !attached || (fitted && still); }

} // namespace fitsched
