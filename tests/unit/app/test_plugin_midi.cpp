// MIDI IN of a PLUGIN track's app side (app/views/track/PluginMidi.cpp) over a real plug-in: the view lists its
// parameters, CHANNEL is one undo step, MIDI LEARN takes the next controller the engine hands over (moving one learned
// before), a learned controller sets its parameter over the range (stepped ones rounded), FORGET, a learn waiting
// when the plug-in changed learns nothing, and MIDI MAP presets save and load a map for the plug-in.
#include "app/EngineHost.h"
#include "app/PluginHost.h"
#include "app/UiRouter.h"
#include "app/views/track/TrackShared.h"
#include "deck/os/Paths.h"
#include "deck/os/Process.h"
#include "domain/PluginState.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/EngineEvent.h"
#include "gui/screens/plugin/PluginMidi.h"
#include "model/Project.h"
#include "params/Params.h"
#include "unit/plugin/PluginTestUtil.h"
#include "SynthCore.h"

#include <catch_amalgamated.hpp>

#include <filesystem>

#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
namespace
{
namespace fs = std::filesystem;
using gui::screens::PluginMidiView;
constexpr const char* kSynth = "org.freesp16.example-synth";
constexpr const char* kOther = "test.synth.clap";

struct Rig
{
    fs::path dir = fs::path(base::os::tempDirectory()) / ("plugin-midi-" + std::to_string(base::os::processId()));
    plugin::clap::DsoRegistry libraries;
    app::EngineHost engine;
    edit::CommandBus bus;
    std::unique_ptr<app::PluginHost> host;
    app::AppContext ctx;
    std::unique_ptr<app::track::Shared> shared;
    std::unique_ptr<app::UiRouter> router;
    std::uint32_t now = 0;

    Rig()
    {
        fs::remove_all(dir);
        fs::create_directories(dir / "clap");
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "sp16_example_synth.clap", dir / "clap" / "example.clap");
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_behaviour_fixture.clap", dir / "clap" / "synth.clap");
        app::PluginHost::Options o;
        plugintest::setProbe(o.scan, CLAP_PROBE_TOOL);
        o.scan.workDir = dir.string();
        o.searchPaths = {(dir / "clap").string()};
        o.background = false;
        o.autosaveMs = 1u << 30;
        host = std::make_unique<app::PluginHost>(libraries, engine.bridge(), 44100.0, bus,
                                                 [this] { return dir / "Song.sixteen"; }, o);
        ctx.bus = &bus;
        ctx.plugins = host.get();
        ctx.midiMapsFolder = (dir / "Presets" / "MidiMaps").string();
        shared = std::make_unique<app::track::Shared>(ctx);
        router = std::make_unique<app::UiRouter>();
        app::track::registerPluginMidi(*router, *shared);
        plugin(kSynth);
    }
    ~Rig()
    {
        router.reset();
        host.reset();
        fs::remove_all(dir);
    }
    void plugin(const std::string& id)
    {
        const auto track = core::Scope::ofTrack(core::SceneIndex{0}, core::TrackIndex{0});
        bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType, track,
                                                     static_cast<double>(model::TrackType::Plugin)));
        domain::plugins::setTrackPlugin(bus, 0, 0, id, id);
        host->frame(now += 16, 0, -1);
    }
    const PluginMidiView& view() const
    {
        const auto* v = static_cast<const PluginMidiView*>(router->view("plugin.midi"));
        REQUIRE(v != nullptr);
        return *v;
    }
    int index(std::string_view name) const
    {
        const auto& ps = view().params;
        for (std::size_t i = 0; i < ps.size(); ++i)
            if (ps[i].name == name)
                return static_cast<int>(i);
        FAIL("no parameter " << name);
        return -1;
    }
    bool command(std::string_view id, int a) const { return router->command({id, a, 0, 0}); }
    void cc(int controller, int value) const
    {
        engine::EngineEvent e;
        e.kind = engine::EngineEvent::Kind::PluginCc;
        e.track = 0;
        e.step = 0;
        e.value = static_cast<std::int16_t>(controller);
        e.amount = static_cast<float>(value);
        router->event(e);
    }
    const model::PluginMidiIn& midiIn() const { return bus.project().scenes[0].tracks[0].plugin.midiIn; }
    plugin::clap::Instance& live() const { return host->tracks().node(0, 0)->instance(); }
};
} // namespace

