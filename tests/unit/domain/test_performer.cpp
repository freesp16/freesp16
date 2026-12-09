// domain::Performer: the physical UI's engine-facing actions — pad notes through the velocity curve, the pad state,
// the transport state machine (PLAY / STOP / REC, pre-count, following the feed), mutes and solos as undoable edits,
// the scene / pattern queue, step entry, pattern length, PATTERN + pad clear and SHIFT + REC's undo of a pass.
// Covers PAD-001/002, SEQ-006/040/044, SCN-011/020/021, A p.23 / p.89.
#include "domain/Performer.h"

#include "deck/base/rt/RealtimeContract.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <vector>

using domain::PadMode;
using domain::Performer;
using domain::TransportState;
using engine::Engine;

namespace
{
void runBlocks(Engine& e, int blocks)
{
    std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, Engine::kOutputs> out {};
    for (int c = 0; c < Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
    std::array<const float*, 2> in {l.data(), r.data()};
    for (int k = 0; k < blocks; ++k)
    {
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e.process(io);
    }
}

struct Rig
{
    std::unique_ptr<Engine> engine = [] {
        auto e = std::make_unique<Engine>();
        e->prepare(engine::EngineConfig {});
        return e;
    }();
    engine::bridge::EngineBridge bridge {*engine};
    edit::CommandBus bus;
    Performer perf {bus, &bridge};
    void settle(int blocks = 4)
    {
        runBlocks(*engine, blocks);
        bridge.collect();
        const auto f = engine->uiFeed();
        perf.observe(f.playing, f.scene, f.pattern, f.blocks);
    }
    const model::Track& track(int s, int t) const
    {
        return bus.project().scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)];
    }
};
} // namespace

TEST_CASE("velocity curves: LINEAR is the identity, HARD is quieter, SOFT louder, FIXED and OFF ignore the hit")
{
    using domain::VelocityCurve;
    CHECK(domain::applyVelocityCurve(0, VelocityCurve::Linear, 100) == 0);
    CHECK(domain::applyVelocityCurve(64, VelocityCurve::Linear, 100) == 64);
    CHECK(domain::applyVelocityCurve(200, VelocityCurve::Linear, 100) == 127);
    CHECK(domain::applyVelocityCurve(64, VelocityCurve::Hard3, 100) < domain::applyVelocityCurve(64, VelocityCurve::Hard1, 100));
    CHECK(domain::applyVelocityCurve(64, VelocityCurve::Hard1, 100) < 64);
    CHECK(domain::applyVelocityCurve(64, VelocityCurve::Soft1, 100) > 64);
    CHECK(domain::applyVelocityCurve(64, VelocityCurve::Soft3, 100) > domain::applyVelocityCurve(64, VelocityCurve::Soft1, 100));
    CHECK(domain::applyVelocityCurve(1, VelocityCurve::Hard3, 100) == 1); // a hit never becomes silent
    CHECK(domain::applyVelocityCurve(127, VelocityCurve::Hard3, 100) == 127);
    CHECK(domain::applyVelocityCurve(10, VelocityCurve::Fixed, 90) == 90);
    CHECK(domain::padVelocity(10, {VelocityCurve::Linear, 100, false}) == 127);
    CHECK(domain::padVelocity(0, {VelocityCurve::Linear, 100, false}) == 0);
}

TEST_CASE("pad state and notes reach the engine's note router")
{
    Rig r;
    r.perf.setPadMode(PadMode::Mute);
    r.perf.setSelected(5);
    r.perf.setShift(true);
    r.settle();
    const auto& ps = r.engine->router().padState();
    CHECK(ps.mode == engine::notes::PadMode::Mute);
    CHECK(ps.selected == 5);
    CHECK(ps.shift);
    r.perf.setShift(false);
    r.perf.setPadMode(PadMode::Play);
    r.settle();
    CHECK_FALSE(r.engine->router().padState().shift);

    r.perf.setFeel({domain::VelocityCurve::Fixed, 77, true});
    CHECK(r.perf.padPress(3, 20) == 77);
    CHECK(r.perf.padPress(-1, 20) == 0);
    CHECK(r.perf.padPress(core::kPads, 20) == 0);
    r.perf.padRelease(3);
    r.settle();
    CHECK(r.bridge.dropped() == 0);

    Performer offline {r.bus, nullptr}; // no engine: nothing is posted, nothing breaks
    CHECK(offline.padPress(0, 100) == 0);
    offline.play();
    CHECK(offline.transport() == TransportState::Playing);
}

