// MIDI IN of a PLUGIN track (TRACK MENU › the MIDI IN card right of FX2; popup "plugin.midi"): the live MIDI input that
// plays and records the selected track's CLAP instrument in the current scene — a connected input port (DIN, USB, a USB
// device such as a KeyStep) and a channel — and MIDI LEARN of that input's controllers onto the plug-in's parameters
// (model::PluginMidiIn; one undo step per change). The app keeps the view "plugin.midi" current and applies the
// commands (null view: no plug-in host):
//
//   plugin.midiPort     a = index into `ports`, −1 = none: the input port
//   plugin.midiChannel  a = 0 (every channel) or 1–16
//   plugin.midiLearn    a = index into `params`, −1 = stop: the next controller on the input is learned onto it; a
//                       controller or parameter learned before is moved, not doubled
//   plugin.midiForget   a = index into `params`, −1 = every one: its controller is forgotten
//
// The panel: the plug-in's parameters (each with its controller, or LEARN… while it waits for one) on the left; INPUT,
// CHANNEL, LEARN, FORGET, FORGET ALL and MAPS… (the PRESETS browser over `maps`: the plug-in's MIDI MAP presets in
// <shared>/Presets/MidiMaps, shared by every project) on the right. Learning stops when the panel closes.
#pragma once

#include "gui/core/PopupSpec.h"
#include "gui/core/Presets.h"

#include <cstdint>
#include <string_view>
#include <vector>

namespace gui::screens
{
struct PluginMidiParam
{
    std::string_view name;
    int cc = -1; // the learned controller (−1 = none)
};

struct PluginMidiView
{
    bool hasPlugin = false;                // the track is a PLUGIN track with a plug-in (else no MIDI IN)
    bool live = false;                     // it runs: `params` lists its parameters
    std::string_view plugin, port;         // the plug-in's name; the input's ("" = none)
    bool connected = false;                // the input port is connected now
    int channel = 1;                       // 1–16, 0 = every channel
    std::vector<std::string_view> ports;   // the connected input ports
    std::vector<PluginMidiParam> params;   // in the plug-in's order (hidden ones left out)
    int learning = -1;                     // the parameter waiting for a controller
    PresetSource* maps = nullptr;          // its MIDI MAP presets
};

void registerPluginMidi(PopupRegistry&); // plugin.midi (the view "plugin.midi")
} // namespace gui::screens
