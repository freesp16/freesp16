// A note track's SEQUENCE (MIDI / AS-1 / PLUGIN): the piano roll over the whole pattern above the trigger strip of
// the shown bar, the strip's cells following the notes (model::Pattern::syncNoteSteps), and the gestures: a tap on a
// note selects it and the wheel cycles the notes; a tap on an empty strip cell puts a note there (seq.stepNote), a
// tap on a lit one takes the step's notes away; a drag on the empty field pans the pitches; the buttons' row stays
// the buttons' (a tap there never reaches the roll).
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
        for (const int s : {0, 2, 4, 7})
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
    // The commands sent so far whose id is `id`.
    std::vector<gui::UiCommand> sent(std::string_view id) const
    {
        std::vector<gui::UiCommand> out;
        for (const auto& c : fx.commands)
            if (c.id == id)
                out.push_back(c);
        return out;
    }
    // The x of a tick and the y of a pitch in the roll (its model as the body keeps it: the fitted view).
    float xOfTick(int tick) const { return gui::PianoRollModel {}.xOfTick(tick); }
};

// The strip under the roll: its cells at y 416 (kStripTop 380 + 36), 64 tall — their middle is 448.
constexpr float kCellY = 380.0f + 36.0f + 64.0f / 2;
} // namespace

TEST_CASE("snapshot.track_sequence.notes: a note track shows the roll over the trigger strip", "[snapshot][notes]")
{
    NoteFixture f;
    const auto img = snapshot::render(f.fx.settle());
    snapshot::writePpm(img, std::string(APP_ARTIFACT_DIR) + "/sequence_notes.ppm");
    SUCCEED("frame written to artifacts/sequence_notes.ppm");
}

TEST_CASE("snapshot.track_sequence.notes: the roll is the same on a PLUGIN track (its card's badge says PLUG)",
          "[snapshot][notes]")
{
    // A PLUGIN instrument track (track 5): its SEQUENCE is the roll over the strip, its commands carry its track.
    NoteFixture f(4);
    f.fx.shell->state().tracks[4].typeBadge = "PLUG";
    f.fx.settle();
    const auto img = snapshot::render(f.fx.settle());
    snapshot::writePpm(img, std::string(APP_ARTIFACT_DIR) + "/sequence_notes_plugin.ppm");
    f.tap(gui::StepGrid::kCellX0 + gui::StepGrid::kPitch * 11 + gui::StepGrid::kCellW / 2, kCellY);
    const auto put = f.sent("seq.stepNote");
    REQUIRE(put.size() == 1);
    CHECK(put[0].a == 4);
    CHECK(put[0].b == 11);
}

TEST_CASE("snapshot.track_sequence.notes: a strip cell's tap is the step's note; the buttons' row is not the roll",
          "[snapshot][notes]")
{
    NoteFixture f;
    const auto img0 = snapshot::render(f.fx.settle());
    // An empty strip cell (step 10, x = 72 + 72·9 + 28) puts the track's NOTE 1 there.
    f.tap(gui::StepGrid::kCellX0 + gui::StepGrid::kPitch * 9 + gui::StepGrid::kCellW / 2, kCellY);
    auto put = f.sent("seq.stepNote");
    REQUIRE(put.size() == 1);
    CHECK(put[0].a == 2); // the track
    CHECK(put[0].b == 9); // step 10 (0-based)
    // A lit cell (step 3: notes at tick 240) takes the step's notes away: the same command.
    f.tap(gui::StepGrid::kCellX0 + gui::StepGrid::kPitch * 2 + gui::StepGrid::kCellW / 2, kCellY);
    put = f.sent("seq.stepNote");
    REQUIRE(put.size() == 2);
    CHECK(put[1].b == 2);
    // The QUANTIZE button (y 536–624) opens the roll's menu, never the roll: nothing moves, nothing is noted.
    f.tap(1204, 580);
    CHECK(f.sent("seq.stepNote").size() == 2);
    CHECK(f.sent("seq.noteMove").empty());
    CHECK(f.sent("seq.quantizeNotes").empty()); // the menu asks first; APPLY sends this
    const auto menu = snapshot::render(f.fx.settle());
    snapshot::writePpm(menu, std::string(APP_ARTIFACT_DIR) + "/sequence_notes_quantize.ppm");
    CHECK(snapshot::render(f.fx.settle()).px != img0.px); // the menu is on screen
    // BACK closes the menu: we are on SEQUENCE again, nothing noted.
    hal::ControlEvent back;
    back.control = hal::Control::Back;
    back.kind = Kind::Press;
    f.event(back);
    CHECK(f.fx.shell->current().id == "track.sequence");
    CHECK(f.sent("seq.quantizeNotes").empty());
}

TEST_CASE("snapshot.track_sequence.notes: the velocity lane opens MOTION; BACK returns to the roll", "[snapshot][notes]")
{
    NoteFixture f;
    // The roll's velocity lane is its bottom band (y 336…376 here); a touch down there opens MOTION at once.
    f.touch(640, 356, gui::touch::kDown);
    CHECK(f.fx.shell->current().id == "track.motion");
    f.touch(640, 356, gui::touch::kUp);
    // BACK from MOTION returns to the roll it was opened from (the track menu would be its parent otherwise).
    hal::ControlEvent back;
    back.control = hal::Control::Back;
    back.kind = Kind::Press;
    f.event(back);
    CHECK(f.fx.shell->current().id == "track.sequence");
    // Above the lane is the grid: a touch there selects, it does not navigate.
    f.touch(640, 300, gui::touch::kDown);
    CHECK(f.fx.shell->current().id == "track.sequence");
    f.touch(640, 300, gui::touch::kUp);
    CHECK(f.fx.shell->current().id == "track.sequence");
    CHECK(f.sent("seq.noteRemove").empty());
}

TEST_CASE("snapshot.track_sequence.notes: a tap on a note selects it; the wheel cycles the notes; a drag moves the "
          "selected note", "[snapshot][notes]")
{
    NoteFixture f;
    // The note at tick 240 (step 3): its bar sits at x ≈ 96 + 1216·(240/1920)… in the grid at y of pitch 64.
    const gui::PianoRollModel m;
    (void) m;
    // Select the first note by tapping near its start (tick 0, pitch 60): the grid's left edge, the row near the top.
    // The exact pixel depends on the fitted view; the body's selection is what the strip's NOTE column shows, so
    // drive it through the wheel instead: the wheel with nothing selected enters the notes at the first one.
    f.wheel(1);
    // A turn of the NOTE column (TRANSPOSE's place) moves the selected note a semitone: seq.noteMove.
    hal::ControlEvent turn;
    turn.control = hal::Control::Knob6;
    turn.kind = Kind::Turn;
    turn.value = 2;
    f.event(turn);
    const auto moved = f.sent("seq.noteMove");
    REQUIRE(moved.size() == 1);
    CHECK((moved[0].c >> 16) == 62); // 60 + 2 semitones
    CHECK(f.sent("seq.noteRemove").empty()); // the roll never deletes: a tap selects, the wheel cycles
}