TEST_CASE("PLAY / STOP: play, pause, continue, stop, hard stop (SEQ-006)")
{
    Rig r;
    using S = engine::transport::State;
    r.perf.play();
    r.settle();
    CHECK(r.perf.transport() == TransportState::Playing);
    CHECK(r.engine->transport().state() == S::Playing);
    r.perf.play();
    r.settle();
    CHECK(r.perf.transport() == TransportState::Paused);
    CHECK(r.engine->transport().state() == S::Paused);
    r.perf.play();
    r.settle();
    CHECK(r.engine->transport().state() == S::Playing);
    r.perf.stop();
    r.settle();
    CHECK(r.perf.transport() == TransportState::Stopped);
    CHECK(r.engine->transport().state() == S::Stopped);
    r.perf.stop(); // again: the hard stop
    r.settle();
    CHECK(r.perf.transport() == TransportState::Stopped);
}

TEST_CASE("REC arms the recorder; PLAY from stop with REC armed counts in (SEQ-044)")
{
    Rig r;
    r.perf.setPreCountBars(1);
    r.perf.toggleRecArm();
    CHECK(r.perf.recArmed());
    r.perf.play();
    CHECK(r.perf.transport() == TransportState::PreCount);
    r.settle();
    CHECK(r.engine->sequencer().armed());
    CHECK(r.engine->transport().state() == engine::transport::State::PreCount);
    r.perf.play(); // PLAY during the count-in cancels it
    CHECK(r.perf.transport() == TransportState::Stopped);
    r.settle();
    CHECK(r.engine->transport().state() == engine::transport::State::Stopped);
    r.perf.toggleRecArm();
    r.settle();
    CHECK_FALSE(r.engine->sequencer().armed());
}

TEST_CASE("the transport follows a start or stop made elsewhere once the engine settled")
{
    Rig r;
    r.settle(int(Performer::kSettleBlocks) + 1);
    r.bridge.transport(engine::TransportCmd::Play); // e.g. MIDI START
    r.settle(int(Performer::kSettleBlocks));
    CHECK(r.perf.transport() == TransportState::Playing);
    r.bridge.transport(engine::TransportCmd::Stop, 1.0);
    r.settle(int(Performer::kSettleBlocks));
    CHECK(r.perf.transport() == TransportState::Stopped);
}

TEST_CASE("mutes and solos are undoable document edits; SHIFT + pad in MUTE mode mutes the others / unmutes all")
{
    Rig r;
    r.perf.toggleMute(0, 2);
    CHECK(r.track(0, 2).mute);
    CHECK(r.perf.track(0, 2).muted);
    r.perf.toggleSolo(0, 4);
    CHECK(r.track(0, 4).solo);
    CHECK(r.perf.anySolo(0));
    CHECK(r.perf.undo());
    CHECK_FALSE(r.track(0, 4).solo);
    CHECK(r.perf.undo());
    CHECK_FALSE(r.track(0, 2).mute);

    CHECK(r.perf.muteOthers(0, 7));
    for (int t = 0; t < core::kTracks; ++t)
        CHECK(r.track(0, t).mute == (t != 7));
    CHECK(r.perf.muteOthers(0, 7)); // the same again: everything plays
    for (int t = 0; t < core::kTracks; ++t)
        CHECK_FALSE(r.track(0, t).mute);
    CHECK(r.perf.undo()); // one undo step per gesture
    CHECK(r.track(0, 0).mute);
    CHECK_FALSE(r.track(0, 7).mute);
}

