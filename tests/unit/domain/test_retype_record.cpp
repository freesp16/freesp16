// The retyped MIDI track: a track that BECOMES Midi while the app runs records its pads from the first pass —
// through the real sync path (EngineSync applies the type change to the engine) and the real pad path (a LiveNote
// posted the way the panel's trigger sink does, resolved by the engine's pad mode and selected track).
#include "domain/EngineSync.h"
#include "domain/PadTriggers.h"
#include "domain/Performer.h"
#include "domain/Recorder.h"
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

namespace
{
struct Rig
{
    engine::Engine engine;
    engine::bridge::EngineBridge bridge {engine};
    edit::CommandBus bus;
    domain::EngineSync sync {bridge, engine.fx()};
    domain::PadTriggers triggers {bridge};
    domain::Performer perf {bus, &bridge};
    domain::Recorder rec {bus};
    std::vector<std::vector<float>> bufs;
    std::array<float*, engine::Engine::kOutputs> out {};

    Rig()
    {
        engine.prepare(engine::EngineConfig {});
        auto& sc = const_cast<model::Project&>(bus.project()).scenes[0];
        sc.tracks[0].playback.sample = "sine"; // a sample track as the user starts from
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { sync.apply(c, p); });
        sync.installProject(bus.project());
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
        {
            bufs.emplace_back(engine::kBlockFrames);
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        }
    }

    void run(int blocks)
    {
        for (int k = 0; k < blocks; ++k)
        {
            engine::AudioIO io;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            base::rt::ScopedRealtimeThread rt;
            engine.process(io);
        }
        bridge.collect();
        const auto f = engine.uiFeed();
        perf.observe(f.playing, f.scene, f.pattern, f.blocks);
        engine::EngineEvent e;
        while (engine.events().pop(e))
            rec.onEvent(e, perf.currentScene(), perf.currentPattern());
        rec.update(perf.recArmed(), perf.transport() != domain::TransportState::Stopped);
    }

    void setType(int track, double type)
    {
        const auto scope = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {track});
        bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType, scope, type));
    }

    int notes() const { return static_cast<int>(bus.project().scenes[0].patterns[0].notes.size()); }
};
} // namespace

TEST_CASE("a track retyped to Midi records its pads from the first pass")
{
    Rig r;
    r.run(2);

    // The user's flow: REC + PLAY, the track becomes Midi, pads are hit — everything records at once.
    r.perf.toggleRecArm();
    r.perf.play();
    r.setType(0, 2.0); // MIDI
    r.run(4);
    REQUIRE(r.bus.project().scenes[0].tracks[0].type == model::TrackType::Midi);

    r.perf.setPadMode(domain::PadMode::Scale);
    r.perf.setSelected(0);
    r.run(2);
    r.triggers.padHit(base::PadIndex {0}, 100, 0); // the panel's fast path: a raw pad hit, the engine resolves it
    r.run(2);
    r.triggers.padRelease(base::PadIndex {0}, 0);
    r.run(2);

    CHECK(r.rec.recorded() >= 1);
    CHECK(r.notes() >= 1);
    r.perf.stop();
    r.run(1);
}
