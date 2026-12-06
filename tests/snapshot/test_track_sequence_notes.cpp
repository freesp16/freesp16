// A note track's SEQUENCE (MIDI / AS-1 / PLUGIN): the piano roll alone is the screen — one view of the pattern, in
// step with the hardware sequencer (the grid follows the notes, model::Pattern::syncNoteSteps), so a tap selects a
// note, the wheel and the NOTE column edit them, the velocity lane opens MOTION and BACK returns to the roll; the
// roll never draws or erases notes by tapping (the step keys and the pads are the entry).
#include "snapshot/Fixture.h"
#include "snapshot/Screens.h"

#include "deck/boards/sp16/Controls.h"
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
        for (const int s : {0, 2, 4, 7}) // the triggers the notes' grid holds (syncNoteSteps)
            view.cells[static_cast<std::size_t>(s)].kind = gui::StepKind::Full;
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
        e.control = sp16::Control::Screen;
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
        e.control = sp16::Control::Selector;
        e.kind = Kind::Turn;
        e.value = static_cast<std::int16_t>(detents);
        event(e);
    }
    void knob(int n, int detents)
    {
        hal::ControlEvent e;
        e.control = static_cast<hal::Control>(static_cast<int>(sp16::Control::Knob1) + n - 1);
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
    // Taps over the roll — on a note, on the empty field, a drag over a note — never select, add, remove or move
    // anything: the touch only scrolls (the selector is the notes' interface).
    f.tap(200, kGridY);
    f.tap(700, kGridY);
    f.touch(300, kGridY, gui::touch::kDown);
    f.touch(300, kGridY - 40, gui::touch::kDrag);
    f.touch(300, kGridY - 60, gui::touch::kUp);
    CHECK(f.sent("seq.noteAdd").empty());
    CHECK(f.sent("seq.noteRemove").empty());
    CHECK(f.sent("seq.stepNote").empty());
    CHECK(f.sent("seq.noteMove").empty());
    // The buttons' row below the roll still works and never reaches the roll's gestures.
    f.tap(1204, 580); // QUANTIZE opens the roll's menu
    CHECK(f.sent("seq.quantizeNotes").empty()); // the menu asks first
    const auto menu = snapshot::render(f.fx.settle());
    snapshot::writePpm(menu, std::string(APP_ARTIFACT_DIR) + "/sequence_notes_quantize.ppm");
    hal::ControlEvent back;
    back.control = sp16::Control::Back;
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
    back.control = sp16::Control::Back;
    back.kind = Kind::Press;
    f.event(back);
    CHECK(f.fx.shell->current().id == "track.sequence");
    // The pitch grid: a touch selects, it does not navigate.
    f.touch(640, kGridY, gui::touch::kDown);
    CHECK(f.fx.shell->current().id == "track.sequence");
    f.touch(640, kGridY, gui::touch::kUp);
}

TEST_CASE("snapshot.track_sequence.notes: the selector walks the elements, then the notes, as in the menus",
          "[snapshot][notes]")
{
    NoteFixture f;
    f.wheel(1); // TRIGGER TYPE → BAR
    f.wheel(1); // BAR → CLEAR
    f.wheel(1); // CLEAR → QUANTIZE
    CHECK(f.sent("seq.noteMove").empty()); // over the elements: nothing of the roll moves
    f.wheel(1); // QUANTIZE → the notes (the first one)
    f.knob(6, 2); // the NOTE column (TRANSPOSE's place): two semitones up
    const auto moved = f.sent("seq.noteMove");
    REQUIRE(moved.size() == 1);
    CHECK((moved[0].c >> 16) == 62); // 60 + 2
    CHECK(f.sent("seq.noteRemove").empty()); // the roll never deletes: a tap selects, the wheel cycles
    CHECK(f.sent("seq.noteAdd").empty());
    // Back before the first note: out to QUANTIZE; further turns walk the elements again.
    f.wheel(-1);
    CHECK(f.sent("seq.noteMove").size() == 1);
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
    f.wheel(1);
    f.wheel(1);
    f.wheel(1); // the elements, then into the notes (the first one)
    f.knob(5, 1); // the LENGTH column (SHIFT AREA's place): the selected note a step longer
    const auto len = f.sent("seq.noteLength");
    REQUIRE(len.size() == 1);
    CHECK(len[0].a == 4);
    CHECK(f.sent("seq.noteMove").empty()); // the SHIFT column would move it in time; this is the LENGTH one
}

TEST_CASE("snapshot.track_sequence.notes: a step key is the trigger while the roll is open; CLEAR asks over all bars",
          "[snapshot][notes]")
{
    NoteFixture f;
    // Step key 10 of the shown bar (the screen captures the step keys; the body edits the notes): an empty step
    // gets the track's NOTE 1, so its trigger lights with everything else.
    hal::ControlEvent press;
    press.control = static_cast<hal::Control>(static_cast<int>(sp16::Control::Step1) + 9);
    press.kind = Kind::Press;
    f.event(press);
    hal::ControlEvent release = press;
    release.kind = Kind::Release;
    f.event(release);
    const auto put = f.sent("seq.stepNote");
    REQUIRE(put.size() == 1);
    CHECK(put[0].a == 2);  // the track
    CHECK(put[0].b == 9);  // step 10 (0-based)
    // CLEAR TRIGGERS asks over the whole pattern (b = −1), the notes going with the triggers.
    f.tap(1048 + 20, 580);
    const auto clear = f.sent("seq.confirmClear");
    REQUIRE(clear.size() == 1);
    CHECK(clear[0].a == 2);
    CHECK(clear[0].b == -1);
    CHECK(f.sent("seq.quantizeNotes").empty());
}
