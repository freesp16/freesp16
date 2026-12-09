// A note track's SEQUENCE (MIDI / AS-1 / PLUGIN): the piano roll alone is the screen — one view of the pattern, in
// step with the hardware sequencer (the grid follows the notes, model::Pattern::syncNoteSteps), so a tap selects a
// note, the wheel and the NOTE column edit them, the velocity lane opens MOTION and BACK returns to the roll; the
// roll never draws or erases notes by tapping (the step keys and the pads are the entry).
// The roll's pitch view ([roll]): fitted until a drag pans it or the keys zoom it, then the user's, free over all the
// pitches; read back from the frames through the notes' rectangles.
#include "snapshot/Fixture.h"
#include "snapshot/Screens.h"

#include "deck/boards/sp16/Controls.h"
#include "gui/screens/sequence/SequenceView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <string_view>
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
    bool frames = true; // event() builds frames after each event, as the application's loop does between two

    // `drawn` false: the screen is open, but its first frame is not built yet — what a touch finds that was queued
    // behind the one that opened the screen.
    explicit NoteFixture(int track = 2, std::vector<RollNote> with = {}, bool drawn = true)
    {
        if (with.empty())
            with = {{60, 100, 0, 120}, {64, 90, 240, 60}, {67, 110, 240, 240}, {62, 100, 480, 120}, {55, 80, 840, 480}};
        notes = std::move(with);
        view.length = 16;
        view.noteTrack = true;
        for (const int s : {0, 2, 4, 7}) // the triggers the notes' grid holds (syncNoteSteps)
            view.cells[static_cast<std::size_t>(s)].kind = gui::StepKind::Full;
        view.notes = notes;
        fx.views["sequence"] = &view;
        fx.shell->state().selectedTrack = track + 1;
        REQUIRE(fx.shell->open("track.sequence"));
        if (drawn)
            fx.settle();
    }
    // The pattern changes (as a recorded or an edited note does): the view follows the vector.
    void setNotes(std::vector<RollNote> changed)
    {
        notes = std::move(changed);
        view.notes = notes;
    }
    void event(const hal::ControlEvent& e)
    {
        now += 50;
        fx.shell->dispatch(e, now);
        if (frames)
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
    void push()
    {
        hal::ControlEvent e;
        e.control = sp16::Control::SelectorPush;
        e.kind = Kind::Press;
        event(e);
        e.kind = Kind::Release;
        e.value = 0;
        event(e);
    }
    void back()
    {
        hal::ControlEvent e;
        e.control = sp16::Control::Back;
        e.kind = Kind::Press;
        event(e);
        e.kind = Kind::Release;
        e.value = 0;
        event(e);
    }
    // The NOTE column's text: the selected note's name (C5 = 60), a dash when none is.
    std::string noteColumn() const { return std::string(fx.shell->strip().model().columns[5].valueText); }
};

// The roll's geometry over the whole body: panel 152 … 532, inner 158 … 526, ruler 22, lane 40, grid 184 … 482,
// the velocity lane 486 … 526.
constexpr float kLaneY = 506.0f;  // inside the velocity lane
constexpr float kGridY = 300.0f;  // inside the pitch grid
constexpr float kGridX = 96.0f, kGridTop = 184.0f, kGridW = 1152.0f, kGridH = 298.0f;

// The top of a note's rectangle as the frame drew it: the rectangle starts at its onset's x, as wide as its
// duration, 2 lpx below its row's top. NaN when the roll did not draw the note in the grid (its row out of the view).
float noteTop(const gui::DrawList& dl, const RollNote& n)
{
    const float x = kGridX + kGridW * static_cast<float>(n.start) / 1920.0f;
    const float w = kGridX + kGridW * static_cast<float>(n.start + n.length) / 1920.0f - x;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && std::abs(c.rect.x - x) < 0.01f && std::abs(c.rect.w - w) < 0.01f &&
            c.rect.y >= kGridTop + 1.99f && c.rect.y < kGridTop + kGridH)
            return c.rect.y;
    return std::numeric_limits<float>::quiet_NaN();
}

// The centre line of a key's label in the keys' strip (the catalogue's names: C0 = 0): NaN when it is not drawn.
float labelY(const gui::DrawList& dl, std::string_view label)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && c.rect.x < kGridX && dl.textOf(c) == label)
            return c.rect.y;
    return std::numeric_limits<float>::quiet_NaN();
}

