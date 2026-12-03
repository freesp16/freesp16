// A PLUGIN track's live MIDI input (MidiStage::setPluginInput, engine/midi_rt/MidiInApply.cpp): the notes of its port
// and channel play it at their key (CLAP note 60 + semitones) and go to no other track; its CCs reach the message
// thread as EngineEvent::PluginCc; CC123 ends its notes; every channel (0), another scene's setting, another port and
// another track type; the bridge's MidiPluginIn; and a PLUGIN step plays the NOTE lock a recorded live note left on it.
#include "engine/bridge/EngineBridge.h"
#include "unit/midi/MidiRig.h"

#include <catch_amalgamated.hpp>

namespace
{
using miditest::Rig;
using engine::notes::NoteKind;
constexpr int kPlugin = 2, kSample = 5, kPort = 1;

void in(Rig& r, int port, std::uint8_t status, int d1, int d2)
{
    r.in(r.frame() + 1, {status, static_cast<std::uint8_t>(d1), static_cast<std::uint8_t>(d2)}, port);
}
std::vector<miditest::Heard> of(const Rig& r, int track, NoteKind kind)
{
    std::vector<miditest::Heard> v;
    for (const auto& h : r.heard(track))
        if (h.e.kind == kind)
            v.push_back(h);
    return v;
}
} // namespace

TEST_CASE("PLUGIN MIDI IN: its port and channel play the track at the key and reach no other track")
{
    Rig r;
    r.setType(kPlugin, model::TrackType::Plugin);
    r.midi().setInChannel(kSample, 3); // a SAMPLE track on CH3 too
    r.midi().setPluginInput(0, kPlugin, kPort, 3);
    in(r, kPort, 0x92, 36, 100); // CH3 on its port: C1 = 60 − 24
    in(r, kPort, 0x92, 5, 90);   // a pad note (0–15) on its port is the PLUGIN track's too
    in(r, 0, 0x92, 64, 80);      // CH3 on another port: the stock mapping
    r.blocks(2);
    const auto ons = of(r, kPlugin, NoteKind::On);
    REQUIRE(ons.size() == 2);
    CHECK(ons[0].e.semitones == -24);
    CHECK(ons[1].e.semitones == 5 - 60);
    CHECK(of(r, kSample, NoteKind::On).size() == 1); // the other port's only (pad note 5 was not track 6's)

    r.clear();
    in(r, kPort, 0x82, 36, 0); // its Note Off ends it
    r.blocks(2);
    CHECK(of(r, kPlugin, NoteKind::Off).size() == 1);

    r.clear();
    in(r, kPort, 0x95, 60, 100); // CH6: not its channel, and port 1 maps nothing else
    r.midi().setPluginInput(1, kPlugin, kPort, 6); // another scene's setting does not apply here
    r.blocks(2);
    CHECK(r.heard(kPlugin).empty());

    r.clear();
    r.midi().setPluginInput(0, kPlugin, kPort, 0); // every channel
    in(r, kPort, 0x9F, 60, 100);
    r.blocks(2);
    CHECK(of(r, kPlugin, NoteKind::On).size() == 1);

    r.clear();
    r.setType(kPlugin, model::TrackType::Sample); // only a PLUGIN track takes its input
    in(r, kPort, 0x92, 48, 100);
    r.blocks(2);
    CHECK(of(r, kPlugin, NoteKind::On).size() == 1); // the stock mapping: track 3 on CH3, note − 48
    CHECK(of(r, kPlugin, NoteKind::On)[0].e.semitones == 0);
}

TEST_CASE("PLUGIN MIDI IN: CCs go to the message thread, CC123 ends the track's notes, other tracks keep theirs")
{
    Rig r;
    r.setType(kPlugin, model::TrackType::Plugin);
    r.midi().setInChannel(kSample, 1);
    r.midi().setPluginInput(0, kPlugin, kPort, 1);
    in(r, kPort, 0xB0, 74, 64);
    in(r, kPort, 0xB0, 0, 3); // a bank select of the controller: the track's, not a scene select
    in(r, kPort, 0xB0, 123, 0);
    r.blocks(2);
    const auto ccs = r.events(engine::EngineEvent::Kind::PluginCc);
    REQUIRE(ccs.size() == 2);
    CHECK(ccs[0].track == kPlugin);
    CHECK(ccs[0].step == 0);
    CHECK(ccs[0].value == 74);
    CHECK(ccs[0].amount == 64.0f);
    CHECK(ccs[1].value == 0);
    CHECK(of(r, kPlugin, NoteKind::AllOff).size() == 1);
    CHECK(r.heard(kSample).empty());
    CHECK(r.events(engine::EngineEvent::Kind::MidiParam).empty()); // nothing reached the SAMPLE track on CH1
}

TEST_CASE("PLUGIN MIDI IN: a PLUGIN step plays its NOTE lock, else note 60")
{
    Rig r;
    r.setType(kPlugin, model::TrackType::Plugin);
    std::array<float, 64> values {};
    values[static_cast<std::size_t>(engine::notes::kLockSlotMidiNote)] = 43.0f;
    engine::notes::LockSet note {1ull << engine::notes::kLockSlotMidiNote, values.data(), nullptr};
    engine::notes::NoteEvent step;
    step.track = kPlugin;
    step.velocity = 100;
    step.source = engine::notes::NoteSource::Sequencer;
    step.locks = &note;
    r.e->router().push(step);
    r.blocks(1);
    step.locks = nullptr;
    r.e->router().push(step);
    r.blocks(1);
    const auto ons = of(r, kPlugin, NoteKind::On);
    REQUIRE(ons.size() == 2);
    CHECK(ons[0].e.semitones == 43 - 60);
    CHECK(ons[1].e.semitones == 0);
}

TEST_CASE("PLUGIN MIDI IN: the bridge's MidiPluginIn sets a scene's track input; −1 takes it off")
{
    using engine::bridge::ControlId;
    Rig r;
    engine::bridge::EngineBridge b(*r.e);
    r.setType(kPlugin, model::TrackType::Plugin);
    b.control(ControlId::MidiPluginIn, 4.0f * engine::midi_rt::MidiStage::kPluginInPort + 7.0f, false, 0, kPlugin);
    r.blocks(1);
    in(r, 4, 0x96, 60, 100); // port 4, CH7
    r.blocks(2);
    CHECK(of(r, kPlugin, NoteKind::On).size() == 1);
    r.clear();
    b.control(ControlId::MidiPluginIn, -1.0f, false, 0, kPlugin);
    r.blocks(1);
    in(r, 4, 0x96, 60, 100);
    r.blocks(2);
    CHECK(r.heard(kPlugin).empty());
}
