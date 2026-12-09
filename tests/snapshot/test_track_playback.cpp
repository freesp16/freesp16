// PLAYBACK against v1's frame (tests/snapshot/v1/track_playback.dl): track 1 (Kick_01) with no sample overview — the
// empty editor, overview and zoom gauge, the rail and the PLAYBACK strip with v1's defaults.
// GRID SNAP (PLY-004) on a track with a sample: a detent of the START / LOOP START / LENGTH knobs moves the flag one
// line of the grid drawn behind the waveform (the equal grid of 16 here, or the moved / added slice points), as a
// dragged flag lands on the lines; without GRID SNAP the knobs keep the shell's own step.
#include "snapshot/Screens.h"

#include "deck/boards/sp16/Controls.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/setslice/SliceView.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace
{
using Kind = hal::ControlEvent::Kind;

// PLAYBACK on track 1, with a 16000-frame sample unless asked otherwise: at zoom 1 the editor's plot (944 lpx wide)
// shows the whole sample, a line of the 16 grid every 1000 frames (59 lpx).
struct PlaybackRig
{
    std::array<float, 64> quiet {}; // a flat overview
    gui::WaveOverview::Level level {quiet.data(), quiet.data(), 64, 250.0};
    gui::WaveOverview overview {std::span<const gui::WaveOverview::Level>(&level, 1), 16000};
    gui::screens::SampleViews samples;
    gui::screens::SliceView slices;
    std::array<std::int64_t, 64> points {}; // what "slices" reports as the moved / added points
    snapshot::ShellFixture fx;              // last: its shell goes first, while the views above are still there
    double now = 10000;

    explicit PlaybackRig(bool sample = true)
    {
        if (sample)
        {
            samples.tracks[0].overview = &overview;
            samples.tracks[0].frames = 16000;
            fx.views["samples"] = &samples;
            fx.views["slices"] = &slices;
        }
        REQUIRE(fx.shell->open("track.playback"));
        fx.settle();
    }
    std::uint16_t scope() const { return fx.shell->state().trackScope(); }
    float get(std::string_view key) const { return fx.values.get(key, scope()); }
    void set(std::string_view key, float v) { fx.values.set(key, scope(), v); }
    void event(const hal::ControlEvent& e)
    {
        now += 50;
        fx.shell->dispatch(e, now);
        fx.settle();
    }
    // Knob n (1–6; START is 2, LOOP START 3, LENGTH 4) turned by detents.
    void knob(int n, int detents)
    {
        hal::ControlEvent e;
        e.control = static_cast<hal::Control>(static_cast<int>(sp16::Control::Knob1) + n - 1);
        e.kind = Kind::Turn;
        e.value = static_cast<std::int16_t>(detents);
        event(e);
    }
    // A touch at x in the editor's upper half. x is in the panel's own units (800 across, x 1.6 = canvas lpx), so a
    // given value lands where it says.
    void touch(int x, std::int16_t phase)
    {
        hal::ControlEvent e;
        e.control = sp16::Control::Screen;
        e.kind = Kind::Touch;
        e.value = phase;
        e.x = static_cast<std::int16_t>(x);
        e.y = static_cast<std::int16_t>(240 / gui::touch::kToCanvas);
        event(e);
    }
};
} // namespace

TEST_CASE("snapshot.track_playback: PLAYBACK is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::v1PlaybackDefaults(fx);
    snapshot::checkScreen(fx, "track.playback", "track_playback");
}

TEST_CASE("PLAYBACK GRID SNAP: a detent of START moves the flag one grid line", "[playback]")
{
    PlaybackRig r;
    r.set("playback.gridSnap", 1);
    r.knob(2, 1);
    CHECK(r.get("playback.start") == 1000);
    r.knob(2, 2);
    CHECK(r.get("playback.start") == 3000);
    r.knob(2, -1);
    CHECK(r.get("playback.start") == 2000);
    r.knob(2, 100);
    CHECK(r.get("playback.start") == 15000); // the last line before the sample's end
    r.knob(2, -100);
    CHECK(r.get("playback.start") == 0);

    r.set("playback.start", 2600); // a value between the lines
    r.knob(2, 1);
    CHECK(r.get("playback.start") == 4000); // one line on from the nearest
    r.knob(2, -1);
    CHECK(r.get("playback.start") == 3000);
    r.set("playback.start", 2600);
    r.knob(2, -1);
    CHECK(r.get("playback.start") == 2000); // and one line back

    r.fx.shell->state().shift = true; // the fine turn moves the flag by lines too: it stays on the grid
    r.knob(2, 1);
    r.fx.shell->state().shift = false;
    CHECK(r.get("playback.start") == 3000);
}