// The roll's pitch view as a frame draws it, from two drawn notes of different pitches.
struct PitchView
{
    float row = 0; // a row's height in lpx
    float top = 0; // the pitch at the grid's top edge
};
PitchView pitchView(const gui::DrawList& dl, const RollNote& high, const RollNote& low)
{
    const float yh = noteTop(dl, high), yl = noteTop(dl, low);
    REQUIRE_FALSE(std::isnan(yh));
    REQUIRE_FALSE(std::isnan(yl));
    PitchView v;
    v.row = (yl - yh) / static_cast<float>(high.note - low.note);
    v.top = static_cast<float>(high.note) + (yh - 2.0f - kGridTop) / v.row;
    return v;
}

// The colour a button's rect is filled with in a frame (its face: another colour while the button shows its press);
// 0 when the frame has no such fill.
std::uint32_t faceColour(const gui::DrawList& dl, float x, float y, float w, float h)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && c.rect.x == x && c.rect.y == y && c.rect.w == w && c.rect.h == h)
            return c.argb;
    return 0;
}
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

TEST_CASE("SHIFT with no note selected shifts every note of the pattern, not the shown bar's only", "[notes]")
{
    NoteFixture f; // notes in both bars (steps 0, 8, 16, 28)
    f.knob(4, 1);  // SHIFT
    const auto shifted = f.sent("seq.shift");
    REQUIRE(shifted.size() == 1);
    CHECK(shifted[0].a == 2);  // the track
    CHECK(shifted[0].b == -1); // the whole pattern: the roll has no bar of its own (the notes are its sound)
    CHECK(shifted[0].c == 1);
    CHECK(f.sent("seq.noteMove").empty()); // nothing is selected: no note moved alone
}

