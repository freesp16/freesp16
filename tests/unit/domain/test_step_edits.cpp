// domain/StepEdits: SHIFT rotates one track's cells inside its area with the locks travelling, consecutive detents are
// one undo step; CLEAR TRIGGERS drops cells and their locks; QUANTIZE zeroes offsets (cell and lock); STEP entry
// toggles. Every edit undoes to the exact pattern.
#include "domain/NoteEdits.h"
#include "domain/StepEdits.h"
#include "domain/Performer.h"

#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "params/Params.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

namespace
{
model::Pattern& pat(edit::CommandBus& bus)
{
    return const_cast<model::Project&>(bus.project()).scenes[1].patterns[2];
}
model::StepCell full(int velocity = 127)
{
    model::StepCell c;
    c.trig = model::Trig::Full;
    c.velocity = static_cast<std::uint8_t>(velocity);
    return c;
}
constexpr domain::TrackPattern kAt {1, 2, 5};
} // namespace

TEST_CASE("domain: shift ranges follow SHIFT AREA and the pattern length (SEQ-036)", "[domain]")
{
    CHECK(domain::shiftRange(64, -1).count == 64);
    CHECK(domain::shiftRange(40, 1).first == 16);
    CHECK(domain::shiftRange(40, 2).count == 8);
    CHECK(domain::shiftRange(16, 2).count == 0);
    CHECK(domain::barSteps(1, 0x3) == (std::uint64_t {0x3} << 16));
}

TEST_CASE("domain: SHIFT rotates the track's cells and locks, detents coalesce, undo is exact", "[domain]")
{
    edit::CommandBus bus;
    double now = 0;
    bus.setClock([&] { return now; });
    pat(bus).length = 32;
    pat(bus).cells[5][0] = full(10);
    pat(bus).cells[5][15] = full(20);
    pat(bus).cells[6][0] = full(30); // another track: untouched
    pat(bus).setLock({0, 5, model::LockSlot::Pitch, 3.0, {}});
    pat(bus).setLock({0, 6, model::LockSlot::Pitch, 4.0, {}});
    const auto before = pat(bus);

    REQUIRE(domain::shiftSteps(bus, kAt, 0, 1)); // BAR 1: steps 0–15
    now = 50;
    REQUIRE(domain::shiftSteps(bus, kAt, 0, 1));
    const auto& p = bus.project().scenes[1].patterns[2];
    CHECK(p.cells[5][2].velocity == 10);
    CHECK(p.cells[5][1].velocity == 20); // 15 wrapped to 0, then 1
    CHECK(p.cells[6][0].velocity == 30);
    REQUIRE(p.lock(2, 5, model::LockSlot::Pitch) != nullptr);
    CHECK(p.lock(0, 5, model::LockSlot::Pitch) == nullptr);
    CHECK(p.lock(0, 6, model::LockSlot::Pitch) != nullptr);
    CHECK(std::is_sorted(p.locks.begin(), p.locks.end(), model::StepLock::before));
    CHECK(bus.history().undoDepth() == 1);
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[1].patterns[2] == before);

    // ALL: the whole 32 steps; a bar past the end does nothing.
    REQUIRE(domain::shiftSteps(bus, kAt, -1, -1));
    CHECK(bus.project().scenes[1].patterns[2].cells[5][31].velocity == 10);
    CHECK_FALSE(domain::shiftSteps(bus, kAt, 3, 1));
}

TEST_CASE("domain: CLEAR TRIGGERS and QUANTIZE on masked steps, one undo step each", "[domain]")
{
    edit::CommandBus bus;
    auto c = full();
    c.offset = 7;
    pat(bus).cells[5][16] = c;
    pat(bus).cells[5][17] = full();
    pat(bus).cells[5][18] = full();
    pat(bus).setLock({17, 5, model::LockSlot::Offset, -5.0, {}});
    pat(bus).setLock({18, 5, model::LockSlot::Volume, 9.0, {}});
    const auto before = pat(bus);

    CHECK(domain::countTriggers(pat(bus), 5, domain::barSteps(1, 0xFFFF)) == 3);
    CHECK(domain::quantizeOffsets(bus, kAt, domain::barSteps(1, 0b111)) == 2);
    CHECK(bus.project().scenes[1].patterns[2].cells[5][16].offset == 0);
    CHECK(bus.project().scenes[1].patterns[2].lock(17, 5, model::LockSlot::Offset) == nullptr);
    CHECK(domain::quantizeOffsets(bus, kAt, domain::barSteps(1, 0b111)) == 0); // nothing left: no command

    CHECK(domain::clearTriggers(bus, kAt, domain::barSteps(1, 0b110)) == 2);
    const auto& p = bus.project().scenes[1].patterns[2];
    CHECK(p.cells[5][17].empty());
    CHECK(p.lock(18, 5, model::LockSlot::Volume) == nullptr);
    CHECK_FALSE(p.cells[5][16].empty());
    CHECK(bus.history().undoDepth() == 2);
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[1].patterns[2] == before);
}

