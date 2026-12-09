// track.playback.setSlice against v1's frame (tests/snapshot/v1/track_playback_setSlice.dl): opened from HOME on track 1 with v1's default data.
#include "snapshot/Screens.h"

#include "gui/screens/playback/SampleView.h"
#include "gui/screens/setslice/SliceView.h"

#include <array>
#include <cstdint>
#include <span>

TEST_CASE("snapshot.track_playback_setSlice: v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::v1PlaybackDefaults(fx);
    snapshot::checkScreen(fx, "track.playback.setSlice", "track_playback_setSlice");
}

// SLICE No. "also set by hitting a pad": the view's pad hit selects the slice the pad stands for; one from before the
// screen opened does not. (The app counts a hit's pad in gui::UiState — surface::PadModes through app::SurfaceHost —
// and its "slices" view names the slice: tests/unit/app.)
TEST_CASE("SET SLICE: a pad hit selects the slice it stands for; one from before the screen does not", "[setslice]")
{
    snapshot::ShellFixture fx;
    const float quiet[64] = {};
    const gui::WaveOverview::Level level {quiet, quiet, 64, 250.0};
    const gui::WaveOverview overview {std::span<const gui::WaveOverview::Level>(&level, 1), 16000};
    gui::screens::SampleViews samples;
    samples.tracks[0].overview = &overview;
    samples.tracks[0].frames = 16000;
    std::array<std::int64_t, 40> starts {};
    for (std::size_t k = 0; k < starts.size(); ++k)
        starts[k] = static_cast<std::int64_t>(k) * 400;
    gui::screens::SliceView slices;
    slices.starts = {starts.data(), starts.size()};
    slices.canAdd = true;
    fx.views["samples"] = &samples;
    fx.views["slices"] = &slices;
    const auto sliceNo = [&fx] { return fx.shell->strip().model().columns[0].value; };
    // What the "slices" view reports for a pad hit: the count of hits and the pad's slice (−1: the pad has none).
    const auto hit = [&](int slice) {
        ++fx.shell->state().slicePadHits;
        slices.padHits = fx.shell->state().slicePadHits;
        slices.lastPadSlice = slice;
    };

    hit(3); // a pad while the screen was not open
    REQUIRE(fx.shell->open("track.playback.setSlice"));
    fx.settle();
    CHECK(sliceNo() == 1.0f); // slice 1: the first look takes no hit

    hit(6);
    fx.settle();
    CHECK(sliceNo() == 7.0f); // pad 7 of AREA 1
    hit(15);
    fx.settle();
    CHECK(sliceNo() == 16.0f);
    slices.area = 1; // AREA 2: its pad n is slice 16 + n
    hit(16 + 2);
    fx.settle();
    CHECK(sliceNo() == 19.0f);
    hit(-1); // a pad of the AREA without a slice
    fx.settle();
    CHECK(sliceNo() == 19.0f); // selects nothing
}
