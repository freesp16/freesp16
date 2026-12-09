// domain::Recorder: the engine's recorded hits and erased steps written into the pattern, one recording pass = one
// undo step labelled RECORD (EDT-U3), closed by STOP or REC off; end to end through a real engine (SEQ-013/041/046).
#include "domain/Recorder.h"

#include "deck/base/rt/RealtimeContract.h"
#include "domain/Performer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

namespace
{
engine::EngineEvent hit(int track, int step, int velocity, int offset = 0)
{
    engine::EngineEvent e;
    e.kind = engine::EngineEvent::Kind::RecordedHit;
    e.track = static_cast<std::uint8_t>(track);
    e.step = static_cast<std::uint8_t>(step);
    e.value = static_cast<std::int16_t>(velocity);
    e.offset24 = static_cast<std::int8_t>(offset);
    return e;
}

const model::StepCell& cell(const edit::CommandBus& bus, int s, int p, int t, int step)
{
    return bus.project().scenes[static_cast<std::size_t>(s)].patterns[static_cast<std::size_t>(p)]
        .cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(step)];
}
} // namespace

TEST_CASE("recorded hits and erased steps land in the pattern; a pass is one undo step")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    domain::Performer perf(bus, nullptr);
    CHECK(rec.onEvent(hit(2, 4, 90, 30), 1, 3));
    CHECK(rec.passOpen());
    CHECK(rec.onEvent(hit(2, 8, 0), 1, 3));
    CHECK(cell(bus, 1, 3, 2, 4).trig == model::Trig::Full);
    CHECK(cell(bus, 1, 3, 2, 4).velocity == 90);
    CHECK(cell(bus, 1, 3, 2, 4).offset == 23); // clamped to the cell's range
    CHECK(cell(bus, 1, 3, 2, 8).velocity == 1);
    engine::EngineEvent erase;
    erase.kind = engine::EngineEvent::Kind::ErasedStep;
    erase.track = 2;
    erase.step = 4;
    CHECK(rec.onEvent(erase, 1, 3));
    CHECK(cell(bus, 1, 3, 2, 4).trig == model::Trig::Off);
    engine::EngineEvent other;
    other.kind = engine::EngineEvent::Kind::SwitchDone;
    CHECK_FALSE(rec.onEvent(other, 1, 3));

    rec.update(true, true);
    CHECK(rec.passOpen());
    rec.update(true, false); // STOP ends the pass
    CHECK_FALSE(rec.passOpen());
    CHECK(bus.undoLabel() == "RECORD");
    CHECK(perf.undoRecordingPass()); // SHIFT + REC
    CHECK(cell(bus, 1, 3, 2, 8).trig == model::Trig::Off);
    CHECK(rec.recorded() == 2);
    CHECK(rec.erased() == 1);
}

TEST_CASE("a pitched hit on a sample track locks PITCH to what was heard (SEQ-041)")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::PlaybackPitch,
                                                 core::Scope::ofTrack(core::SceneIndex {0}, core::TrackIndex {0}), 2.0));
    auto e = hit(0, 0, 100);
    e.pitched = true;
    e.semitones = 5;
    rec.onEvent(e, 0, 0);
    const auto* lock = bus.project().scenes[0].patterns[0].lock(0, 0, model::LockSlot::Pitch);
    REQUIRE(lock != nullptr);
    CHECK(lock->value == Catch::Approx(7.0));
}

TEST_CASE("a SLICE pad's hit locks SLICE to the slice it played; a hit that played none locks nothing")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    auto e = hit(0, 4, 100);
    e.slice = 5;
    CHECK(rec.onEvent(e, 0, 0));
    CHECK(cell(bus, 0, 0, 0, 4).trig == model::Trig::Full);
    const auto& pattern = bus.project().scenes[0].patterns[0];
    const auto* lock = pattern.lock(4, 0, model::LockSlot::Slice);
    REQUIRE(lock != nullptr);
    CHECK(lock->value == 5.0);
    CHECK(pattern.lock(4, 0, model::LockSlot::Pitch) == nullptr); // the pad was not pitched
    CHECK(pattern.notes.empty());
    // A PLAY pad's hit (the sample from its start), a SCALE pad's (its pitch only): no SLICE lock.
    CHECK(rec.onEvent(hit(0, 6, 100), 0, 0));
    e = hit(0, 8, 100);
    e.pitched = true;
    e.semitones = 3;
    CHECK(rec.onEvent(e, 0, 0));
    CHECK(pattern.cells[0][6].trig == model::Trig::Full);
    CHECK(pattern.cells[0][8].trig == model::Trig::Full);
    CHECK(pattern.lock(6, 0, model::LockSlot::Slice) == nullptr);
    CHECK(pattern.lock(8, 0, model::LockSlot::Slice) == nullptr);
    CHECK(pattern.lock(4, 0, model::LockSlot::Slice)->value == 5.0); // the others leave it
    // Out of the slice range (0–63) the lock clamps.
    e = hit(0, 10, 100);
    e.slice = 99;
    CHECK(rec.onEvent(e, 0, 0));
    REQUIRE(pattern.lock(10, 0, model::LockSlot::Slice) != nullptr);
    CHECK(pattern.lock(10, 0, model::LockSlot::Slice)->value == 63.0);
}