TEST_CASE("domain: MOTION clears a step's lock, a lane, or every lane of the track", "[domain]")
{
    edit::CommandBus bus;
    pat(bus).length = 32;
    pat(bus).setLock({3, 5, model::LockSlot::Volume, 1.0, {}});
    pat(bus).setLock({9, 5, model::LockSlot::Volume, 2.0, {}});
    pat(bus).setLock({9, 5, model::LockSlot::Offset, 4.0, {}});
    pat(bus).setLock({40, 5, model::LockSlot::Pan, 4.0, {}}); // beyond the length: not a lane
    pat(bus).setLock({9, 6, model::LockSlot::Volume, 3.0, {}}); // another track
    const auto before = pat(bus);

    std::uint64_t steps = 0;
    const auto lanes = domain::lockedSlots(pat(bus), 5, &steps);
    CHECK(lanes == ((std::uint64_t {1} << static_cast<int>(model::LockSlot::Volume))
                    | (std::uint64_t {1} << static_cast<int>(model::LockSlot::Offset))));
    CHECK(steps == ((std::uint64_t {1} << 3) | (std::uint64_t {1} << 9)));

    const int volume = static_cast<int>(model::LockSlot::Volume);
    CHECK(domain::clearLocks(bus, kAt, volume, 3) == 1);
    CHECK(bus.project().scenes[1].patterns[2].lock(3, 5, model::LockSlot::Volume) == nullptr);
    CHECK(domain::clearLocks(bus, kAt, volume, 3) == 0); // nothing there: no command
    CHECK(domain::clearLocks(bus, kAt, volume) == 1);
    CHECK(domain::clearAllLocks(bus, kAt) == 2);
    CHECK(bus.project().scenes[1].patterns[2].lock(9, 6, model::LockSlot::Volume) != nullptr);
    CHECK(bus.history().undoDepth() == 3);
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[1].patterns[2] == before);
}

<<<<<<< HEAD
TEST_CASE("TRACK LENGTH: 1–64 per track, the pattern's length follows the pattern, undoable, non-destructive")
{
    edit::CommandBus bus;
    const domain::TrackPattern at {0, 0, 4};
    domain::Performer perf(bus, nullptr);
    perf.setStepTrigger(0, 0, 4, 10, true);
    CHECK(domain::setTrackLength(bus, at, 3));
    CHECK(bus.project().scenes[0].patterns[0].trackLength[4] == 3);
    CHECK(bus.project().scenes[0].patterns[0].trackSteps(4) == 3);
    CHECK_FALSE(domain::setTrackLength(bus, at, 3));
    CHECK(bus.project().scenes[0].patterns[0].cells[4][10].trig == model::Trig::Full); // kept past the length
    CHECK(domain::setTrackLength(bus, at, 16)); // the pattern's 16: follows the pattern
    CHECK(bus.project().scenes[0].patterns[0].trackLength[4] == 0);
    CHECK(domain::setTrackLength(bus, at, 70));
    CHECK(bus.project().scenes[0].patterns[0].trackSteps(4) == 64);
    CHECK(bus.undo()); // a run of TRACK LENGTH edits (the rotary's detents) is one undo step
    CHECK(bus.project().scenes[0].patterns[0].trackLength[4] == 0);
    CHECK(bus.project().scenes[0].patterns[0].trackSteps(4) == 16);
=======
namespace
{
// A note track (MIDI) at scene 1, track 5, with notes on steps 0, 4 (two, a chord) and 6.
void makeNoteTrack(edit::CommandBus& bus)
{
    const auto scope = base::Scope::ofTrack(base::SceneIndex {1}, base::TrackIndex {5});
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType, scope, 2.0));
    auto& p = pat(bus);
    p.length = 16;
    p.notes = {{5, 60, 100, 0, 120}, {5, 64, 90, 4 * 120 + 15, 120}, {5, 67, 110, 4 * 120, 60}, {5, 62, 100, 6 * 120, 120}};
    p.sanitizeNotes();
    p.syncNoteSteps(1u << 5);
}
} // namespace