TEST_CASE("a deleted note hands the selector to its neighbour; the last one, to TRIGGER TYPE", "[notes]")
{
    NoteFixture f;
    f.push(); // over the screen's elements: TRIGGER TYPE is activated, no note is touched
    CHECK(f.sent("seq.noteRemove").empty());
    for (int i = 0; i < 4; ++i)
        f.wheel(1); // the elements, then into the notes (the first one)
    CHECK(f.noteColumn() == "C5");
    // The view loses a deleted note (the test does what the model does); the selector is on the next one.
    f.push();
    auto removed = f.sent("seq.noteRemove");
    REQUIRE(removed.size() == 1);
    CHECK(removed[0].a == 2);
    CHECK(removed[0].b == 0);
    CHECK(f.noteColumn() == "E5");
    f.setNotes({{64, 90, 240, 60}, {67, 110, 240, 240}, {62, 100, 480, 120}, {55, 80, 840, 480}});
    f.fx.settle();
    CHECK(f.noteColumn() == "E5"); // still the next one, now the first
    f.push();
    removed = f.sent("seq.noteRemove");
    REQUIRE(removed.size() == 2);
    CHECK(removed[1].b == 0);
    CHECK(f.noteColumn() == "G5");
    // On to the last note: deleted, the selector falls back to the one before it.
    f.setNotes({{67, 110, 240, 240}, {62, 100, 480, 120}, {55, 80, 840, 480}});
    f.wheel(2);
    CHECK(f.noteColumn() == "G4");
    f.push();
    removed = f.sent("seq.noteRemove");
    REQUIRE(removed.size() == 3);
    CHECK(removed[2].b == 2);
    CHECK(f.noteColumn() == "D5");
    // The wheel goes on from there, as from any selected note.
    f.setNotes({{67, 110, 240, 240}, {62, 100, 480, 120}});
    f.wheel(-1);
    CHECK(f.noteColumn() == "G5");
    f.wheel(1);
    CHECK(f.noteColumn() == "D5");
    // The last one goes: the selector leaves the roll for TRIGGER TYPE, a further push deletes nothing.
    f.setNotes({{62, 100, 480, 120}});
    f.push();
    removed = f.sent("seq.noteRemove");
    REQUIRE(removed.size() == 4);
    CHECK(removed[3].b == 0);
    CHECK(f.noteColumn() == "\xE2\x80\x94");
    f.setNotes({});
    f.fx.settle();
    CHECK(f.noteColumn() == "\xE2\x80\x94");
    f.push();
    CHECK(f.sent("seq.noteRemove").size() == 4);
    // The wheel walks the elements from TRIGGER TYPE: past QUANTIZE it stays there while the roll is empty (the
    // selector is never lost in a roll without notes), and its push is QUANTIZE's: on a note track the roll's
    // QUANTIZE menu, not a command.
    f.wheel(1);
    f.wheel(1);
    f.wheel(1);
    f.wheel(1);
    CHECK(f.fx.shell->popupDepth() == 0);
    f.push();
    CHECK(f.fx.shell->popupDepth() == 1);
    CHECK(f.sent("seq.noteRemove").size() == 4);
    // Back leaves the menu as it came: nothing is quantized, the roll is shown again without a selected note.
    f.back();
    CHECK(f.fx.shell->popupDepth() == 0);
    CHECK(f.sent("seq.quantizeNotes").empty());
    CHECK(f.noteColumn() == "\xE2\x80\x94");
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

// ---- the roll's pitch view ----
// The touches are in canvas lpx and round to the panel's own pixels (x 1.6) as the hardware's do: the y below are
// multiples of 1.6, so a drag travels exactly what it says.

TEST_CASE("the roll is fitted until a drag pans it; then the view is the user's", "[notes][roll]")
{
    NoteFixture f;
    // The notes 55 … 67 and their margin, 53 … 78: 26 rows of 298 / 26 lpx, the range's top at the grid's top.
    constexpr float kFit = kGridH / 26.0f;
    auto v = pitchView(f.fx.settle(), f.notes[2], f.notes[4]);
    CHECK(v.row == Catch::Approx(kFit));
    CHECK(v.top == Catch::Approx(78.0f));

    // A drag in the note field: the rows follow the finger (16 lpx up = towards the lower pitches), and they stay.
    f.touch(400, 304, gui::touch::kDown);
    f.touch(400, 288, gui::touch::kDrag);
    f.touch(400, 288, gui::touch::kUp);
    v = pitchView(f.fx.settle(5), f.notes[2], f.notes[4]);
    CHECK(v.row == Catch::Approx(kFit));
    CHECK(v.top == Catch::Approx(78.0f - 16.0f / kFit));
    // A note recorded above the range would move a fitted view; the user's stays.
    auto notes = f.notes;
    notes.push_back({90, 100, 1200, 120});
    f.setNotes(notes);
    v = pitchView(f.fx.settle(), f.notes[2], f.notes[4]);
    CHECK(v.top == Catch::Approx(78.0f - 16.0f / kFit));

    // Another track, then another scene: fitted again, to the range as it is now (53 … 92; the zoom stays, so the
    // view is its top: the notes 90 and 67).
    f.fx.shell->selectTrack(4);
    v = pitchView(f.fx.settle(), f.notes[5], f.notes[2]);
    CHECK(v.top == Catch::Approx(92.0f));
    f.fx.shell->selectTrack(3);
    f.touch(400, 304, gui::touch::kDown);
    f.touch(400, 288, gui::touch::kDrag);
    f.touch(400, 288, gui::touch::kUp);
    v = pitchView(f.fx.settle(), f.notes[5], f.notes[2]);
    CHECK(v.top == Catch::Approx(92.0f - 16.0f / kFit));
    f.fx.shell->state().scene = 2;
    v = pitchView(f.fx.settle(), f.notes[5], f.notes[2]);
    CHECK(v.top == Catch::Approx(92.0f));
}

TEST_CASE("the zoom on the keys counts the finger's whole travel and keeps its pitch under it", "[notes][roll]")
{
    NoteFixture f;
    constexpr float kFit = kGridH / 26.0f;
    const float under = 78.0f - (304.0f - kGridTop) / kFit; // the pitch under a finger at y 304 on the keys
    // Press at y 304 and drag up to 240, in the small steps a touch sends: they add up to the whole 64 lpx.
    f.touch(60, 304, gui::touch::kDown);
    for (int y = 288; y >= 240; y -= 16)
        f.touch(60, static_cast<float>(y), gui::touch::kDrag);
    f.touch(60, 240, gui::touch::kUp);
    auto v = pitchView(f.fx.settle(), f.notes[2], f.notes[0]);
    const float zoomed = kFit * std::exp(64.0f * 0.008f);
    CHECK(v.row == Catch::Approx(zoomed));
    CHECK(v.top == Catch::Approx(under + (240.0f - kGridTop) / zoomed));

    // The same travel in one event, down: back to the fitted rows and the notes' range.
    f.touch(60, 240, gui::touch::kDown);
    f.touch(60, 304, gui::touch::kDrag);
    f.touch(60, 304, gui::touch::kUp);
    v = pitchView(f.fx.settle(), f.notes[2], f.notes[4]);
    CHECK(v.row == Catch::Approx(kFit));
    CHECK(v.top == Catch::Approx(78.0f));

    // The limits: a row is at most 28 lpx, and never smaller than the fit (down from up there: the range again).
    f.touch(60, 304, gui::touch::kDown);
    f.touch(60, 0, gui::touch::kDrag);
    f.touch(60, 0, gui::touch::kUp);
    v = pitchView(f.fx.settle(), f.notes[0], f.notes[4]);
    CHECK(v.row == Catch::Approx(28.0f));
    CHECK(v.top == Catch::Approx(under + (0.0f - kGridTop) / 28.0f));
    f.touch(60, 200, gui::touch::kDown);
    f.touch(60, 480, gui::touch::kDrag);
    f.touch(60, 480, gui::touch::kUp);
    v = pitchView(f.fx.settle(), f.notes[2], f.notes[4]);
    CHECK(v.row == Catch::Approx(kFit));
    CHECK(v.top == Catch::Approx(78.0f));
}

TEST_CASE("the roll scrolls freely over all the pitches: C0 the bottom row, G10 the top", "[notes][roll]")
{
    // Notes over the whole range of the pitches, C0 … G10 (127).
    NoteFixture f(2, {{0, 100, 0, 120},
                      {8, 100, 240, 120},
                      {60, 100, 480, 120},
                      {120, 100, 720, 120},
                      {127, 100, 960, 120}});
    // Fitted, all 128 rows are in view: nothing to scroll.
    auto v = pitchView(f.fx.settle(), f.notes[4], f.notes[0]);
    CHECK(v.row == Catch::Approx(kGridH / 128.0f));
    CHECK(v.top == Catch::Approx(127.0f));
    // Zoomed in on the keys, a finger low on them: 28-lpx rows, and the view lands at the bottom, C0 its bottom row.
    f.touch(60, 480, gui::touch::kDown);
    f.touch(60, 0, gui::touch::kDrag);
    f.touch(60, 0, gui::touch::kUp);
    v = pitchView(f.fx.settle(), f.notes[1], f.notes[0]);
    CHECK(v.row == Catch::Approx(28.0f));
    CHECK(v.top == Catch::Approx(kGridH / 28.0f - 1.0f));
    // Down the note field, as far as a finger goes: G10 (127) is the top row.
    for (int i = 0; i < 2; ++i)
    {
        f.touch(400, 304, gui::touch::kDown);
        f.touch(400, 2000, gui::touch::kDrag);
        f.touch(400, 2000, gui::touch::kUp);
    }
    v = pitchView(f.fx.settle(), f.notes[4], f.notes[3]);
    CHECK(v.top == Catch::Approx(127.0f));
    // And up again, past the notes: C0 is the bottom row, its rectangle on the grid's bottom.
    for (int i = 0; i < 8; ++i)
    {
        f.touch(400, 480, gui::touch::kDown);
        f.touch(400, 0, gui::touch::kDrag);
        f.touch(400, 0, gui::touch::kUp);
    }
    v = pitchView(f.fx.settle(), f.notes[1], f.notes[0]);
    CHECK(v.top == Catch::Approx(kGridH / 28.0f - 1.0f));
    CHECK(noteTop(f.fx.settle(), f.notes[0]) == Catch::Approx(kGridTop + kGridH - 28.0f + 2.0f));
}

TEST_CASE("a roll with no notes yet is v1's default view, and is fitted when the notes come", "[notes][roll]")
{
    NoteFixture f;
    // Opened again over an empty track: a fresh roll, with nothing to fit.
    f.setNotes({});
    REQUIRE(f.fx.shell->open("track.menu"));
    f.fx.settle();
    REQUIRE(f.fx.shell->open("track.sequence"));
    // v1's view: rows of 11 lpx, 76 on top (E6): C5 (60) is 16 rows down the grid, its label half a row lower.
    const float c5 = kGridTop + 16.0f * 11.0f + 5.5f;
    CHECK(labelY(f.fx.settle(), "C5") == Catch::Approx(c5));

    // The first note, below that view (36, C4): fitted to its range, 34 … 59: the fitted rows (26 of them).
    constexpr float kFit = kGridH / 26.0f;
    f.setNotes({{36, 100, 0, 120}});
    CHECK(labelY(f.fx.settle(), "C4") == Catch::Approx(kGridTop + 11.0f * kFit + kFit / 2.0f));
    // One above, 84 (C7): the range grows to 34 … 86, its top on the grid's top.
    f.setNotes({{36, 100, 0, 120}, {84, 100, 240, 120}});
    const float c7 = kGridTop + 2.0f * kFit + kFit / 2.0f;
    CHECK(labelY(f.fx.settle(), "C7") == Catch::Approx(c7));
    // A drag up (the rows follow the finger): the user's view; the notes erased again, it stays.
    f.touch(400, 304, gui::touch::kDown);
    f.touch(400, 288, gui::touch::kDrag);
    f.touch(400, 288, gui::touch::kUp);
    f.setNotes({});
    CHECK(labelY(f.fx.settle(), "C7") == Catch::Approx(c7 - 16.0f));
    // Another track: fitted again; with nothing to fit, the top is v1's default (the zoom stays where it is).
    f.fx.shell->selectTrack(4);
    CHECK(labelY(f.fx.settle(), "C5") == Catch::Approx(kGridTop + 16.0f * kFit + kFit / 2.0f));
}

TEST_CASE("a roll gesture ends with its release, wherever the finger is", "[notes][roll]")
{
    NoteFixture f;
    f.touch(400, 304, gui::touch::kDown);
    f.touch(400, 288, gui::touch::kDrag);
    f.touch(400, 534, gui::touch::kUp); // released between the roll (to 532) and the buttons (from 536)
    const auto v = pitchView(f.fx.settle(), f.notes[2], f.notes[4]);
    // A drag that did not begin in the roll is no pan.
    f.touch(400, 534, gui::touch::kDown);
    f.touch(400, 304, gui::touch::kDrag);
    f.touch(400, 304, gui::touch::kUp);
    const auto after = pitchView(f.fx.settle(), f.notes[2], f.notes[4]);
    CHECK(after.top == Catch::Approx(v.top));
    CHECK(after.top == Catch::Approx(78.0f - 16.0f / (kGridH / 26.0f)));
}

TEST_CASE("a roll gesture whose release a popup took is over at the next press", "[notes][roll]")
{
    NoteFixture f;
    const float panned = 78.0f - 16.0f / (kGridH / 26.0f);
    f.touch(400, 304, gui::touch::kDown);
    f.touch(400, 288, gui::touch::kDrag);
    CHECK(pitchView(f.fx.settle(), f.notes[2], f.notes[4]).top == Catch::Approx(panned));
    // A key opens a modal popup while the finger is down: the popup takes the release. BACK closes it.
    f.fx.shell->state().shift = true;
    hal::ControlEvent key;
    key.control = sp16::Control::ExtTap; // SHIFT + TAP: the BPM quantize popup
    key.kind = Kind::Press;
    f.event(key);
    f.fx.shell->state().shift = false;
    REQUIRE(f.fx.shell->popupDepth() == 1);
    f.touch(400, 288, gui::touch::kUp);
    f.back();
    REQUIRE(f.fx.shell->popupDepth() == 0);
    REQUIRE(f.fx.shell->current().id == "track.sequence");
    // The next touch is on a button, TRIGGER TYPE's third segment: its press is the button's, its drag is no pan,
    // and it ends with the finger.
    f.fx.shell->state().stepEntry = 0;
    f.touch(400, 576, gui::touch::kDown);
    CHECK(f.fx.shell->state().stepEntry == 2);
    f.touch(400, 560, gui::touch::kDrag);
    f.touch(400, 560, gui::touch::kUp);
    CHECK(pitchView(f.fx.settle(), f.notes[2], f.notes[4]).top == Catch::Approx(panned));
}

TEST_CASE("a touch handled before the screen's first frame leaves the roll fitted, with rows", "[notes][roll]")
{
    // Touches queued behind the one that opened the screen are handled before any frame is built: the roll has its
    // default rows then, never none (a pan divides by them). The first frame shows the screen as it is fitted, on
    // the first track as on any other.
    for (const int track : {0, 2})
        for (const float x : {400.0f, 60.0f}) // a pan in the note field, a zoom on the keys
        {
            NoteFixture f(track, {}, false);
            f.frames = false;
            f.touch(x, 304, gui::touch::kDown);
            f.touch(x, 288, gui::touch::kDrag);
            f.touch(x, 288, gui::touch::kUp);
            f.frames = true;
            const auto v = pitchView(f.fx.settle(), f.notes[2], f.notes[4]);
            CHECK(v.row == Catch::Approx(kGridH / 26.0f));
            CHECK(v.top == Catch::Approx(78.0f));
        }
}

TEST_CASE("a roll opened over a wide range is fitted by its first frame", "[notes][roll]")
{
    // C4 and C7 with their margin, 34 … 86: 53 rows from the screen's first frame on, every note in view.
    NoteFixture f(2, {{36, 100, 0, 120}, {84, 100, 240, 120}});
    const auto v = pitchView(f.fx.settle(), f.notes[1], f.notes[0]);
    CHECK(v.row == Catch::Approx(kGridH / 53.0f));
    CHECK(v.top == Catch::Approx(86.0f));
    // The octaves' labels are drawn whatever the rows' height (the fitted view's rows are fine).
    CHECK_FALSE(std::isnan(labelY(f.fx.dl, "C5")));
    CHECK_FALSE(std::isnan(labelY(f.fx.dl, "C6")));
}

TEST_CASE("a button shows its press while the finger is on it, not once the popup it opened closed", "[notes]")
{
    NoteFixture f;
    for (auto& c : f.view.cells) // no trigger: CLEAR clears at once, it asks nothing
        c.kind = gui::StepKind::Empty;
    const std::uint32_t clear = faceColour(f.fx.settle(), 1008.0f, 536.0f, 120.0f, 88.0f);
    const std::uint32_t quantize = faceColour(f.fx.settle(), 1144.0f, 536.0f, 120.0f, 88.0f);
    REQUIRE((clear != 0 && quantize != 0));
    // CLEAR, held: pressed; released: as it was.
    f.touch(1064, 576, gui::touch::kDown);
    CHECK(faceColour(f.fx.dl, 1008.0f, 536.0f, 120.0f, 88.0f) != clear);
    f.touch(1064, 576, gui::touch::kUp);
    CHECK(faceColour(f.fx.settle(), 1008.0f, 536.0f, 120.0f, 88.0f) == clear);
    // QUANTIZE opens the roll's menu by its press; the menu takes the release, and closes by BACK: the button is
    // not left pressed.
    f.touch(1204, 576, gui::touch::kDown);
    REQUIRE(f.fx.shell->popupDepth() == 1);
    f.touch(1204, 576, gui::touch::kUp);
    f.back();
    REQUIRE(f.fx.shell->popupDepth() == 0);
    CHECK(faceColour(f.fx.settle(), 1144.0f, 536.0f, 120.0f, 88.0f) == quantize);
}

TEST_CASE("a zoomed-in view follows the selector's note", "[notes][roll]")
{
    NoteFixture f;
    // Zoomed in on the keys, about a finger at y 304: 28-lpx rows from 61 down, over the notes 60 and 55.
    f.touch(60, 304, gui::touch::kDown);
    f.touch(60, 0, gui::touch::kDrag);
    f.touch(60, 0, gui::touch::kUp);
    const float top = 78.0f - (304.0f - kGridTop) / (kGridH / 26.0f) + (0.0f - kGridTop) / 28.0f;
    auto v = pitchView(f.fx.settle(), f.notes[0], f.notes[4]);
    CHECK(v.top == Catch::Approx(top));
    // The wheel walks into the notes: the first one (60) is in view, the view does not move.
    for (int i = 0; i < 4; ++i)
        f.wheel(1);
    v = pitchView(f.fx.settle(), f.notes[0], f.notes[4]);
    CHECK(v.top == Catch::Approx(top));
    // On to the next (64), above the view: the view follows, the note a quarter down from the top.
    f.wheel(1);
    v = pitchView(f.fx.settle(), f.notes[1], f.notes[0]);
    CHECK(v.row == Catch::Approx(28.0f));
    CHECK(v.top == Catch::Approx(64.0f + (kGridH / 28.0f - 1.0f) * 0.25f));
}
