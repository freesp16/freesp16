// domain/PluginState setTrackPlugin (SELECT PLUGIN): the track's plug-in per scene, from the defaults, one undo step;
// setTrackPreset (PRESETS): the state and preset reference a preset load leaves, one undo step.
#include "domain/PluginState.h"

#include "edit/CommandBus.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

TEST_CASE("domain: SELECT PLUGIN sets the track's plug-in in one undo step", "[domain][plugin]")
{
    edit::CommandBus bus;
    const auto& plugin = bus.project().scenes[1].tracks[6].plugin;
    REQUIRE(domain::plugins::setTrackPlugin(bus, 1, 6, "org.example.synth", "Synth"));
    CHECK(plugin.id == "org.example.synth");
    CHECK(plugin.name == "Synth");
    CHECK(plugin.state.empty());
    CHECK(bus.project().scenes[0].tracks[6].plugin.id.empty()); // per scene
    CHECK_FALSE(domain::plugins::setTrackPlugin(bus, 1, 6, "org.example.synth", "Synth")); // unchanged

    REQUIRE(domain::plugins::recordPluginState(bus, 1, 6, "sha256:abc"));
    REQUIRE(domain::plugins::setTrackPlugin(bus, 1, 6, "org.example.other", "Other"));
    CHECK(plugin.state.empty()); // a new plug-in starts from its defaults
    REQUIRE(bus.undo());
    CHECK(plugin.id == "org.example.synth");
    CHECK(plugin.state == "sha256:abc");

    REQUIRE(domain::plugins::setTrackPlugin(bus, 1, 6, "", "ignored")); // NONE
    CHECK(plugin.id.empty());
    CHECK(plugin.name.empty());
    CHECK_FALSE(domain::plugins::setTrackPlugin(bus, 16, 0, "x", "x"));
    CHECK_FALSE(domain::plugins::setTrackPlugin(bus, 0, -1, "x", "x"));
}

TEST_CASE("domain: a preset load names the new state and the preset in one undo step", "[domain][plugin][presets]")
{
    edit::CommandBus bus;
    const auto& plugin = bus.project().scenes[2].tracks[4].plugin;
    CHECK_FALSE(domain::plugins::setTrackPreset(bus, 2, 4, "sha256:new", "plugin:pad")); // no plug-in there
    REQUIRE(domain::plugins::setTrackPlugin(bus, 2, 4, "org.example.synth", "Synth"));
    // The host records the live state first (no undo step), then the preset's step.
    REQUIRE(domain::plugins::recordPluginState(bus, 2, 4, "sha256:before"));
    const auto depth = bus.history().undoDepth();
    REQUIRE(domain::plugins::setTrackPreset(bus, 2, 4, "sha256:pad", "plugin:pad"));
    CHECK(bus.history().undoDepth() == depth + 1);
    CHECK(bus.undoLabel() == "LOAD PRESET");
    CHECK(plugin.state == "sha256:pad");
    CHECK(plugin.preset == "plugin:pad");
    CHECK(plugin.id == "org.example.synth"); // the rest is kept
    CHECK(plugin.name == "Synth");
    CHECK_FALSE(domain::plugins::setTrackPreset(bus, 2, 4, "sha256:pad", "plugin:pad")); // unchanged
    REQUIRE(domain::plugins::setTrackPreset(bus, 2, 4, "sha256:init", "", "INIT PRESET"));
    CHECK(bus.undoLabel() == "INIT PRESET");
    CHECK(plugin.preset.empty());
    REQUIRE(bus.undo());
    CHECK(plugin.state == "sha256:pad");
    CHECK(plugin.preset == "plugin:pad");
    REQUIRE(bus.undo());
    CHECK(plugin.state == "sha256:before");
    CHECK(plugin.preset.empty());
    REQUIRE(bus.redo());
    CHECK(plugin.preset == "plugin:pad");
    // SELECT PLUGIN starts the next plug-in without a preset.
    REQUIRE(domain::plugins::setTrackPlugin(bus, 2, 4, "org.example.other", "Other"));
    CHECK(plugin.preset.empty());
    CHECK_FALSE(domain::plugins::setTrackPreset(bus, 16, 0, "x", "y"));
}

TEST_CASE("domain: MIDI IN is one undo step; SELECT PLUGIN keeps the input and drops the learned controllers",
          "[domain][plugin][midi]")
{
    using domain::plugins::learnCc;
    edit::CommandBus bus;
    const auto& plugin = bus.project().scenes[0].tracks[3].plugin;
    REQUIRE(domain::plugins::setTrackPlugin(bus, 0, 3, "org.example.synth", "Synth"));
    model::PluginMidiIn in;
    in.port = "KeyStep Pro";
    in.channel = 2;
    in = learnCc(learnCc(std::move(in), 74, 10), 71, 11);
    REQUIRE(domain::plugins::setTrackMidiIn(bus, 0, 3, in, "MIDI LEARN"));
    CHECK(bus.undoLabel() == "MIDI LEARN");
    CHECK(plugin.midiIn == in);
    CHECK_FALSE(domain::plugins::setTrackMidiIn(bus, 0, 3, in, "MIDI LEARN")); // unchanged
    CHECK_FALSE(domain::plugins::setTrackMidiIn(bus, 16, 0, in, "MIDI LEARN"));

    REQUIRE(domain::plugins::setTrackPlugin(bus, 0, 3, "org.example.other", "Other"));
    CHECK(plugin.midiIn.port == "KeyStep Pro");
    CHECK(plugin.midiIn.channel == 2);
    CHECK(plugin.midiIn.ccs.empty()); // they named the other plug-in's parameters
    REQUIRE(bus.undo());
    CHECK(plugin.midiIn == in);
}

TEST_CASE("domain: MIDI LEARN keeps each controller and parameter once; a MIDI MAP's text round-trips",
          "[domain][plugin][midi]")
{
    using namespace domain::plugins;
    model::PluginMidiIn in;
    in = learnCc(std::move(in), 74, 10);
    in = learnCc(std::move(in), 71, 11);
    in = learnCc(std::move(in), 74, 12); // CC74 moves to parameter 12
    in = learnCc(std::move(in), 20, 11); // parameter 11 moves to CC20
    REQUIRE(in.ccs.size() == 2);
    CHECK(in.ccs[0] == model::PluginCc{74, 12, {}});
    CHECK(in.ccs[1] == model::PluginCc{20, 11, {}});
    CHECK(forgetCc(in, 12).ccs == std::vector<model::PluginCc>{{20, 11, {}}});
    CHECK(forgetCc(in, 99).ccs == in.ccs);

    CHECK(encodeCcMap(in.ccs) == "74:12 20:11");
    CHECK(decodeCcMap(encodeCcMap(in.ccs)) == in.ccs);
    CHECK(decodeCcMap("  1:4294967295 x 128:3 -1:2 5:6:7 5:9a 1:8 ") ==
          std::vector<model::PluginCc>{{1, 8, {}}}); // the last CC1 wins; junk is skipped
    CHECK(decodeCcMap("").empty());
}