TEST_CASE("PLAYBACK GRID SNAP: a detent of LENGTH moves the END flag one grid line", "[playback]")
{
    PlaybackRig r;
    r.set("playback.gridSnap", 1);
    r.set("playback.start", 3000);
    r.knob(4, -1); // LENGTH 0 is the whole sample: its END is the sample's end, the last line
    CHECK(r.get("playback.length") == 12000);
    r.knob(4, -1);
    CHECK(r.get("playback.length") == 11000);
    r.knob(4, -10);
    CHECK(r.get("playback.length") == 1000); // the first line past START
    r.knob(4, -1);
    CHECK(r.get("playback.length") == 1000); // no further: a region keeps START < END
    r.knob(4, 3);
    CHECK(r.get("playback.length") == 4000);
    r.knob(4, 100);
    CHECK(r.get("playback.length") == 13000); // the sample's end
}

TEST_CASE("PLAYBACK GRID SNAP: a detent of LOOP START moves the flag one line, not below START", "[playback]")
{
    PlaybackRig r;
    r.set("playback.gridSnap", 1);
    r.set("playback.start", 3000);
    r.knob(3, 1); // a LOOP START before START is shown at START: it moves on from there
    CHECK(r.get("playback.loopStart") == 4000);
    r.knob(3, -3);
    CHECK(r.get("playback.loopStart") == 3000); // the first line at or after START
    r.knob(3, 100);
    CHECK(r.get("playback.loopStart") == 15000);
}

TEST_CASE("PLAYBACK: without GRID SNAP the knobs keep their 441-frame step", "[playback]")
{
    PlaybackRig r;
    r.knob(2, 1);
    CHECK(r.get("playback.start") == 441);
    r.knob(4, 1);
    CHECK(r.get("playback.length") == 441);
}

TEST_CASE("PLAYBACK GRID SNAP: with no sample the knobs keep their 441-frame step", "[playback]")
{
    PlaybackRig r(false);
    r.set("playback.gridSnap", 1);
    r.knob(2, 1);
    CHECK(r.get("playback.start") == 441);
    r.knob(3, -1);
    CHECK(r.get("playback.loopStart") == 0);
}

TEST_CASE("PLAYBACK GRID SNAP: while a step is held the knob writes the step's lock", "[playback]")
{
    PlaybackRig r;
    r.set("playback.gridSnap", 1);
    r.fx.shell->state().stepHeld = 5;
    r.knob(2, 1);
    float lock = -1;
    REQUIRE(r.fx.values.lockOf("playback.start", r.scope(), 5, lock));
    CHECK(lock == 1000);
    CHECK(r.get("playback.start") == 0); // the track's own value stays
    r.knob(2, 1);
    REQUIRE(r.fx.values.lockOf("playback.start", r.scope(), 5, lock));
    CHECK(lock == 2000); // the next turn starts from the lock
    CHECK(r.fx.shell->strip().model().columns[1].locked);
}

TEST_CASE("PLAYBACK GRID SNAP: the moved slice points are the lines", "[playback]")
{
    PlaybackRig r;
    r.set("playback.gridSnap", 1);
    r.points[0] = 0, r.points[1] = 700, r.points[2] = 2500;
    r.slices.starts = {r.points.data(), 3};
    r.slices.customPoints = true;

    r.knob(2, 1);
    CHECK(r.get("playback.start") == 700);
    r.knob(2, 1);
    CHECK(r.get("playback.start") == 2500);
    r.knob(2, 1);
    CHECK(r.get("playback.start") == 2500); // the last point

    r.set("playback.start", 0);
    r.knob(4, -1); // the END flag: the sample's end, then the points from the second
    CHECK(r.get("playback.length") == 2500);
    r.knob(4, -1);
    CHECK(r.get("playback.length") == 700);
    r.knob(4, -1);
    CHECK(r.get("playback.length") == 700); // it stays past START
}

TEST_CASE("PLAYBACK GRID SNAP: a dragged flag lands on the lines", "[playback]")
{
    PlaybackRig r;
    r.set("playback.gridSnap", 1);
    // START's flag is at the editor's left edge (canvas x 232): the finger takes it 8 lpx to its right.
    r.touch(150, gui::touch::kDown);
    r.touch(162, gui::touch::kDrag); // 19 lpx = 325 frames: still nearer the line it left
    CHECK(r.get("playback.start") == 0);
    r.touch(175, gui::touch::kDrag); // 40 lpx = 678 frames: past the half of the first cell
    CHECK(r.get("playback.start") == 1000);
    r.touch(212, gui::touch::kDrag); // 99 lpx = 1681 frames
    CHECK(r.get("playback.start") == 2000);
    r.touch(250, gui::touch::kDrag); // 160 lpx = 2712 frames
    CHECK(r.get("playback.start") == 3000);
    r.touch(250, gui::touch::kUp);

    r.set("playback.gridSnap", 0);
    r.set("playback.start", 0);
    r.touch(150, gui::touch::kDown);
    r.touch(175, gui::touch::kDrag);
    CHECK(r.get("playback.start") == 677); // free of the grid
    r.touch(175, gui::touch::kUp);
}