TEST_CASE("step entry sets and clears a trigger; PATTERN + pad clears a track's triggers; SHIFT + PATTERN sets the length")
{
    Rig r;
    CHECK(r.perf.setStepTrigger(0, 0, 3, 4, true));
    CHECK_FALSE(r.perf.setStepTrigger(0, 0, 3, 4, true)); // already set: no edit
    CHECK(r.perf.stepTrig(0, 0, 3, 4) == 1);
    CHECK(r.perf.patternContent(0) == 1u);
    CHECK(r.perf.sceneHasContent(0));
    CHECK_FALSE(r.perf.sceneHasContent(1));
    CHECK(r.perf.setStepTrigger(0, 0, 3, 5, true, 3)); // PARAM
    CHECK_FALSE(r.perf.setStepTrigger(0, 0, 3, 5, false)); // a PARAM step stays one
    CHECK(r.perf.setStepTrigger(0, 0, 3, 5, true, 2)); // HALF
    CHECK(r.perf.stepTrig(0, 0, 3, 5) == 2);
    CHECK(r.perf.setStepTrigger(0, 0, 3, 4, false));
    CHECK(r.perf.stepTrig(0, 0, 3, 4) == 0);
    CHECK_FALSE(r.perf.setStepTrigger(0, 0, 3, core::kStepsPerPattern, true));

    CHECK(r.perf.clearTriggers(0, 0, 3));
    CHECK(r.perf.stepTrig(0, 0, 3, 5) == 0);
    CHECK_FALSE(r.perf.clearTriggers(0, 0, 3)); // nothing left: no edit
    CHECK(r.perf.undo());
    CHECK(r.perf.stepTrig(0, 0, 3, 5) == 2);

    CHECK(r.perf.setPatternLength(0, 0, 32));
    CHECK(r.perf.patternLength(0, 0) == 32);
    CHECK(r.perf.stepTrig(0, 0, 3, 16 + 5) == 2); // the new bar repeats the first
    CHECK(r.perf.setPatternLength(0, 0, 2));
    CHECK(r.perf.patternLength(0, 0) == 4); // the panel's minimum (manual A p.83: 4 steps)
    CHECK_FALSE(r.perf.setPatternLength(0, 0, 4)); // already 4: no edit
    CHECK(r.perf.setPatternLength(0, 0, 6));
    CHECK(r.perf.patternLength(0, 0) == 6);
}

TEST_CASE("scene / pattern requests are pending until the engine switched; the current one cancels (SCN-020/021)")
{
    Rig r;
    r.settle();
    CHECK(r.perf.currentPattern() == 0);
    r.perf.requestPattern(0, 3);
    CHECK(r.perf.pendingPattern() == 3);
    CHECK(r.perf.pendingScene() == 0);
    r.perf.requestPattern(0, 0); // the current one again
    CHECK(r.perf.pendingPattern() == -1);
    r.perf.requestPattern(0, 2); // stopped: switches at once
    r.settle();
    CHECK(r.perf.currentPattern() == 2);
    CHECK(r.perf.pendingPattern() == -1);
}

TEST_CASE("SHIFT + REC undoes the last recording pass only")
{
    Rig r;
    r.perf.toggleMute(0, 1);
    CHECK_FALSE(r.perf.undoRecordingPass()); // the last step is not a pass
    r.bus.beginGroup("RECORD");
    r.perf.setStepTrigger(0, 0, 0, 0, true);
    r.perf.setStepTrigger(0, 0, 0, 1, true);
    CHECK_FALSE(r.perf.undo()); // not while the pass is open
    CHECK(r.perf.undoRecordingPass());
    CHECK(r.perf.stepTrig(0, 0, 0, 0) == 0);
    CHECK(r.perf.stepTrig(0, 0, 0, 1) == 0);
    CHECK(r.track(0, 1).mute);
}

