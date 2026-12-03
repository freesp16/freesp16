#include "domain/PluginState.h"

#include "core/Limits.h"
#include "domain/ModelSlots.h"
#include "edit/Command.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "model/Project.h"

#include <algorithm>
#include <memory>
#include <sstream>

namespace domain::plugins
{
namespace
{
bool valid(int scene, int track) noexcept
{
    return scene >= 0 && scene < core::kScenes && track >= 0 && track < core::kTracks;
}

const model::PluginInstrument& pluginOf(const edit::CommandBus& bus, int scene, int track)
{
    return bus.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].plugin;
}

void exchange(edit::CommandBus& bus, int scene, int track, model::PluginInstrument next, std::string_view label)
{
    const edit::ExchangeSlot<model::PluginInstrument> slot{
        [](model::Project& p, const edit::StructuralChange& w) noexcept -> model::PluginInstrument&
        { return slots::trackOf(p, w).plugin; }, slots::trackChange(edit::Structure::Track, scene, track)};
    bus.execute(edit::makeSetValue(label, slot, std::move(next), edit::Coalesce::No));
}

class RecordState final : public edit::Command
{
public:
    RecordState(int scene, int track, std::string id)
        : Command(edit::CommandKind::Other), scene_(scene), track_(track), id_(std::move(id))
    {
    }
    std::string_view label() const override { return "PLUG-IN STATE"; }
    void apply(model::Project& p) override
    {
        p.scenes[static_cast<std::size_t>(scene_)].tracks[static_cast<std::size_t>(track_)].plugin.state = id_;
    }
    std::unique_ptr<edit::Command> inverse(const model::Project&) const override { return nullptr; } // no undo step
    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::StructuralChange{
            edit::Structure::Track, core::Scope::ofTrack(core::SceneIndex{scene_}, core::TrackIndex{track_}), {}});
    }
    std::size_t sizeBytes() const override { return sizeof(*this) + id_.capacity(); }

private:
    int scene_, track_;
    std::string id_;
};
} // namespace

bool recordPluginState(edit::CommandBus& bus, int scene, int track, const std::string& stateId)
{
    if (scene < 0 || scene >= core::kScenes || track < 0 || track >= core::kTracks)
        return false;
    if (bus.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].plugin.state ==
        stateId)
        return false;
    bus.execute(std::make_unique<RecordState>(scene, track, stateId));
    bus.markModified({}); // dirty without an undo step (the chunk itself came with the change)
    return true;
}

bool setTrackPlugin(edit::CommandBus& bus, int scene, int track, const std::string& id, const std::string& name)
{
    if (! valid(scene, track))
        return false;
    const auto& now = pluginOf(bus, scene, track);
    if (now.id == id)
        return false;
    model::PluginInstrument next;
    next.id = id;
    next.name = id.empty() ? std::string{} : name;
    next.midiIn = now.midiIn; // the input stays; what was learned named the other plug-in's parameters
    next.midiIn.ccs.clear();
    exchange(bus, scene, track, std::move(next), "SELECT PLUGIN");
    return true;
}

bool setTrackPreset(edit::CommandBus& bus, int scene, int track, const std::string& stateId,
                    const std::string& presetRef, std::string_view label, const model::PresetMark* mark)
{
    if (! valid(scene, track))
        return false;
    const auto& now = pluginOf(bus, scene, track);
    if (now.id.empty() || (now.state == stateId && now.preset == presetRef && (mark == nullptr || now.mark == *mark)))
        return false;
    model::PluginInstrument next = now;
    next.state = stateId;
    next.preset = presetRef;
    if (mark != nullptr)
        next.mark = *mark;
    exchange(bus, scene, track, std::move(next), label);
    return true;
}

bool setTrackPresetMark(edit::CommandBus& bus, int scene, int track, const model::PresetMark& mark,
                        std::string_view label)
{
    if (! valid(scene, track))
        return false;
    const auto& now = pluginOf(bus, scene, track);
    return setTrackPreset(bus, scene, track, now.state, now.preset, label, &mark);
}

bool setTrackMidiIn(edit::CommandBus& bus, int scene, int track, const model::PluginMidiIn& in, std::string_view label)
{
    if (! valid(scene, track) || pluginOf(bus, scene, track).midiIn == in)
        return false;
    model::PluginInstrument next = pluginOf(bus, scene, track);
    next.midiIn = in;
    exchange(bus, scene, track, std::move(next), label);
    return true;
}

model::PluginMidiIn learnCc(model::PluginMidiIn in, int cc, std::uint32_t param)
{
    std::erase_if(in.ccs, [&](const model::PluginCc& c) { return c.cc == cc || c.param == param; });
    in.ccs.push_back({std::clamp(cc, 0, 127), param, {}});
    return in;
}

model::PluginMidiIn forgetCc(model::PluginMidiIn in, std::uint32_t param)
{
    std::erase_if(in.ccs, [&](const model::PluginCc& c) { return c.param == param; });
    return in;
}

std::string encodeCcMap(const std::vector<model::PluginCc>& ccs)
{
    std::string out;
    for (const auto& c : ccs)
        out += (out.empty() ? "" : " ") + std::to_string(c.cc) + ':' + std::to_string(c.param);
    return out;
}

std::vector<model::PluginCc> decodeCcMap(std::string_view text)
{
    model::PluginMidiIn in;
    std::istringstream words{std::string(text)};
    for (std::string w; words >> w;)
    {
        unsigned cc = 0;
        std::uint32_t param = 0;
        char colon = 0;
        std::istringstream pair(w);
        if (pair >> cc >> colon >> param && colon == ':' && cc < 128 && pair.peek() == std::char_traits<char>::eof())
            in = learnCc(std::move(in), static_cast<int>(cc), param);
    }
    return in.ccs;
}
} // namespace domain::plugins
