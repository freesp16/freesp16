// A note track's SEQUENCE (MIDI / AS-1 / PLUGIN): the piano roll alone is the screen — one view of the pattern, in
// step with the hardware sequencer (the grid follows the notes, model::Pattern::syncNoteSteps), so a tap selects a
// note, the wheel and the NOTE column edit them, the velocity lane opens MOTION and BACK returns to the roll; the
// roll never draws or erases notes by tapping (the step keys and the pads are the entry).
#include "snapshot/Fixture.h"
#include "snapshot/Screens.h"

#include "gui/screens/sequence/SequenceView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <vector>

namespace
{
using gui::RollNote;
using gui::screens::SequenceView;
using Kind = hal::ControlEvent::Kind;

struct NoteFixture
{
    snapshot::ShellFixture fx;
    SequenceView view;
    std::vector<RollNote> notes;
    double now = 10000;

    NoteFixture(int track = 2)
    {
        notes = {{60, 100, 0, 120}, {64, 90, 240, 60}, {67, 110, 240, 240}, {62, 100, 480, 120}, {55, 80, 840, 480}};
        view.length = 16;
        view.noteTrack = true;
        view.notes = notes;
        fx.views["sequence"] = &view;
        fx.shell->state().selectedTrack = track + 1;
        REQUIRE(fx.shell->open("track.sequence"));
        fx.settle();
    }
    void event(const hal::ControlEvent& e)
    {
        now += 50;
        fx.shell->dispatch(e, now);
        fx.settle();
    }
    void touch(float x, float y, std::int16_t phase)
    {
        hal::ControlEvent e;
        e.control = hal::Control::Screen;
        e.kind = Kind::Touch;
        e.value = phase;
        e.x = static_cast<std::int16_t>(x / gui::touch::kToCanvas);
        e.y = static_cast<std::int16_t>(y / gui::touch::kToCanvas);
        event(e);
    }
    void tap(float x, float y)
    {
        touch(x, y, gui::touch::kDown);
        touch(x, y, gui::touch::kUp);
    }
    void wheel(int detents)
    {
        hal::ControlEvent e;
        e.control = hal::Control::Selector;
        e.kind = Kind::Turn;
        e.value = static_cast<std::int16_t>(detents);
        event(e);
    }
    void knob(int n, int detents)
    {
        hal::ControlEvent e;
        e.control = static_cast<hal::Control>(static_cast<int>(hal::Control::Knob1) + n - 1);
        e.kind = Kind::Turn;
        e.value = static_cast<std::int16_t>(detents);
        event(e);
    }
    std::vector<gui::UiCommand> sent(std::string_view id) const
    {
        std::vector<gui::UiCommand> out;
        for (const auto& c : fx.commands)
            if (c.id == id)
                out.push_back(c);
        return out;
    }
};

// The roll's geometry over the whole body: panel 152 … 532, inner 158 … 526, ruler 22, lane 40, grid 184 … 482,
// the velocity lane 486 … 526.
constexpr float kLaneY = 506.0f;  // inside the velocity lane
constexpr float kGridY = 300.0f;  // inside the pitch grid
} // namespace

TEST_CASE("snapshot.track_sequence.notes: the roll alone is the screen; a tap never draws or erases", "[snapshot][notes]")
{
    NoteFixture f;
    const auto img = snapshot::render(f.fx.settle());
    snapshot::writePpm(img, std::string(APP_ARTIFACT_DIR) + "/sequence_notes.ppm");
    // Taps over the roll: on a note (selects it), on the empty field, twice in a row — no note is ever added or
    // removed (seq.noteAdd / seq.noteRemove are the roll's own dead ends; the strip's seq.stepNote is gone).
    f.tap(200, kGridY);
    f.tap(700, kGridY);
    f.tap(200, kGridY);
    CHECK(f.sent("seq.noteAdd").empty());
    CHECK(f.sent("seq.noteRemove").empty());
    CHECK(f.sent("seq.stepNote").empty());
    // The buttons' row below the roll still works and never reaches the roll's gestures.
    f.tap(1204, 580); // QUANTIZE opens the roll's menu
    CHECK(f.sent("seq.quantizeNotes").empty()); // the menu asks first
    const auto menu = snapshot::render(f.fx.settle());
    snapshot::writePpm(menu, std::string(APP_ARTIFACT_DIR) + "/sequence_notes_quantize.ppm");
    hal::ControlEvent back;
    back.control = hal::Control::Back;
    back.kind = Kind::Press;
    f.event(back);
    CHECK(f.fx.shell->current().id == "track.sequence");
}

TEST_CASE("snapshot.track_sequence.notes: the velocity lane opens MOTION; BACK returns to the roll", "[snapshot][notes]")
{
    NoteFixture f;
    f.touch(640, kLaneY, gui::touch::kDown);
    CHECK(f.fx.shell->current().id == "track.motion");
    f.touch(640, kLaneY, gui::touch::kUp);
    hal::ControlEvent back;
    back.control = hal::Control::Back;
    back.kind = Kind::Press;
    f.event(back);
    CHECK(f.fx.shell->current().id == "track.sequence");
    // The pitch grid: a touch selects, it does not navigate.
    f.touch(640, kGridY, gui::touch::kDown);
    CHECK(f.fx.shell->current().id == "track.sequence");
    f.touch(640, kGridY, gui::touch::kUp);
}

TEST_CASE("snapshot.track_sequence.notes: the wheel enters the notes and the NOTE column moves the selected one",
          "[snapshot][notes]")
{
    NoteFixture f;
    f.wheel(1); // enters the notes (nothing selected yet): the first note
    f.knob(6, 2); // the NOTE column (TRANSPOSE's place): two semitones up
    const auto moved = f.sent("seq.noteMove");
    REQUIRE(moved.size() == 1);
    CHECK((moved[0].c >> 16) == 62); // 60 + 2
    CHECK(f.sent("seq.noteRemove").empty()); // the roll never deletes: a tap selects, the wheel cycles
    CHECK(f.sent("seq.noteAdd").empty());
}

TEST_CASE("snapshot.track_sequence.notes: the roll is the same screen on a PLUGIN track", "[snapshot][notes]")
{
    // A PLUGIN instrument track (track 5): the same roll; its edits carry its track.
    NoteFixture f(4);
    f.fx.shell->state().tracks[4].typeBadge = "PLUG";
    f.fx.settle();
    const auto img = snapshot::render(f.fx.settle());
    snapshot::writePpm(img, std::string(APP_ARTIFACT_DIR) + "/sequence_notes_plugin.ppm");
    f.wheel(1);
    f.knob(5, 1); // the LENGTH column (SHIFT AREA's place): the selected note a step longer
    const auto len = f.sent("seq.noteLength");
    REQUIRE(len.size() == 1);
    CHECK(len[0].a == 4);
    CHECK(f.sent("seq.noteMove").empty()); // the SHIFT column would move it in time; this is the LENGTH one
}