TEST_CASE("a pitched hit on a MIDI track writes nothing: its note (next) carries the pitch, the step stays clean")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    const auto scope = core::Scope::ofTrack(core::SceneIndex {0}, core::TrackIndex {1});
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType, scope, 2.0)); // MIDI
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::MidiNote, scope, 60.0));
    auto e = hit(1, 3, 100);
    e.pitched = true;
    e.semitones = 7;
    CHECK_FALSE(rec.onEvent(e, 0, 0));
    const auto& pattern = bus.project().scenes[0].patterns[0];
    CHECK(pattern.cells[1][3].trig == model::Trig::Off);
    CHECK(pattern.lock(3, 1, model::LockSlot::MidiNote) == nullptr); // no lock: the step looks hand-entered
    CHECK(pattern.notes.empty());
}

namespace
{
struct LiveRig
{
    std::unique_ptr<engine::Engine> eng = [] {
        auto e = std::make_unique<engine::Engine>();
        e->prepare(engine::EngineConfig {});
        return e;
    }();
    engine::bridge::EngineBridge bridge {*eng};
    edit::CommandBus bus;
    domain::Performer perf {bus, &bridge};
    domain::Recorder rec {bus};
    std::vector<std::vector<float>> bufs = std::vector<std::vector<float>>(
        engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));

    void run(int blocks)
    {
        std::array<float*, engine::Engine::kOutputs> out {};
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        for (int k = 0; k < blocks; ++k)
        {
            engine::AudioIO io;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            base::rt::ScopedRealtimeThread rt;
            eng->process(io);
        }
        bridge.collect();
        const auto f = eng->uiFeed();
        perf.observe(f.playing, f.scene, f.pattern, f.blocks);
        engine::EngineEvent e;
        while (eng->events().pop(e))
            rec.onEvent(e, perf.currentScene(), perf.currentPattern());
        rec.update(perf.recArmed(), perf.transport() != domain::TransportState::Stopped);
    }
};
} // namespace

TEST_CASE("PAD STARTS SEQ: the first hit while stopped and armed starts the transport and lands on step 1 (SEQ-047)")
{
    LiveRig r;
    r.eng->sequencer().setPadStartsSequence(true); // the project setting (ParamApply), set before the first block
    r.perf.toggleRecArm();
    r.run(2);
    REQUIRE_FALSE(r.eng->transport().playing());
    r.perf.padPress(3, 100);
    r.run(2);
    CHECK(r.eng->transport().playing());
    r.perf.padRelease(3);
    r.run(static_cast<int>(domain::Performer::kSettleBlocks)); // the performer adopts the start made by the engine
    CHECK(r.perf.transport() == domain::TransportState::Playing);
    CHECK(r.rec.recorded() == 1);
    CHECK(cell(r.bus, 0, 0, 3, 0).trig == model::Trig::Full);
    r.perf.stop();
    r.run(1);
    CHECK_FALSE(r.rec.passOpen());
}

TEST_CASE("end to end: REC armed + PLAY, a pad hit is recorded into the current pattern")
{
    auto eng = std::make_unique<engine::Engine>();
    eng->prepare(engine::EngineConfig {});
    engine::bridge::EngineBridge bridge(*eng);
    edit::CommandBus bus;
    domain::Performer perf(bus, &bridge);
    domain::Recorder rec(bus);
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    const auto run = [&](int blocks) {
        for (int k = 0; k < blocks; ++k)
        {
            engine::AudioIO io;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            base::rt::ScopedRealtimeThread rt;
            eng->process(io);
        }
        bridge.collect();
        const auto f = eng->uiFeed();
        perf.observe(f.playing, f.scene, f.pattern, f.blocks);
        engine::EngineEvent e;
        while (eng->events().pop(e))
            rec.onEvent(e, perf.currentScene(), perf.currentPattern());
        rec.update(perf.recArmed(), perf.transport() != domain::TransportState::Stopped);
    };
    perf.toggleRecArm();
    perf.play();
    run(8);
    REQUIRE(eng->transport().playing());
    perf.padPress(6, 100);
    run(2);
    perf.padRelease(6);
    run(2);
    CHECK(rec.recorded() == 2); // the note ("as played") and its step approximation — two events now
    int found = 0;
    for (int s = 0; s < core::kStepsPerPattern; ++s)
        found += cell(bus, 0, 0, 6, s).trig == model::Trig::Full ? 1 : 0;
    CHECK(found == 1);
    perf.stop();
    run(1);
    CHECK_FALSE(rec.passOpen());
    CHECK(bus.undoLabel() == "RECORD");
}

