// The quantize grid's wrap (the user's case): a note that leans past the pattern's end lands on the next pass's
// downbeat (tick 0) or on its own last grid slot — per the grid, in the button's quantize (domain) and in the
// recording's PAD QUANTIZE (engine) alike. A four-bar pattern: 64 steps × 120 ticks.
#include "domain/NoteEdits.h"
#include "engine/seq/Quantize.h"
#include "model/Pattern.h"

#include <catch_amalgamated.hpp>

using domain::quantizeNoteStart;
using engine::seq::quantizeHit;

namespace
{
constexpr int kLen = core::kStepsPerPattern;           // four bars
constexpr int kSpan = kLen * model::kNoteTicksPerStep; // 7680 ticks
} // namespace

TEST_CASE("quantize: a note leaning past the pattern's end wraps to tick 0 (the next pass's downbeat)")
{
    // A 16th grid: nearest line wins — the second half of the last slot leans to the downbeat, the first half stays.
    CHECK(quantizeNoteStart(kSpan - 20, 120, 0, kLen) == 0);
    CHECK(quantizeNoteStart(kSpan - 1, 120, 0, kLen) == 0);
    CHECK(quantizeNoteStart((kLen - 1) * 120 + 30, 120, 0, kLen) == (kLen - 1) * 120); // 63.25: its own slot
    CHECK(quantizeNoteStart((kLen - 1) * 120 + 90, 120, 0, kLen) == 0); // 63.75: the downbeat
    // A quarter grid: anything past the last beat's midpoint belongs to the downbeat.
    CHECK(quantizeNoteStart(kSpan - 100, 480, 0, kLen) == 0);
    CHECK(quantizeNoteStart(kSpan - 240, 480, 0, kLen) == 0); // the exact midpoint leans forward
    CHECK(quantizeNoteStart(kSpan - 241, 480, 0, kLen) == 15 * 480); // its own quarter
}

TEST_CASE("quantize: the grid spans the track's own loop (its TRACK LENGTH, else the pattern's)")
{
    model::Pattern p;
    p.length = 16;                     // the pattern holds four bars of a 64-step track
    p.trackLength[0] = kLen;           // track 1 runs the four bars
    CHECK(p.trackSteps(0) == kLen);
    CHECK(p.trackSteps(1) == 16);      // the other tracks loop the pattern's 16
    // A note at the four-bar track's end quantizes against 64 steps, not the pattern's 16.
    CHECK(quantizeNoteStart(kSpan - 20, 120, 0, p.trackSteps(0)) == 0);
}

TEST_CASE("quantize: the recording's PAD QUANTIZE wraps the same way")
{
    const auto barGrid = engine::seq::gridIn24ths(model::QuantizeUnit::Bar, kLen);
    const auto stepGrid = engine::seq::gridIn24ths(model::QuantizeUnit::Step, kLen);
    // A hit in the last slot's first half stays on it…
    auto r = quantizeHit(63.25, kLen, stepGrid, 0.0);
    CHECK(r.step == 63);
    CHECK_FALSE(r.wrapped);
    // …a hit past its midpoint leans to the next pass's step 0.
    r = quantizeHit(63.75, kLen, stepGrid, 0.0);
    CHECK(r.step == 0);
    CHECK(r.wrapped);
    // The bar grid over a four-bar pattern: the last bar's lean goes to the downbeat.
    r = quantizeHit(63.9, kLen, barGrid, 0.0);
    CHECK(r.step == 0);
    CHECK(r.wrapped);
}
