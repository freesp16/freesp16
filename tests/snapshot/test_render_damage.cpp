// The unit's soft path (app/GuiHost): deck's CPU renderer with damage tracking on rasterises a frame's damage only
// and hands those rects to the surface. That is right only if every frame ends as a full redraw leaves it, pixel for
// pixel: the sequences below go through one such renderer at the unit's canvas size (800 x 480, the 0.625 atlas) and
// every frame is compared with a full redraw of the same DrawList.
#include "snapshot/Fixture.h"
#include "snapshot/Screens.h"
#include "snapshot/Snapshot.h"

#include "deck/boards/sp16/Controls.h"
#include "deck/render/OffscreenRenderer.h"
#include "gui/screens/sequence/SequenceView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace
{
using gui::RollNote;
using Kind = hal::ControlEvent::Kind;
constexpr int kW = 800, kH = 480; // the unit's canvas

// One renderer with damage tracking on (the device's), frame by frame against a full redraw.
struct Tracked
{
    gui::OffscreenRenderer renderer;
    long frames = 0, partial = 0, idle = 0; // what the frames were: partial, or not drawn at all
    long leastDamage = kW * kH;              // the smallest partial damage, in pixels

    Tracked()
    {
        std::string error;
        REQUIRE(renderer.open(kW, kH, std::string(APP_SOURCE_DIR) + "/resources/atlas", error));
    }
    void check(const gui::DrawList& dl, std::string_view what)
    {
        gui::FrameTiming t;
        const auto got = renderer.draw(dl, &t);
        REQUIRE(got.size() == static_cast<std::size_t>(kW) * static_cast<std::size_t>(kH));
        const auto full = snapshot::render(dl, kW, kH);
        ++frames;
        if (t.damagedPixels == 0)
            ++idle;
        else if (t.damagedPixels < kW * kH)
        {
            ++partial;
            leastDamage = std::min(leastDamage, t.damagedPixels);
        }
        long differing = 0;
        int first = -1;
        for (std::size_t i = 0; i < got.size(); ++i)
            if ((got[i] & 0x00ffffffu) != full.px[i])
            {
                if (first < 0)
                    first = static_cast<int>(i);
                ++differing;
            }
        INFO("frame " << frames << " (" << what << "), " << t.damagedPixels << " px damaged: " << differing
                      << " pixels differ from a full redraw, the first at " << (first % kW) << ", " << (first / kW));
        CHECK(differing == 0);
    }
};

// A note track's SEQUENCE, driven frame by frame (16 ms apart: the shell's animations are seen in between).
struct RollRig
{
    snapshot::ShellFixture fx;
    gui::screens::SequenceView view;
    std::vector<RollNote> notes {{60, 100, 0, 120}, {64, 90, 240, 60}, {67, 110, 240, 240},
                                 {62, 100, 480, 120}, {55, 80, 840, 480}, {72, 100, 1440, 240}};
    Tracked tracked;
    double now = 10000;

    RollRig()
    {
        view.length = 16;
        view.noteTrack = true;
        view.notes = notes;
        fx.views["sequence"] = &view;
        fx.shell->state().selectedTrack = 3;
        REQUIRE(fx.shell->open("track.sequence"));
        frames("the screen opens", 16);
    }
    void frames(std::string_view what, int count = 4)
    {
        for (int i = 0; i < count; ++i)
        {
            now += 16;
            fx.dl.clear();
            fx.shell->frame(fx.dl, now);
            tracked.check(fx.dl, what);
        }
    }
    void touch(float x, float y, std::int16_t phase, std::string_view what)
    {
        hal::ControlEvent e;
        e.control = sp16::Control::Screen;
        e.kind = Kind::Touch;
        e.value = phase;
        e.x = static_cast<std::int16_t>(x / gui::touch::kToCanvas);
        e.y = static_cast<std::int16_t>(y / gui::touch::kToCanvas);
        fx.shell->dispatch(e, now);
        frames(what, 1);
    }
    void wheel(int detents, std::string_view what)
    {
        hal::ControlEvent e;
        e.control = sp16::Control::Selector;
        e.kind = Kind::Turn;
        e.value = static_cast<std::int16_t>(detents);
        fx.shell->dispatch(e, now);
        frames(what, 1);
    }
    void setNotes(std::vector<RollNote> changed, std::string_view what)
    {
        notes = std::move(changed);
        view.notes = notes;
        frames(what, 1);
    }
};
} // namespace

