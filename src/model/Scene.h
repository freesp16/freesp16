// One scene: 16 tracks, 16 patterns, Send and Master FX, routing, AFS (plan §4.1; stock SceneData).
#pragma once

#include "core/Limits.h"
#include "model/Pattern.h"
#include "model/Track.h"

#include <array>
#include <optional>
#include <string>

namespace model
{
struct SceneRouting // RoutingData
{
    AssignMode assignMode = AssignMode::MasterPlus6;
    int headphoneSource = 0; // HP CUE: 0 = master, else a pair/channel
    FxMode fxMode = FxMode::Both;
    Unknown unknown {};
    friend bool operator== (const SceneRouting&, const SceneRouting&) = default;
};

struct AfsSettings // the analog filter send (stock DaveSmith*): per project and per scene (A p.24)
{
    bool enabled = false;
    AfsRouteMode routeMode = AfsRouteMode::Off;
    int sendMode = 0;
    int sendTrack = -1; // −1 = none
    Unknown unknown {};
    friend bool operator== (const AfsSettings&, const AfsSettings&) = default;
};

struct Scene
{
    std::string name {};
    int colour = -1;              // −1 = none
    std::optional<double> bpm {}; // none = the project tempo
    std::array<Track, core::kTracks> tracks;
    std::array<Pattern, core::kPatterns> patterns;
    EffectSlot sendFx {};
    EffectSlot masterFx {};
    SceneRouting routing {};
    std::optional<AfsSettings> afs {}; // none = the project's
    Unknown unknown {};
    friend bool operator== (const Scene&, const Scene&) = default;

    // The tracks whose notes are MIDI-style notes (MIDI, AS-1, PLUGIN; engine::notes::isNoteTrack's rule, kept here
    // once more so the model and the domain need no engine header): their pattern notes play as written and their
    // grid follows the notes (Pattern::syncNoteSteps). Bit t = track t.
    std::uint16_t noteTrackMask() const noexcept;
    // Whether track `t` is one of those (false past the end).
    bool trackIsNote(int t) const noexcept;
};
} // namespace model
