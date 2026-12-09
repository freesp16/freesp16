// The pads and the pad-mode keys (plan §12.3; ported in behaviour from v1 ui/input/pads/PadController, spec PAD-001…007,
// TRK-041, UI-104):
//
//   mode keys  TRACK / MUTE / SLICE / SCALE are one-hot; the lit key pressed again turns its mode off; none lit = PLAY.
//              SLICE is refused while the selected track is a MIDI / AS-1 / PLUGIN track (manual p.49), and ends when
//              such a track becomes selected. PAD MODE SELECT RESPONSE OVER 1sec (`pads.modeSelectResponse`): a key
//              must be held that long before its mode changes; a shorter press does nothing (own choice, PAD-007).
//   PLAY       pad n plays track n and selects it          TRACK  the same, with its key lit: a fill across the
//                                                                 tracks with the strip's REPEAT stays on the track
//   MUTE       pad n toggles track n's mute (the MIXER's track.mute, undoable)
//   SLICE      the pads play the selected track's slices   SCALE  the selected track at the pad's degree
//              (the engine's NoteRouter maps them: the surface only posts the pad and its velocity)
//   MUTE held  the pads act on their own track while the key is down and never sound meanwhile; when a pad was
//              used, the release restores the mode the press found, else the press works as a mode key press. What a
//              pad does is HOLD MUTE + PAD (`pads.muteHold`, freesp16): MUTE (the default) toggles the track's mute,
//              SOLO toggles its solo. Each press toggles, so mutes can be set and cleared while the key is held.
//   SET SLICE  while the slice editor is open the pads are the selected track's slices in every mode (the pad's
//              slice is the one the editor selects, ShellPort::sliceHit): in PLAY the pad would select a track. The
//              keys keep their mode for after; MUTE held and the mute latch stay as they are.
//   MUTE + TRACK mute latch (freesp16): hold MUTE, press and hold TRACK, tap pads (a tap again drops the pad), let go
//              of both: while the sequencer plays, the picked tracks are armed — a muted one to unmute, the others to
//              mute — and change at the end of the playing pass, whatever the pattern length (domain::Performer::
//              armMutes); stopped, they change at once. The gesture starts from what is armed, so it also edits an
//              armed set; picking no pad disarms all. The pads never sound meanwhile (MUTE to the engine)
//
// The chords (SHIFT + pad, MUTE + pad, MUTE + SHIFT + pad, PATTERN + pad) are KeyChords rows; InputRouter calls
// muteHeldPad / muteOthers / pause for them. Releases always go to the engine (it releases the note the press
// started). Message thread.
#pragma once

#include "core/Limits.h"
#include "deck/hal/Controls.h"
#include "domain/Performer.h"

#include <array>
#include <cstdint>

namespace surface
{
class ShellPort;

class PadModes
{
public:
    PadModes(domain::Performer& perf, ShellPort& shell) noexcept;

    // 0 = IMMEDIATELY (a mode key switches on press); > 0 = the key must be held that long (OVER 1sec).
    void setModeHoldMs(double ms) noexcept;
    // A pad-mode key press / release; true = consumed (always, for the four keys).
    bool modeKey(hal::Control key, bool pressed, double nowMs);
    // A pad press (velocity raw) or release in the current mode.
    void pad(int pad, int velocity, bool pressed, double nowMs);
    // A pad pressed while MUTE is held: HOLD MUTE + PAD (`pads.muteHold`, own) — SOLO toggles that track's solo, MUTE
    // (the default) its mute. The pads never sound meanwhile (post: MUTE to the engine while the key is down).
    void setHoldMuteSolo(bool on) noexcept { holdMuteSolo_ = on; }
    bool holdMuteSolo() const noexcept { return holdMuteSolo_; }
    void muteHeldPad(int pad);
    // Chord actions on a pad press.
    void muteOthers(int pad, double nowMs);
    // A note the track sounded (the sequencer's, a MIDI key's): its lamp flash and the HOME tile's (the router's
    // hits counter drives it — the router is the only place every sounded note passes).
    void noteHit(int track, double nowMs, int velocity = 0);
    void pause(int pad, int velocity, double nowMs); // SHIFT + pad: the engine pauses that track
    void usedWhileHeld() noexcept { holdUsed_ = true; } // a chord used a pad while MUTE was held
    // Once per UI frame: the held mode key's hold time; the selection made elsewhere (rotary, HOME) to the engine.
    void tick(double nowMs);
    void sync();

