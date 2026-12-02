// The model and its reflection table.
#include "model/Reflect.h"

#include <catch_amalgamated.hpp>

#include <set>
#include <string>

TEST_CASE("model: the reflection table covers every struct with unique, stable tags", "[model]")
{
    STATIC_REQUIRE(model::reflectionComplete<model::Project>());
    STATIC_REQUIRE(model::reflectionComplete<model::Track>());
    STATIC_REQUIRE(model::fieldCount<model::Track>() == 28);
    std::set<std::string_view> names;
    model::forEachField<model::Track>([&](const auto& f) { names.insert(f.name); });
    CHECK(names.size() == 28);
    CHECK(names.contains("insertFx"));
    CHECK(model::structName<model::Scene>() == "Scene");
}

TEST_CASE("model: a new project has the manual's defaults", "[model]")
{
    const auto p = model::newProject();
    CHECK(p->settings.tempo == 120.0);
    CHECK(p->scenes[0].tracks[0].type == model::TrackType::Sample);
    CHECK(p->scenes[0].tracks[0].midi.notes[0] == 60);
    CHECK(p->scenes[0].tracks[0].midi.cc1[0].cc == 7);
    CHECK(p->scenes[0].tracks[0].midi.cc2[5].cc == 76);
    CHECK(p->scenes[0].tracks[0].midi.program == 0); // no OFF (plan §9.5)
    CHECK(p->scenes[15].patterns[15].length == 16);
    CHECK(p->scenes[3].patterns[2].cells[15][63].empty());
    CHECK(p->midi.output.channels[15] == 16);
    CHECK_FALSE(p->scenes[0].bpm.has_value());
}

TEST_CASE("model: step locks stay sorted and unique", "[model]")
{
    model::Pattern p;
    p.setLock({3, 1, model::LockSlot::Pitch, 1.0, {}});
    p.setLock({0, 5, model::LockSlot::MidiNote, 64.0, {}});
    p.setLock({3, 1, model::LockSlot::Volume, 90.0, model::LockChange::Glide});
    p.setLock({3, 1, model::LockSlot::Pitch, -2.0, {}}); // replaces
    REQUIRE(p.locks.size() == 3);
    CHECK(p.locks[0].slot == model::LockSlot::MidiNote);
    CHECK(p.locks[1].slot == model::LockSlot::Volume);
    REQUIRE(p.lock(3, 1, model::LockSlot::Pitch) != nullptr);
    CHECK(p.lock(3, 1, model::LockSlot::Pitch)->value == -2.0);
    CHECK(p.lock(3, 2, model::LockSlot::Pitch) == nullptr);
    CHECK(p.clearLock(0, 5, model::LockSlot::MidiNote));
    CHECK_FALSE(p.clearLock(0, 5, model::LockSlot::MidiNote));
    CHECK(p.locks.size() == 2);
}

TEST_CASE("model: pattern notes stay sorted, unique and inside the pattern", "[model][notes]")
{
    model::Pattern p;
    p.notes = {
        {0, 60, 100, 240, 120},
        {0, 62, 80, 0, 60},    // sorts before the first (start 0)
        {0, 60, 100, 240, 120}, // exact duplicate of the first: dropped
        {0, 40, 200, 9999, 120}, // velocity 200 → 127, start 9999 ≥ 7680 → dropped
        {0, 70, 50, 7000, 2000}, // length clipped at the pattern's end (7680)
        {17, 60, 100, 0, 120},  // track 17 → dropped
        {0, 128, 100, 0, 120},  // note 128 → dropped
        {0, 64, 0, 0, 120},     // velocity 0 → dropped
    };
    p.sanitizeNotes();
    REQUIRE(p.notes.size() == 3);
    CHECK(p.notes[0].start == 0);
    CHECK(p.notes[0].note == 62);
    CHECK(p.notes[1].start == 240);
    CHECK(p.notes[1].velocity == 100);
    CHECK(p.notes[2].start == 7000);
    CHECK(p.notes[2].length == model::kMaxNoteTicks - 7000);
    // Sorted order is stable under re-sanitising.
    auto before = p.notes;
    p.sanitizeNotes();
    CHECK(p.notes == before);
}

TEST_CASE("model: a note track's grid follows its notes (syncNoteSteps)", "[model][notes]")
{
    model::Pattern p;
    p.length = 16;
    // Track 2 is a note track, track 5 a sample track with notes of its own (left alone by the sync).
    p.notes = {{2, 60, 100, 0, 120},     // step 0
               {2, 64, 90, 240, 120},    // step 2
               {2, 67, 127, 250, 120},   // step 2 too: a chord; the cell takes the top velocity and the earliest start
               {5, 48, 80, 0, 120}};
    p.sanitizeNotes();
    p.cells[2][4].trig = model::Trig::Full;   // a FULL cell where no note starts: it goes dark
    p.cells[2][6].trig = model::Trig::Half;   // the player's own HALF / PARAM cells stay
    p.cells[2][7].trig = model::Trig::Param;
    p.cells[5][0].trig = model::Trig::Full;   // a sample track: not touched (not in the mask)
    p.syncNoteSteps(1u << 2);
    CHECK(p.cells[2][0].trig == model::Trig::Full);
    CHECK(p.cells[2][0].velocity == 100);
    CHECK(p.cells[2][0].offset == 0);
    CHECK(p.cells[2][2].trig == model::Trig::Full);
    CHECK(p.cells[2][2].velocity == 127); // the chord's top
    CHECK(p.cells[2][2].offset == 0);     // its earliest start (240) is on the grid line
    CHECK(p.cells[2][4].trig == model::Trig::Off);
    CHECK(p.cells[2][6].trig == model::Trig::Half);
    CHECK(p.cells[2][7].trig == model::Trig::Param);
    CHECK(p.cells[5][0].trig == model::Trig::Full);
    CHECK(p.notesStartingAt(2, 2) == 2);
    CHECK(p.notesStartingAt(2, 1) == 0);
    CHECK(p.notesStartingAt(5, 0) == 1);
    // A note between the grid lines carries its place into the cell's offset (1/24 step units).
    p.notes.push_back({2, 55, 80, 480 + 10, 120}); // step 4, 10 ticks late
    p.sanitizeNotes();
    p.syncNoteSteps(1u << 2);
    CHECK(p.cells[2][4].trig == model::Trig::Full);
    CHECK(p.cells[2][4].offset == 2); // 10 ticks = 2 / 24 step
    // Idempotent: a second sync changes nothing.
    const auto cells = p.cells;
    p.syncNoteSteps(1u << 2);
    CHECK(p.cells == cells);
}

TEST_CASE("model: the scene's note-track mask", "[model]")
{
    auto s = model::Scene {};
    s.tracks[0].type = model::TrackType::Midi;
    s.tracks[3].type = model::TrackType::Plugin;
    s.tracks[15].type = model::TrackType::As1;
    CHECK(s.noteTrackMask() == ((1u << 0) | (1u << 3) | (1u << 15)));
    CHECK(s.trackIsNote(3));
    CHECK_FALSE(s.trackIsNote(1));
    CHECK_FALSE(s.trackIsNote(-1));
    CHECK_FALSE(s.trackIsNote(16));
}