TEST_CASE("damage: every golden frame after the one before it is a full redraw, pixel for pixel", "[damage]")
{
    Tracked t;
    for (const auto& name : snapshot::goldenNames())
    {
        gui::DrawList dl;
        std::string error;
        if (! snapshot::loadGolden(name, dl, error))
            FAIL("golden " << name << ": " << error);
        t.check(dl, name);
    }
    CHECK(t.frames == static_cast<long>(snapshot::goldenNames().size()));
    CHECK(t.partial > 0); // the path is exercised: not every frame was drawn in full
}

TEST_CASE("damage: the roll panned, zoomed, edited and left draws as a full redraw does", "[damage][roll]")
{
    RollRig r;
    // The pan, in the small steps a finger sends.
    r.touch(400, 304, gui::touch::kDown, "the pan's press");
    for (int i = 1; i <= 10; ++i)
        r.touch(400, 304.0f - 16.0f * static_cast<float>(i), gui::touch::kDrag, "the pan drags");
    r.touch(400, 144, gui::touch::kUp, "the pan's release");
    // The zoom on the keys, up and down.
    r.touch(60, 304, gui::touch::kDown, "the zoom's press");
    for (int i = 1; i <= 12; ++i)
        r.touch(60, 304.0f - 16.0f * static_cast<float>(i), gui::touch::kDrag, "zooms in");
    r.touch(60, 112, gui::touch::kUp, "the zoom's release");
    r.touch(60, 112, gui::touch::kDown, "the zoom's press again");
    for (int i = 1; i <= 6; ++i)
        r.touch(60, 112.0f + 32.0f * static_cast<float>(i), gui::touch::kDrag, "zooms out");
    r.touch(60, 304, gui::touch::kUp, "the zoom's release");
    // The selector walks the notes: the selection ring moves, the NOTE column counts.
    for (int i = 0; i < 7; ++i)
        r.wheel(1, "the selector turns");
    // The notes change under the view; the track and the scene change: the view is fitted again.
    r.setNotes({{60, 100, 0, 240}, {48, 90, 240, 60}, {91, 110, 600, 240}}, "notes replaced");
    r.setNotes({}, "no notes");
    r.fx.shell->selectTrack(4);
    r.frames("another track");
    r.fx.shell->state().scene = 2;
    r.frames("another scene");
    // While it plays: the playhead crosses the roll.
    r.fx.shell->state().playing = true;
    r.view.cells[2].kind = gui::StepKind::Full;
    for (int step = 1; step <= 16; ++step)
    {
        r.view.playStep = step;
        r.view.playFraction = 0.25f;
        r.frames("playing", 1);
    }
    // The velocity lane opens MOTION, BACK returns: the screens' transition is drawn while it lasts.
    r.fx.shell->state().playing = false;
    r.touch(400, 506, gui::touch::kDown, "the lane's press");
    r.touch(400, 506, gui::touch::kUp, "the lane's release");
    r.frames("MOTION opens", 16);

    CHECK(r.tracked.frames > 60);
    CHECK(r.tracked.partial > 20); // the pan, the zoom and the playhead are partial frames
    CHECK(r.tracked.leastDamage < 60000); // and some of them touch a small part of the canvas
}

TEST_CASE("damage: a frame without changes is not drawn, a forced one is drawn in full", "[damage]")
{
    RollRig r;
    r.frames("nothing happens", 5);
    // The same frame again: it is not the renderer that skips a frame (GuiHost does, on Shell::dirty); told to draw
    // it, it finds nothing damaged.
    const long idle0 = r.tracked.idle, frames0 = r.tracked.frames;
    for (int i = 0; i < 3; ++i)
        r.tracked.check(r.fx.dl, "the same frame again");
    CHECK(r.tracked.idle == idle0 + 3);
    CHECK(r.tracked.frames == frames0 + 3);

    r.tracked.renderer.renderer().invalidate();
    gui::FrameTiming t;
    (void) r.tracked.renderer.draw(r.fx.dl, &t);
    CHECK(t.damagedPixels == kW * kH);
}

TEST_CASE("damage: a frame is right after an idle one and after a forced full one", "[damage][roll]")
{
    RollRig r;
    r.touch(400, 304, gui::touch::kDown, "the pan's press");
    r.touch(400, 288, gui::touch::kDrag, "the pan drags");
    r.tracked.check(r.fx.dl, "the same frame again");
    r.tracked.check(r.fx.dl, "the same frame again");
    r.touch(400, 272, gui::touch::kDrag, "the pan drags on");
    r.tracked.renderer.renderer().invalidate();
    r.frames("forced in full");
    r.touch(400, 256, gui::touch::kDrag, "the pan drags on");
    r.touch(400, 256, gui::touch::kUp, "the pan's release");
    CHECK(r.tracked.frames > 8);
}
