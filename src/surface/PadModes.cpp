#include "surface/PadModes.h"

#include "deck/boards/sp16/Controls.h"
#include "surface/ShellPort.h"

namespace surface
{
namespace
{
using domain::PadMode;

PadMode modeOf(hal::Control key) noexcept
{
    switch (key)
    {
    case sp16::Control::PadModeTrack: return PadMode::Track;
    case sp16::Control::PadModeMute: return PadMode::Mute;
    case sp16::Control::PadModeSlice: return PadMode::Slice;
    case sp16::Control::PadModeScale: return PadMode::Scale;
    default: return PadMode::Play;
    }
}
} // namespace

PadModes::PadModes(domain::Performer& perf, ShellPort& shell) noexcept : perf_(perf), shell_(shell)
{
    lastHit_.fill(-1e12);
    lastPadHit_.fill(-1e12);
}

void PadModes::setModeHoldMs(double ms) noexcept
{
    if (ms == holdMs_)
        return;
    holdMs_ = ms < 0 ? 0 : ms;
    heldMode_ = PadMode::Play;
}

domain::PadMode PadModes::effective() const noexcept
{
    if (muteDown_ || latching_)
        return PadMode::Mute;
    // SET SLICE: the pads are the selected track's slices, whatever the mode keys say — the slice a pad plays is
    // the one the editor selects (in PLAY the pad would select a track instead). The keys keep their mode for after.
    if (mode_ != PadMode::Slice && shell_.showing(Destination::SetSlice) && ! selectedIsNoteTrack())
        return PadMode::Slice;
    return mode_;
}

void PadModes::post()
{
    posted_ = effective();
    perf_.setPadMode(posted_);
}

bool PadModes::selectedIsNoteTrack() const noexcept
{
    return perf_.track(perf_.currentScene(), shell_.selectedTrack()).noteTrack;
}

void PadModes::sync()
{
    // "SLICE mode cannot be used for MIDI tracks" (manual p.49): a note track selected while it is on ends it.
    if ((mode_ == PadMode::Slice || (muteDown_ && modeBeforeMute_ == PadMode::Slice)) && selectedIsNoteTrack())
    {
        if (mode_ == PadMode::Slice)
            mode_ = PadMode::Play;
        if (modeBeforeMute_ == PadMode::Slice)
            modeBeforeMute_ = PadMode::Play;
    }
    // A key changed the mode, the SET SLICE screen opened or closed, a note track was selected: the engine follows.
    if (const auto m = effective(); m != posted_)
    {
        posted_ = m;
        perf_.setPadMode(m);
    }
    const int s = shell_.selectedTrack();
    if (s == postedSelection_)
        return;
    postedSelection_ = s;
    perf_.setSelected(s);
}

void PadModes::select(int track)
{
    shell_.selectTrack(track);
    sync();
}

void PadModes::onModeKey(PadMode m)
{
    if (m == PadMode::Slice && mode_ != PadMode::Slice && selectedIsNoteTrack())
        return; // manual p.49
    mode_ = (m == mode_ || m == PadMode::Play) ? PadMode::Play : m; // UI-104: the lit key turns its mode off
    if (muteDown_ && m != PadMode::Mute)
        modeBeforeMute_ = mode_; // another mode key while MUTE is held: the release keeps it
    post();
}

bool PadModes::modeKey(hal::Control key, bool pressed, double nowMs)
{
    const PadMode m = modeOf(key);
    if (m == PadMode::Play)
        return false;
    if (m == PadMode::Track && ((muteDown_ && pressed) || trackDown_))
    {
        onTrackKeyWhileMute(pressed, nowMs); // mute latch, not TRACK mode
        return true;
    }
    if (m == PadMode::Mute)
    {
        onMuteKey(pressed, nowMs);
        return true;
    }
    if (! pressed)
    {
        if (heldMode_ == m)
            heldMode_ = PadMode::Play; // let go before the hold time: no change
        return true;
    }
    if (holdMs_ > 0)
    {
        heldMode_ = m;
        heldSinceMs_ = nowMs;
    }
    else
        onModeKey(m);
    return true;
}

void PadModes::onMuteKey(bool pressed, double nowMs)
{
    if (pressed)
    {
        if (muteDown_)
            return; // a repeated press without its release
        muteDown_ = true;
        holdUsed_ = false; // a pad under the key makes the release undo the press's mode change
        muteDownMs_ = nowMs;
        modeBeforeMute_ = mode_;
        if (holdMs_ > 0)
        {
            heldMode_ = PadMode::Mute;
            heldSinceMs_ = nowMs;
            post();
        }
        else
            onModeKey(PadMode::Mute);
        return;
    }
    if (! muteDown_)
        return;
    muteDown_ = false;
    if (latching_ && ! trackDown_)
        endLatch(nowMs);
    if (heldMode_ == PadMode::Mute)
        heldMode_ = PadMode::Play;
    if (holdUsed_)
        mode_ = modeBeforeMute_; // a hold gesture, not a mode change
    post();
}

void PadModes::onTrackKeyWhileMute(bool pressed, double nowMs)
{
    if (! pressed)
    {
        trackDown_ = false;
        if (! muteDown_)
        {
            endLatch(nowMs);
            post(); // MUTE went up first: the pads play in their own mode again
        }
        return;
    }
    if (trackDown_)
        return; // a repeated press without its release
    trackDown_ = true;
    if (latching_)
        return; // TRACK again within the same gesture (MUTE still held)
    latching_ = true;
    holdUsed_ = true;          // the MUTE release restores the mode the press found
    heldMode_ = PadMode::Play; // OVER 1sec: the held MUTE key no longer switches the mode
    latchPick_ = static_cast<std::uint16_t>(perf_.armedToMute() | perf_.armedToUnmute()); // edit what is armed
    latchSinceMs_ = nowMs;
    post();
}

void PadModes::endLatch(double nowMs)
{
    latching_ = false;
    const bool hadArmed = perf_.muteArmed();
    perf_.armMutes(perf_.currentScene(), latchPick_);
    latchPick_ = 0;
    if (! hadArmed && perf_.muteArmed())
        armSinceMs_ = nowMs;
}

void PadModes::tick(double nowMs)
{
    if (heldMode_ != PadMode::Play && nowMs - heldSinceMs_ >= holdMs_)
    {
        const auto m = heldMode_;
        heldMode_ = PadMode::Play;
        onModeKey(m);
    }
    sync();
}

void PadModes::hit(int track, int pad, double nowMs, int velocity)
{
    lastHit_[static_cast<std::size_t>(track & (core::kTracks - 1))] = nowMs;
    lastPadHit_[static_cast<std::size_t>(pad & (core::kPads - 1))] = nowMs;
    shell_.trackHit(track, nowMs, velocity);
}

void PadModes::noteHit(int track, double nowMs, int velocity)
{
    lastHit_[static_cast<std::size_t>(track & (core::kTracks - 1))] = nowMs;
    shell_.trackHit(track, nowMs, velocity);
}

void PadModes::pad(int pad, int velocity, bool pressed, double nowMs)
{
    if (pad < 0 || pad >= core::kPads)
        return;
    sync();
    if (! pressed)
    {
        perf_.padRelease(pad); // the engine releases what the press started
        return;
    }
    if (latching_) // MUTE + TRACK: pick / drop the pad's track, never a sound
    {
        latchPick_ = static_cast<std::uint16_t>(latchPick_ ^ (1u << pad));
        return;
    }
    if (muteDown_)
    {
        muteHeldPad(pad);
        return;
    }
    switch (effective())
    {
    case PadMode::Play:
    case PadMode::Track:
        select(pad); // pad n plays and selects track n
        if (perf_.padPress(pad, velocity) > 0)
            hit(pad, pad, nowMs, velocity);
        break;
    case PadMode::Mute: perf_.toggleMute(perf_.currentScene(), pad); break;
    case PadMode::Slice:
        if (perf_.padPress(pad, velocity) > 0)
            hit(shell_.selectedTrack(), pad, nowMs, velocity);
        shell_.sliceHit(pad, nowMs); // the SET SLICE screen selects the slice this pad stands for
        break;
    case PadMode::Scale:
        if (const int step = shell_.heldStep(); step > 0) // a held step key: the pad's note lands on that step
            perf_.writeNoteAt(perf_.currentScene(), perf_.currentPattern(), shell_.selectedTrack(), step - 1, pad,
                              velocity);
        if (perf_.padPress(pad, velocity) > 0)
            hit(shell_.selectedTrack(), pad, nowMs, velocity);
        break;
    }
}

void PadModes::muteHeldPad(int pad)
{
    holdUsed_ = true;
    if (heldMode_ == PadMode::Mute)
        heldMode_ = PadMode::Play; // OVER 1sec: the held key no longer switches the mode
    if (holdMuteSolo_)
        perf_.toggleSolo(perf_.currentScene(), pad);
    else
        perf_.toggleMute(perf_.currentScene(), pad); // the MIXER's track.mute, as the MUTE mode's pad
}

void PadModes::muteOthers(int pad, double nowMs)
{
    (void) nowMs;
    if (muteDown_)
    {
        holdUsed_ = true;
        if (heldMode_ == PadMode::Mute)
            heldMode_ = PadMode::Play;
    }
    perf_.muteOthers(perf_.currentScene(), pad);
}

void PadModes::pause(int pad, int velocity, double nowMs)
{
    (void) nowMs;
    sync();
    perf_.padPress(pad, velocity); // with SHIFT held the engine pauses that track (A p.89); the release pairs it
}
} // namespace surface
