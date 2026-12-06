// Probe: a track retyped to MIDI defaults MUTE MODE to STEPS; a muted MIDI track dims its scale pads.
#include "domain/Performer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/Project.h"
#include "domain/ModelSlots.h"
#include "edit/SetValue.h"
#include "params/Params.h"
#include <catch_amalgamated.hpp>
#include <memory>

TEST_CASE("probe: retype to MIDI sets MUTE MODE Steps; the pattern MUTE row dims like track mute")
{
    edit::CommandBus bus;
    domain::Performer perf(bus, nullptr);
    const auto scope = core::Scope::ofTrack(core::SceneIndex {0}, core::TrackIndex {0});
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType, scope, 2.0)); // MIDI
    const auto& t = bus.project().scenes[0].tracks[0];
    CHECK(t.type == model::TrackType::Midi);
    CHECK(t.muteMode == model::MuteMode::Steps);
    // The pattern's MUTE row (trackMutes[0]) dims like the track's own mute:
    {
        auto next = bus.project().scenes[0].patterns[0];
        next.trackMutes[0] = true;
        bus.execute(edit::makeSetValue("MUTE ROW", domain::patternValue(0, 0), std::move(next), edit::Coalesce::No));
    }
    CHECK(perf.track(0, 0).muted);
    // And the track's own mute:
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackMute, scope, 1.0));
    CHECK(perf.track(0, 0).muted);
}

#include "deck/boards/sp16/Controls.h"
#include "deck/hal/Input.h"