namespace
{
engine::EngineEvent recordedNote(int track, int note, int velocity, int start, int length)
{
    engine::EngineEvent e;
    e.kind = engine::EngineEvent::Kind::RecordedNote;
    e.track = static_cast<std::uint8_t>(track);
    e.value = static_cast<std::int16_t>(velocity);
    e.note = static_cast<std::uint8_t>(note);
    e.noteStart = static_cast<std::uint16_t>(start);
    e.noteLength = static_cast<std::uint16_t>(length);
    return e;
}
} // namespace

TEST_CASE("a recorded note of a note track brings its step's trigger with it; the grid follows the notes")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    const auto scope = core::Scope::ofTrack(core::SceneIndex {0}, core::TrackIndex {1});
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType, scope, 2.0)); // MIDI
    const auto& pattern = bus.project().scenes[0].patterns[0];
    // A note 10 ticks into step 4: the cell of step 4 lights with the note's velocity and its offset.
    CHECK(rec.onEvent(recordedNote(1, 64, 90, 4 * 120 + 10, 240), 0, 0));
    REQUIRE(pattern.notes.size() == 1);
    CHECK(pattern.notes[0].note == 64);
    CHECK(pattern.notes[0].start == 490);
    CHECK(pattern.cells[1][4].trig == model::Trig::Full);
    CHECK(pattern.cells[1][4].velocity == 90);
    CHECK(pattern.cells[1][4].offset == 2); // 10 ticks = 2/24 step
    // A second note of the same step (a chord): one cell, the top velocity.
    CHECK(rec.onEvent(recordedNote(1, 67, 120, 4 * 120, 120), 0, 0));
    REQUIRE(pattern.notes.size() == 2);
    CHECK(pattern.cells[1][4].velocity == 120);
    CHECK(pattern.cells[1][4].offset == 0); // the chord's earliest start is on the grid line
    // Overdub: the same pitch within a 1/32 (60 ticks) of the recorded one replaces it where it stood: still one 64.
    CHECK(rec.onEvent(recordedNote(1, 64, 100, 4 * 120 + 50, 120), 0, 0));
    REQUIRE(pattern.notes.size() == 2);
    CHECK(pattern.cells[1][4].trig == model::Trig::Full); // both notes still start in step 4
    CHECK(pattern.cells[1][6].trig == model::Trig::Off);
    // The same pitch a whole step later is a new note: step 6 lights with it.
    CHECK(rec.onEvent(recordedNote(1, 67, 100, 6 * 120, 120), 0, 0));
    REQUIRE(pattern.notes.size() == 3); // 64 and 67 in step 4, 67 in step 6
    CHECK(pattern.cells[1][4].trig == model::Trig::Full);
    CHECK(pattern.cells[1][6].trig == model::Trig::Full);
    // Erasing step 4 takes its notes with it (the whole step): the cell goes dark, step 6 keeps its note.
    auto erase = engine::EngineEvent {};
    erase.kind = engine::EngineEvent::Kind::ErasedStep;
    erase.track = 1;
    erase.step = 4;
    CHECK(rec.onEvent(erase, 0, 0));
    CHECK(pattern.cells[1][4].trig == model::Trig::Off);
    CHECK(pattern.cells[1][6].trig == model::Trig::Full);
    REQUIRE(pattern.notes.size() == 1);
    CHECK(pattern.notes[0].note == 67);
    // The whole pass is one undo step.
    rec.update(true, false);
    CHECK(bus.undoLabel() == "RECORD");
    CHECK(bus.undo());
    CHECK(pattern.notes.empty());
    CHECK(pattern.cells[1][4].trig == model::Trig::Off);
    CHECK(pattern.cells[1][6].trig == model::Trig::Off);
}

TEST_CASE("a recorded hit of a note track writes no cell of its own: its note does")
{
    edit::CommandBus bus;
    domain::Recorder rec(bus);
    const auto scope = core::Scope::ofTrack(core::SceneIndex {0}, core::TrackIndex {1});
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType, scope, 2.0)); // MIDI
    const auto& pattern = bus.project().scenes[0].patterns[0];
    // The hit comes first (the engine pushes RecordedHit, then RecordedNote): it writes no cell (false: nothing of
    // the grid was written), whatever its quantised offset.
    auto h = hit(1, 7, 100, 6);
    CHECK_FALSE(rec.onEvent(h, 0, 0));
    CHECK(pattern.cells[1][7].trig == model::Trig::Off);
    CHECK(pattern.notes.empty());
    // A pitched hit (a SCALE pad) writes nothing either: its note carries the pitch, the step stays clean.
    h.pitched = true;
    h.semitones = 5;
    CHECK_FALSE(rec.onEvent(h, 0, 0));
    CHECK(pattern.lock(7, 1, model::LockSlot::MidiNote) == nullptr);
    CHECK(pattern.cells[1][7].trig == model::Trig::Off); // still no cell: the note is next
    // Then its note: the cell follows.
    CHECK(rec.onEvent(recordedNote(1, 60, 100, 7 * 120 + 12, 120), 0, 0));
    CHECK(pattern.cells[1][7].trig == model::Trig::Full);
    CHECK(pattern.cells[1][7].offset == 2); // from the note's own start, not the hit's quantised offset (6)
}