TEST_CASE("TAP sets the project tempo from the second tap; NUDGE holds one side")
{
    Rig r;
    CHECK_FALSE(r.perf.tap(1000.0));
    const auto bpm = r.perf.tap(1500.0);
    REQUIRE(bpm);
    CHECK(*bpm == Catch::Approx(120.0));
    CHECK(r.bus.project().settings.tempo == Catch::Approx(120.0));
    r.perf.nudge(+1, true);
    CHECK(r.perf.nudging() == 1);
    r.perf.nudge(-1, false); // the other side's release keeps it
    CHECK(r.perf.nudging() == 1);
    r.perf.nudge(+1, false);
    CHECK(r.perf.nudging() == 0);
}

TEST_CASE("the touch strip's mode is set directly too (XY FX's STRIP): clamped, HOLD cancelled, posted on a change")
{
    Rig r;
    CHECK(r.perf.stripMode() == 0); // PITCH (RIB-001)
    r.perf.toggleStripHold();
    r.perf.strip(40, true);
    r.perf.strip(40, false);
    r.settle();
    CHECK(r.perf.stripHold());
    CHECK(r.perf.stripPosition() == 40); // HOLD keeps the value

    r.perf.setStripMode(3); // USER 2: XY FX plays the strip beside the ribbon's own USER 2 set
    r.settle();
    CHECK(r.perf.stripMode() == 3);
    CHECK(r.engine->ribbon().mode() == engine::mod::RibbonMode::User2);
    CHECK_FALSE(r.perf.stripHold()); // as the MODE key: a change cancels HOLD (RIB-005)
    CHECK_FALSE(r.engine->ribbon().hold());
    CHECK(r.perf.stripPosition() == -1);
    r.perf.strip(5, true);
    r.settle();
    CHECK(r.engine->xyFx().x() == Catch::Approx(5.0f / 127.0f)); // along the diagonal …
    CHECK(r.engine->xyFx().y() == Catch::Approx(5.0f / 127.0f));
    CHECK(r.engine->ribbon().contact()); // … while the ribbon keeps the strip

    r.perf.setStripMode(9); // out of range: USER 2, so not a change
    CHECK(r.perf.stripMode() == 3);
    r.perf.setStripMode(0); // PITCH, the MODE key's next after USER 2
    r.settle();
    CHECK(r.engine->ribbon().mode() == engine::mod::RibbonMode::Pitch);
    CHECK_FALSE(r.engine->xyFx().engaged()); // XY FX let go of the finger still on the strip
    CHECK(r.engine->ribbon().contact());
    r.perf.nextStripMode();
    CHECK(r.perf.stripMode() == 1); // the cycle goes on from there: REPEAT
}

TEST_CASE("a switch queued elsewhere (SCENE MANAGER, MIDI) is adopted as pending from the feed")
{
    Rig r;
    auto settleQueued = [&](int blocks)
    {
        runBlocks(*r.engine, blocks);
        r.bridge.collect();
        const auto f = r.engine->uiFeed();
        r.perf.observe(f.playing, f.scene, f.pattern, f.blocks);
        r.perf.observeQueued(f.pendingScene, f.pendingPattern);
        return f;
    };
    settleQueued(int(Performer::kSettleBlocks) + 1);
    r.bridge.transport(engine::TransportCmd::Play);
    settleQueued(int(Performer::kSettleBlocks));
    // Playing: a request waits for the pattern's end. Posted by someone else, not through the Performer.
    r.bridge.post(engine::bridge::SwitchMsg {engine::bridge::SwitchOp::Request, 0, 5, false, 0.0f});
    const auto f = settleQueued(4);
    REQUIRE(f.pendingPattern == 5);
    CHECK(r.perf.pendingPattern() == 5);
    CHECK(r.perf.pendingScene() == 0);
    // The Performer's own request is not overwritten by a feed that has not seen it yet.
    r.perf.requestPattern(0, 7);
    r.perf.observeQueued(0, 5);
    CHECK(r.perf.pendingPattern() == 7);
}