TEST_CASE("domain: a note track's SHIFT moves its notes with its cells, its CLEAR takes them too", "[domain][notes]")
{
    edit::CommandBus bus;
    makeNoteTrack(bus);
    CHECK(pat(bus).cells[5][0].trig == model::Trig::Full);
    CHECK(pat(bus).cells[5][4].trig == model::Trig::Full);
    // SHIFT inside bar 1 by one step: the notes rotate with the grid, keeping their place inside the step.
    CHECK(domain::shiftSteps(bus, kAt, 0, 1));
    const auto& notes = pat(bus).notes;
    REQUIRE(notes.size() == 4);
    CHECK(notes[0].start == 1 * 120);                 // 60 from step 0 → step 1
    CHECK(notes[1].start == 5 * 120);                 // 67 from step 4 → step 5 (on the line)
    CHECK(notes[2].start == 5 * 120 + 15);            // 64 from step 4 (+15) → step 5 (+15)
    CHECK(notes[3].start == 7 * 120);                 // 62 from step 6 → step 7
    CHECK(pat(bus).cells[5][0].trig == model::Trig::Off);
    CHECK(pat(bus).cells[5][1].trig == model::Trig::Full);
    CHECK(pat(bus).cells[5][5].trig == model::Trig::Full);
    CHECK(pat(bus).cells[5][5].offset == 0);          // the chord's earliest start (67) is on the line
    CHECK(pat(bus).cells[5][7].trig == model::Trig::Full);
    CHECK(bus.undo());
    REQUIRE(pat(bus).notes.size() == 4);
    CHECK(pat(bus).notes[0].start == 0);
    CHECK(pat(bus).cells[5][4].trig == model::Trig::Full);
    // CLEAR TRIGGERS of the steps 4…7: the notes there go with the cells, the others stay.
    CHECK(domain::clearTriggers(bus, kAt, 0xF0) == 2);
    REQUIRE(pat(bus).notes.size() == 1);
    CHECK(pat(bus).notes[0].start == 0);
    CHECK(pat(bus).cells[5][4].trig == model::Trig::Off);
    CHECK(pat(bus).cells[5][6].trig == model::Trig::Off);
    CHECK(pat(bus).cells[5][0].trig == model::Trig::Full);
    CHECK(bus.undo());
    REQUIRE(pat(bus).notes.size() == 4);
}

TEST_CASE("domain: a note track's step key (stepNote) puts NOTE 1 on an empty step and takes a full one's notes",
          "[domain][notes]")
{
    edit::CommandBus bus;
    makeNoteTrack(bus);
    const auto scope = base::Scope::ofTrack(base::SceneIndex {1}, base::TrackIndex {5});
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::MidiNote, scope, 55.0)); // NOTE 1 = G3
    CHECK(domain::noteOneOf(bus.project(), 1, 5) == 55);
    CHECK(domain::noteOneOf(bus.project(), 1, 4) == 60); // a sample track: the default
    // An empty step gets NOTE 1.
    CHECK(domain::stepNote(bus, kAt, 9));
    REQUIRE(pat(bus).notes.size() == 5);
    CHECK(pat(bus).notes.back().note == 55);
    CHECK(pat(bus).notes.back().start == 9 * 120);
    CHECK(pat(bus).cells[5][9].trig == model::Trig::Full);
    // A step with notes loses them all (the chord of step 4).
    CHECK(domain::stepNote(bus, kAt, 4));
    REQUIRE(pat(bus).notes.size() == 3);
    CHECK(pat(bus).cells[5][4].trig == model::Trig::Off);
    CHECK(pat(bus).cells[5][6].trig == model::Trig::Full);
    CHECK(bus.undo());
    REQUIRE(pat(bus).notes.size() == 5);
    // A PARAM cell of a note track is the player's own: the note joins it and the cell becomes the note's FULL cell.
    pat(bus).cells[5][12].trig = model::Trig::Param;
    CHECK(domain::stepNote(bus, kAt, 12));
    CHECK(pat(bus).cells[5][12].trig == model::Trig::Full);
    CHECK_FALSE(domain::stepNote(bus, kAt, base::kStepsPerPattern));
>>>>>>> 88adafc5 (A note track's grid follows its notes: one source of truth for MIDI / AS-1 / PLUGIN)
}