    domain::PadMode mode() const noexcept { return mode_; }
    // The mode the pads work in now: the keys', or SLICE while SET SLICE is open, or MUTE while MUTE is held or the
    // mute latch is open. What the engine gets (post) and the pads' lamps follow.
    domain::PadMode effective() const noexcept;
    // Mute latch: the MUTE + TRACK gesture is open; the pads picked in it (bit t = track t); blink phases.
    bool latching() const noexcept { return latching_; }
    std::uint16_t latchPicked() const noexcept { return latchPick_; }
    double latchSinceMs() const noexcept { return latchSinceMs_; }
    double armSinceMs() const noexcept { return armSinceMs_; }
    bool muteHeld() const noexcept { return muteDown_; }
    double muteHeldSinceMs() const noexcept { return muteDown_ ? muteDownMs_ : -1.0; }
    // The track of pad `pad`'s lamp: SLICE / SCALE show the selected track on every pad.
    bool padsShowSelected() const noexcept
    {
        if (muteDown_ || latching_)
            return false;
        return effective() == domain::PadMode::Slice || mode_ == domain::PadMode::Scale;
    }
    double lastTrackHitMs(int track) const noexcept { return lastHit_[static_cast<std::size_t>(track & (core::kTracks - 1))]; }
    double lastPadHitMs(int pad) const noexcept { return lastPadHit_[static_cast<std::size_t>(pad & (core::kPads - 1))]; }

private:
    void onModeKey(domain::PadMode m);
    void onMuteKey(bool pressed, double nowMs); // press: the hold starts; release: a used hold restores the mode
    void onTrackKeyWhileMute(bool pressed, double nowMs); // mute latch: TRACK while MUTE is held
    void endLatch(double nowMs);                         // both keys up: arm (or change at once when stopped)
    void post(); // effective() to the engine
    void select(int track);
    bool selectedIsNoteTrack() const noexcept;
    void hit(int track, int pad, double nowMs, int velocity = 0);
    // A note the track sounded (the sequencer's, a MIDI key's): its lamp flash and the HOME tile's (the router's
    // hits counter drives it — the router is the only place every sounded note passes).

    domain::Performer& perf_;
    ShellPort& shell_;
    domain::PadMode mode_ = domain::PadMode::Play;
    domain::PadMode posted_ = domain::PadMode::Play; // what the engine was last given (the Performer starts in PLAY)
    double holdMs_ = 0;
    domain::PadMode heldMode_ = domain::PadMode::Play; // the key held under OVER 1sec (Play = none)
    double heldSinceMs_ = -1;
    bool muteDown_ = false, holdUsed_ = false; // MUTE is down; a pad was used under it
    bool holdMuteSolo_ = false;                // HOLD MUTE + PAD: SOLO, else MUTE
    domain::PadMode modeBeforeMute_ = domain::PadMode::Play;
    double muteDownMs_ = 0;
    bool latching_ = false, trackDown_ = false; // mute latch: the gesture is open; TRACK is held in it
    std::uint16_t latchPick_ = 0;
    double latchSinceMs_ = 0, armSinceMs_ = 0;
    int postedSelection_ = -1;
    std::array<double, core::kTracks> lastHit_ {};
    std::array<double, core::kPads> lastPadHit_ {};
};
} // namespace surface