TEST_CASE("end to end: REC + PLAY on a clean MIDI track, the pads record notes from the very first pass")
{
    LiveRig r;
    // The track's type the way the app installs it: a scene image, so the engine and the bus agree.
    {
        engine::scene::SceneImage im;
        im.tracks[6].type = model::TrackType::Midi;
        r.eng->installScene(im);
    }
    const auto scope = core::Scope::ofTrack(core::SceneIndex {0}, core::TrackIndex {6});
    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType, scope, 2.0)); // MIDI (the model too)
    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::MidiNote, scope, 60.0));
    r.perf.setPadMode(domain::PadMode::Scale); // the pads play the selected track
    r.perf.setSelected(6);
    r.perf.toggleRecArm();
    r.perf.play();
    r.run(16); // the pre-count runs and completes
    REQUIRE(r.eng->transport().playing());
    r.perf.padPress(6, 100);
    r.run(2);
    r.perf.padRelease(6);
    r.run(2);
    const auto& pattern = r.bus.project().scenes[0].patterns[0];
    REQUIRE(pattern.notes.size() == 1); // the pad's note is in the roll
    CHECK(pattern.notes[0].track == 6);
    CHECK(pattern.cells[6][pattern.notes[0].start / model::kNoteTicksPerStep].trig == model::Trig::Full);
    // And the very next pass keeps recording.
    r.perf.padPress(6, 90);
    r.run(2);
    r.perf.padRelease(6);
    r.run(2);
    CHECK(pattern.notes.size() >= 1);
    r.perf.stop();
    r.run(1);
}

TEST_CASE("end to end: REC + PLAY in SLICE pad mode, each pad's trigger replays its own slice")
{
    LiveRig r;
    {
        engine::scene::SceneImage im;
        r.eng->installScene(im); // a sample track the way the app installs it (no notes of its own)
    }
    r.perf.setPadMode(domain::PadMode::Slice);
    r.perf.setSelected(6); // the pads play track 7's slices
    r.perf.toggleRecArm();
    r.perf.play();
    r.run(16); // the pre-count runs and completes
    REQUIRE(r.eng->transport().playing());
    r.perf.padPress(3, 100);
    r.run(2);
    r.perf.padRelease(3);
    r.run(64); // more than a step at 120 BPM (43 blocks): the next pad lands on another step
    r.perf.padPress(9, 100);
    r.run(2);
    r.perf.padRelease(9);
    r.run(2);
    const auto& pattern = r.bus.project().scenes[0].patterns[0];
    std::vector<int> steps; // the recorded steps in the grid's order
    for (int s = 0; s < core::kStepsPerPattern; ++s)
        if (pattern.cells[6][static_cast<std::size_t>(s)].trig == model::Trig::Full)
            steps.push_back(s);
    REQUIRE(steps.size() == 2);
    const auto sliceOf = [&pattern](int step) {
        const auto* l = pattern.lock(step, 6, model::LockSlot::Slice);
        return l == nullptr ? -1 : static_cast<int>(std::lround(l->value));
    };
    CHECK(sliceOf(steps[0]) == 3);
    CHECK(sliceOf(steps[1]) == 9);
    // The pads' lamps follow (Performer::stepPad): in SLICE mode a step's pad is the one its slice plays from.
    CHECK(r.perf.stepPad(0, 0, 6, steps[0], domain::PadMode::Slice) == 3);
    CHECK(r.perf.stepPad(0, 0, 6, steps[1], domain::PadMode::Slice) == 9);
    CHECK(r.rec.recorded() == 2);
    CHECK(pattern.notes.empty());
    r.perf.stop();
    r.run(1);
    CHECK_FALSE(r.rec.passOpen());
    // The pass is one undo step: both triggers and their slices go together.
    CHECK(r.bus.undoLabel() == "RECORD");
    REQUIRE(r.bus.undo());
    for (const int s : steps)
    {
        CHECK(pattern.cells[6][static_cast<std::size_t>(s)].trig == model::Trig::Off);
        CHECK(pattern.lock(s, 6, model::LockSlot::Slice) == nullptr);
    }
}
