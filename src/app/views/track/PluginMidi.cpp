// MIDI IN of a PLUGIN track (gui/screens/plugin/PluginMidi.h): the view "plugin.midi" and its commands over the
// selected track's Track::plugin.midiIn in the current scene (domain::plugins::setTrackMidiIn, one undo step each), the
// MIDI MAP presets of its plug-in, and the controllers the engine hands over (EngineEvent::PluginCc, whatever the
// selection): the one MIDI LEARN waits for is learned onto its parameter, a learned one sets its parameter on the
// track's live plug-in (0–127 over the parameter's range, stepped ones rounded; a host edit, kept with the state). The
// port is resolved by app/MidiHost. Message thread.
#include "app/MidiHost.h"
#include "app/PluginHost.h"
#include "app/views/track/TrackShared.h"

#include "domain/PluginState.h"
#include "engine/EngineEvent.h"
#include "gui/screens/plugin/PluginMidi.h"
#include "model/Project.h"
#include "presets/PresetFiles.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace app::track
{
namespace
{
using domain::plugins::setTrackMidiIn;
const std::vector<plugin::clap::ParamInfo> kNoParams;

const model::PluginInstrument& pluginOf(const Shared& sh, int scene, int track)
{
    return sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].plugin;
}

plugin::clap::Instance* liveInstance(const Shared& sh, int scene, int track)
{
    auto* host = sh.ctx.plugins;
    auto* node = host != nullptr && host->tracks().live(scene, track) ? host->tracks().node(scene, track) : nullptr;
    return node != nullptr ? &node->instance() : nullptr;
}

// The MIDI MAP presets of the selected track's plug-in: presets::PresetFiles under <shared>/Presets/MidiMaps (one
// folder per plug-in id), each a controller map (domain::plugins::encodeCcMap). A preset whose map is the track's now
// is current; a list binds what follows to the track and plug-in it listed.
class MapPresets final : public gui::PresetSource
{
public:
    MapPresets(Shared& sh, std::string folder) : sh_(sh), files_(std::move(folder), "pluginId") {}

    bool info(gui::PresetInfo& out) const override
    {
        const auto& p = pluginOf(sh_, sh_.scene(), sh_.track());
        if (! files_.usable() || p.id.empty())
            return false;
        out.target = "MIDI MAP \xC2\xB7 " + p.name;
        out.name.clear();
        const auto map = domain::plugins::encodeCcMap(p.midiIn.ccs);
        for (std::size_t i = 0; i < names_.size() && family_ == p.id; ++i)
            if (maps_[i] == map)
                out.name = names_[i];
        return true;
    }
    bool list(std::vector<gui::PresetItem>& out, std::uint64_t& token) override
    {
        out.clear();
        scene_ = sh_.scene();
        track_ = sh_.track();
        family_ = pluginOf(sh_, scene_, track_).id;
        names_.clear();
        maps_.clear();
        if (! files_.usable() || family_.empty())
            return false;
        const auto now = domain::plugins::encodeCcMap(pluginOf(sh_, scene_, track_).midiIn.ccs);
        for (auto& name : files_.names(family_))
        {
            auto map = files_.read(family_, name);
            maps_.push_back(map ? domain::plugins::encodeCcMap(domain::plugins::decodeCcMap(map.value())) : "");
            out.push_back({name, gui::PresetKind::User, maps_.back() == now});
            names_.push_back(std::move(name));
        }
        token = ++token_;
        return true;
    }
    std::string validateName(std::string_view utf8) const override { return presets::PresetFiles::nameError(utf8); }
    Saved save(std::uint64_t token, const std::string& name, bool replace, std::string& message) override
    {
        if (! bound(token, message))
            return Saved::Failed;
        auto r = files_.save(family_, name, domain::plugins::encodeCcMap(pluginOf(sh_, scene_, track_).midiIn.ccs),
                             replace);
        if (! r)
            message = r.error().message;
        return ! r ? Saved::Failed : r.value() ? Saved::Done : Saved::Exists;
    }
    bool load(std::uint64_t token, std::size_t index, std::string& message) override
    {
        if (! bound(token, message) || index >= names_.size())
            return false;
        auto in = pluginOf(sh_, scene_, track_).midiIn;
        in.ccs = domain::plugins::decodeCcMap(maps_[index]);
        setTrackMidiIn(sh_.bus(), scene_, track_, in, "LOAD MIDI MAP");
        return true;
    }
    bool remove(std::uint64_t token, std::size_t index, std::string& message) override
    {
        if (! bound(token, message) || index >= names_.size())
            return false;
        auto r = files_.remove(family_, names_[index]);
        if (! r)
            message = r.error().message;
        return r.ok();
    }
    Saved rename(std::uint64_t token, std::size_t index, const std::string& to, std::string& message) override
    {
        if (! bound(token, message) || index >= names_.size())
            return Saved::Failed;
        auto r = files_.rename(family_, names_[index], to);
        if (! r)
            message = r.error().message;
        return ! r ? Saved::Failed : r.value() ? Saved::Done : Saved::Exists;
    }
    std::string_view saveHint() const override { return "For this plug-in, in all projects on this drive"; }

private:
    // The list `token` names is the last one, and its track still holds the plug-in it listed.
    bool bound(std::uint64_t token, std::string& message) const
    {
        if (token == token_ && ! family_.empty() && pluginOf(sh_, scene_, track_).id == family_)
            return true;
        message = "Plugin selection changed";
        return false;
    }

    Shared& sh_;
    presets::PresetFiles files_;
    std::uint64_t token_ = 0;
    int scene_ = 0, track_ = 0;
    std::string family_;
    std::vector<std::string> names_, maps_;
};

struct Midi
{
    Midi(Shared& s, std::string mapsFolder) : sh(s), maps(s, std::move(mapsFolder)) { view.maps = &maps; }

    Shared& sh;
    MapPresets maps;
    gui::screens::PluginMidiView view;
    std::vector<std::string> ports;
    std::vector<clap_id> ids; // view.params' parameter ids
    struct Learn // what MIDI LEARN waits for (scene −1: nothing)
    {
        int scene = -1, track = -1;
        std::string plugin;
        clap_id param = 0;
    } learn;

    model::PluginMidiIn current() const { return pluginOf(sh, sh.scene(), sh.track()).midiIn; }
    void set(const model::PluginMidiIn& in, std::string_view label) const
    {
        setTrackMidiIn(sh.bus(), sh.scene(), sh.track(), in, label);
    }

    const gui::screens::PluginMidiView* fill()
    {
        if (sh.ctx.plugins == nullptr)
            return nullptr;
        const int scene = sh.scene(), track = sh.track();
        const auto& t = sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
        const auto& in = t.plugin.midiIn;
        auto* inst = liveInstance(sh, scene, track);
        view.hasPlugin = t.type == model::TrackType::Plugin && ! t.plugin.id.empty();
        view.live = view.hasPlugin && inst != nullptr;
        view.plugin = t.plugin.name;
        view.port = in.port;
        view.channel = in.channel;
        ports = sh.ctx.midi != nullptr ? sh.ctx.midi->inputNames() : std::vector<std::string>{};
        view.ports.assign(ports.begin(), ports.end());
        view.connected = sh.ctx.midi != nullptr && sh.ctx.midi->inputSlot(in.port) >= 0;
        view.params.clear();
        ids.clear();
        view.learning = -1;
        for (const auto& p : inst != nullptr ? inst->params() : kNoParams)
        {
            if (p.hidden())
                continue;
            int cc = -1;
            for (const auto& c : in.ccs)
                if (c.param == p.id)
                    cc = c.cc;
            if (learn.scene == scene && learn.track == track && learn.plugin == t.plugin.id && learn.param == p.id)
                view.learning = static_cast<int>(ids.size());
            view.params.push_back({p.name, cc});
            ids.push_back(p.id);
        }
        return &view;
    }

    bool command(const gui::UiCommand& c)
    {
        fill();
        const bool param = c.a >= 0 && c.a < static_cast<int>(ids.size());
        auto in = current();
        if (c.id == "plugin.midiPort")
        {
            in.port = c.a >= 0 && c.a < static_cast<int>(ports.size()) ? ports[static_cast<std::size_t>(c.a)] : "";
            set(in, "MIDI INPUT");
        }
        else if (c.id == "plugin.midiChannel")
        {
            in.channel = std::clamp(c.a, 0, core::kMidiChannels);
            set(in, "MIDI CHANNEL");
        }
        else if (c.id == "plugin.midiLearn")
            learn = param ? Learn{sh.scene(), sh.track(), pluginOf(sh, sh.scene(), sh.track()).id,
                                  ids[static_cast<std::size_t>(c.a)]}
                          : Learn{};
        else if (c.id == "plugin.midiForget" && param)
            set(domain::plugins::forgetCc(in, ids[static_cast<std::size_t>(c.a)]), "FORGET CC");
        else if (c.id == "plugin.midiForget")
        {
            in.ccs.clear();
            set(in, "FORGET ALL CC");
        }
        else
            return false;
        return true;
    }

    void event(const engine::EngineEvent& e)
    {
        if (e.kind != engine::EngineEvent::Kind::PluginCc || e.step >= core::kScenes || e.track >= core::kTracks)
            return;
        const int scene = e.step, track = e.track, cc = e.value;
        auto* inst = liveInstance(sh, scene, track);
        if (learn.scene == scene && learn.track == track)
        {
            const Learn l = std::exchange(learn, {});
            if (inst != nullptr && pluginOf(sh, scene, track).id == l.plugin && inst->param(l.param) != nullptr)
                setTrackMidiIn(sh.bus(), scene, track,
                               domain::plugins::learnCc(pluginOf(sh, scene, track).midiIn, cc, l.param), "MIDI LEARN");
            return;
        }
        for (const auto& c : pluginOf(sh, scene, track).midiIn.ccs)
        {
            const auto* p = inst != nullptr && c.cc == cc ? inst->param(c.param) : nullptr;
            if (p == nullptr || p->readOnly())
                continue;
            double v = p->minValue + (p->maxValue - p->minValue) * static_cast<double>(e.amount) / 127.0;
            inst->setValue(p->id, p->stepped() ? std::round(v) : v);
        }
    }
};
} // namespace

void registerPluginMidi(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<Midi>(sh, sh.ctx.midiMapsFolder);
    r.addView("plugin.midi", [part] { return static_cast<const void*>(part->fill()); });
    r.addEvent([part](const engine::EngineEvent& e) { part->event(e); });
    for (const char* id : {"plugin.midiPort", "plugin.midiChannel", "plugin.midiLearn", "plugin.midiForget"})
        r.addCommand(id, [part](const gui::UiCommand& c) { return part->command(c); });
}
} // namespace app::track