TEST_CASE("a note track's step key works on the notes, and its grid follows them")
{
    Rig r;
    const auto scope = core::Scope::ofTrack(core::SceneIndex {0}, core::TrackIndex {3});
    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType, scope, 2.0)); // MIDI
    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::MidiNote, scope, 62.0)); // NOTE 1 = D4
    const auto& notes = r.bus.project().scenes[0].patterns[0].notes;
    // The press puts NOTE 1 on the step; the step's cell lights by itself.
    CHECK(r.perf.setStepTrigger(0, 0, 3, 4, true));
    REQUIRE(notes.size() == 1);
    CHECK(notes[0].note == 62);
    CHECK(notes[0].start == 4 * model::kNoteTicksPerStep);
    CHECK(notes[0].length == model::kNoteTicksPerStep);
    CHECK(r.perf.stepTrig(0, 0, 3, 4) == 1);
    CHECK(r.perf.patternContent(0) == 1u);
    CHECK_FALSE(r.perf.setStepTrigger(0, 0, 3, 4, true)); // a note is there already: no edit
    // The release takes the step's notes away; the cell goes dark by itself.
    CHECK(r.perf.setStepTrigger(0, 0, 3, 4, false));
    CHECK(notes.empty());
    CHECK(r.perf.stepTrig(0, 0, 3, 4) == 0);
    CHECK(r.perf.patternContent(0) == 0u);
    // Undo brings the note (and its cell) back as one step.
    CHECK(r.perf.undo());
    REQUIRE(notes.size() == 1);
    CHECK(r.perf.stepTrig(0, 0, 3, 4) == 1);
    // A PARAM cell of the track is the player's own: a lock carrier without a note.
    CHECK(r.perf.setStepTrigger(0, 0, 3, 9, true, 3));
    CHECK(r.perf.stepTrig(0, 0, 3, 9) == 3);
    CHECK(notes.size() == 1);
    CHECK_FALSE(r.perf.setStepTrigger(0, 0, 3, 9, false)); // a PARAM step stays one
}

TEST_CASE("a note track's PATTERN + pad clear takes its notes with its grid; the length repeats the notes")
{
    Rig r;
    const auto scope = core::Scope::ofTrack(core::SceneIndex {0}, core::TrackIndex {3});
    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType, scope, 4.0)); // PLUGIN
    // The track's notes, as a recording leaves them (one command through the bus, so the test can undo past it).
    {
        auto p = std::make_unique<model::Pattern>(r.bus.project().scenes[0].patterns[0]);
        p->notes = {{3, 60, 100, 4 * model::kNoteTicksPerStep, 120}, {3, 64, 100, 4 * model::kNoteTicksPerStep + 30, 60}};
        p->sanitizeNotes();
        p->syncNoteSteps(1u << 3);
        r.bus.execute(edit::makeExchange("NOTE", edit::patternSlot(core::SceneIndex {0}, core::PatternIndex {0}), std::move(p)));
    }
    REQUIRE(r.bus.project().scenes[0].patterns[0].notes.size() == 2);
    CHECK(r.perf.stepTrig(0, 0, 3, 4) == 1);
    // Longer: the notes repeat into the second bar like the cells do.
    CHECK(r.perf.setPatternLength(0, 0, 32));
    const auto& p = r.bus.project().scenes[0].patterns[0];
    REQUIRE(p.notes.size() == 4);
    CHECK(p.notes[2].start == 16 * model::kNoteTicksPerStep + 4 * model::kNoteTicksPerStep);
    CHECK(p.notes[3].start == 16 * model::kNoteTicksPerStep + 4 * model::kNoteTicksPerStep + 30);
    CHECK(r.perf.stepTrig(0, 0, 3, 16 + 4) == 1);
    // Clear: the notes and the cells go together.
    CHECK(r.perf.clearTriggers(0, 0, 3));
    CHECK(p.notes.empty());
    CHECK(r.perf.stepTrig(0, 0, 3, 4) == 0);
    CHECK_FALSE(r.perf.clearTriggers(0, 0, 3));
    CHECK(r.perf.undo());
    REQUIRE(r.bus.project().scenes[0].patterns[0].notes.size() == 4);
}