TEST_CASE("plugin MIDI IN: the view, CHANNEL, MIDI LEARN, a learned CC sets its parameter, FORGET",
          "[app][plugin][midi]")
{
    Rig rig;
    REQUIRE(rig.view().hasPlugin);
    REQUIRE(rig.view().live);
    CHECK(rig.view().params.size() == sp16example::kParamCount);
    CHECK(rig.view().port.empty());

    REQUIRE(rig.command("plugin.midiChannel", 5));
    CHECK(rig.midiIn().channel == 5);
    CHECK(rig.bus.undoLabel() == "MIDI CHANNEL");
    REQUIRE(rig.command("plugin.midiPort", 0)); // no MIDI host: no ports, so none
    CHECK(rig.midiIn().port.empty());

    const int cutoff = rig.index("Cutoff"), octave = rig.index("Octave");
    REQUIRE(rig.command("plugin.midiLearn", cutoff));
    CHECK(rig.view().learning == cutoff);
    rig.cc(74, 30); // the next controller is learned, not applied
    CHECK(rig.midiIn().ccs == std::vector<model::PluginCc>{{74, sp16example::Cutoff, {}}});
    CHECK(rig.bus.undoLabel() == "MIDI LEARN");
    CHECK(rig.view().learning == -1);
    CHECK(rig.view().params[static_cast<std::size_t>(cutoff)].cc == 74);
    CHECK(rig.live().value(sp16example::Cutoff) == 4000.0);

    rig.cc(74, 127);
    CHECK(rig.live().value(sp16example::Cutoff) == Catch::Approx(16000.0));
    rig.cc(74, 0);
    CHECK(rig.live().value(sp16example::Cutoff) == Catch::Approx(100.0));
    rig.cc(20, 127); // nothing learned on CC20
    CHECK(rig.live().value(sp16example::Cutoff) == Catch::Approx(100.0));

    // CC74 learned again on Octave: it leaves Cutoff; a stepped parameter takes whole values.
    REQUIRE(rig.command("plugin.midiLearn", octave));
    rig.cc(74, 0);
    CHECK(rig.midiIn().ccs == std::vector<model::PluginCc>{{74, sp16example::Octave, {}}});
    rig.cc(74, 80); // −2 + 4 × 80 / 127 = 0.52
    CHECK(rig.live().value(sp16example::Octave) == 1.0);

    REQUIRE(rig.command("plugin.midiForget", octave));
    CHECK(rig.midiIn().ccs.empty());
    CHECK(rig.bus.undoLabel() == "FORGET CC");
    REQUIRE(rig.bus.undo());
    CHECK(rig.midiIn().ccs.size() == 1);

    // A learn still waiting when the plug-in changed learns nothing; the next one does.
    REQUIRE(rig.command("plugin.midiLearn", cutoff));
    rig.plugin(kOther);
    rig.cc(71, 64);
    CHECK(rig.midiIn().ccs.empty()); // the new plug-in dropped what was learned, and learned nothing
    REQUIRE(rig.command("plugin.midiLearn", -1));
    CHECK(rig.view().learning == -1);
}

TEST_CASE("plugin MIDI IN: MIDI MAP presets save the map for the plug-in and load it back as one undo step",
          "[app][plugin][midi][presets]")
{
    Rig rig;
    auto* maps = rig.view().maps;
    REQUIRE(maps != nullptr);
    std::vector<gui::PresetItem> items;
    std::uint64_t token = 0;
    REQUIRE(maps->list(items, token));
    CHECK(items.empty());

    REQUIRE(rig.command("plugin.midiLearn", rig.index("Cutoff")));
    rig.cc(74, 0);
    REQUIRE(rig.command("plugin.midiLearn", rig.index("Attack")));
    rig.cc(73, 0);
    std::string why;
    REQUIRE(maps->list(items, token));
    REQUIRE(maps->save(token, "Keystep", false, why) == gui::PresetSource::Saved::Done);
    CHECK(maps->save(token, "keystep", false, why) == gui::PresetSource::Saved::Exists);
    REQUIRE(maps->list(items, token));
    REQUIRE(items.size() == 1);
    CHECK(items[0].current); // the track's map is that preset's
    gui::PresetInfo info;
    REQUIRE(maps->info(info));
    CHECK(info.name == "Keystep");

    REQUIRE(rig.command("plugin.midiForget", -1));
    CHECK(rig.midiIn().ccs.empty());
    REQUIRE(maps->list(items, token));
    CHECK_FALSE(items[0].current);
    REQUIRE(maps->load(token, 0, why));
    CHECK(rig.bus.undoLabel() == "LOAD MIDI MAP");
    CHECK(rig.midiIn().ccs ==
          std::vector<model::PluginCc>{{74, sp16example::Cutoff, {}}, {73, sp16example::Attack, {}}});

    // A list made before the plug-in changed acts on nothing.
    rig.plugin("");
    CHECK_FALSE(maps->load(token, 0, why));
    CHECK(why == "Plugin selection changed");
}
#endif
