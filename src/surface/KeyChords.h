// The key chords of the panel (plan §12.3): the single place for the manual's Appendix 2 combinations (A p.89) and the
// freesp16 extras. A chord is a held modifier (SHIFT, PATTERN, the MUTE mode key) plus a pressed control, valid in a
// context (a lit mode key, the pad mode, what the screen captures). surface::InputRouter looks every press up here
// first; the first matching row wins, so the more specific rows come first. Rows whose action is Shell are the shell's
// own chords (fine adjust, folder jump, zoom, SHIFT + HOME …): the router passes the event on and does nothing else.
#pragma once

#include "deck/boards/sp16/Controls.h"
#include "deck/hal/Controls.h"
#include "domain/Performer.h"

#include <cstdint>
#include <string_view>

namespace surface
{
enum Held : std::uint8_t
{
    kHeldNone = 0,
    kHeldShift = 1u << 0,
    kHeldPattern = 1u << 1, // the PATTERN key
    kHeldMute = 1u << 2,    // the MUTE pad-mode key (SOLO, or MUTE: pads.muteHold, while held)
};

enum class When : std::uint8_t
{
    Always,
    ScaleLit,    // the SCALE pad mode is on
    SliceLit,    // the SLICE pad mode is on
    MuteMode,    // the pads are in MUTE mode (the key lit)
    NotMuteMode, // any other pad mode
    RecFree,     // the screen does not take REC (the samplers do)
};

enum class ChordAction : std::uint8_t
{
    SceneManager,      // open SCENE MANAGER (shown: close it)
    SetScale,          // open SET SCALE of the selected track
    SetSlice,          // open SET SLICE of the selected track
    LiveSampling,      // open LIVE SAMPLING
    UndoRecordingPass, // undo the last dynamic-recording pass
    PatternLength,     // pattern-length mode on the step keys
    ClearTriggers,     // clear a track's triggers in the pattern: the pad's, or the selected one in SLICE / SCALE
    MuteHeld,          // a pad while MUTE is held: toggle that pad's track's SOLO, or its MUTE (pads.muteHold)
    MuteOthers,        // mute every other track; the same again unmutes all
    PauseTrack,        // that pad's track pauses (the engine: SHIFT + pad)
    SafeEject,         // held 2 s: safe eject of the removable media
    Shell,             // the shell's own chord: passed on unchanged
};

enum class Target : std::uint8_t
{
    Control,  // exactly `control`
    AnyPad,
    AnyKnob,
};

struct Chord
{
    std::uint8_t held;  // Held bits that must be down
    Target target;
    hal::Control control; // Target::Control
    When when;
    ChordAction action;
    std::string_view source; // manual page or "freesp16"
};

namespace ctl = sp16::Control;
// clang-format off
inline constexpr Chord kChords[] = {
    {kHeldMute | kHeldShift, Target::AnyPad,  hal::kNoControl,     When::Always,      ChordAction::MuteOthers,        "A p.89"},
    {kHeldMute,              Target::AnyPad,  hal::kNoControl,     When::Always,      ChordAction::MuteHeld,          "freesp16"},
    {kHeldPattern,           Target::AnyPad,  hal::kNoControl,     When::Always,      ChordAction::ClearTriggers,     "A p.23"},
    {kHeldShift,             Target::AnyPad,  hal::kNoControl,     When::MuteMode,    ChordAction::MuteOthers,        "A p.89"},
    {kHeldShift,             Target::AnyPad,  hal::kNoControl,     When::NotMuteMode, ChordAction::PauseTrack,        "A p.89"},
    {kHeldShift,             Target::AnyKnob, hal::kNoControl,     When::Always,      ChordAction::Shell,             "A p.89"}, // fine adjust
    {kHeldShift,             Target::Control, ctl::Selector,       When::Always,      ChordAction::Shell,             "A p.89"}, // folder jump, zoom, 0.1 BPM
    {kHeldShift,             Target::Control, ctl::SelectorPush,   When::Always,      ChordAction::Shell,             "A p.89"}, // ARRANGER start from
    {kHeldShift,             Target::Control, ctl::Rec,            When::RecFree,     ChordAction::UndoRecordingPass, "A p.23, p.89"},
    {kHeldShift,             Target::Control, ctl::Pattern,        When::Always,      ChordAction::PatternLength,     "A p.89"},
    {kHeldShift,             Target::Control, ctl::Home,           When::Always,      ChordAction::Shell,             "A p.89"}, // UTILITY
    {kHeldShift,             Target::Control, ctl::PadModeTrack,   When::Always,      ChordAction::LiveSampling,      "A p.89"},
    {kHeldShift,             Target::Control, ctl::Scene,          When::Always,      ChordAction::SceneManager,      "freesp16"},
    {kHeldShift,             Target::Control, ctl::PadModeScale,   When::ScaleLit,    ChordAction::SetScale,          "freesp16"},
    {kHeldShift,             Target::Control, ctl::PadModeSlice,   When::SliceLit,    ChordAction::SetSlice,          "freesp16"},
    {kHeldShift,             Target::Control, ctl::ExtCopy,        When::Always,      ChordAction::Shell,             "freesp16"}, // duplicate
    {kHeldShift,             Target::Control, ctl::ExtClear,       When::Always,      ChordAction::Shell,             "freesp16"}, // clear
    {kHeldShift,             Target::Control, ctl::ExtPaste,       When::Always,      ChordAction::Shell,             "freesp16"}, // swap
    {kHeldShift,             Target::Control, ctl::ExtTap,         When::Always,      ChordAction::Shell,             "freesp16"}, // BPM/QUANTIZE
    {kHeldNone,              Target::Control, ctl::UsbStop,        When::Always,      ChordAction::SafeEject,         "BM"},
};
// clang-format on

// What a chord's context is made of at the moment of a press.
struct ChordContext
{
    std::uint8_t held = kHeldNone;
    domain::PadMode mode = domain::PadMode::Play;
    std::uint32_t captures = 0; // surface::Capture bits of the current screen
};

// The first row that matches a press of `c` in `ctx`, null = none.
const Chord* findChord(hal::Control c, const ChordContext& ctx) noexcept;
} // namespace surface
