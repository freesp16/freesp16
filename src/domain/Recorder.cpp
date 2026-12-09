#include "domain/Recorder.h"

#include "domain/ModelSlots.h"
#include "domain/NoteEdits.h"

#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "edit/SetValue.h"
#include "engine/EngineEvent.h"
#include "model/Project.h"
#include "params/Params.h"

#include <algorithm>

namespace domain
{
namespace
{
constexpr int kMaxOffset = 23; // StepCell::offset: −23…+23 of 1/24 step
} // namespace

void Recorder::begin()
{
    if (open_ && bus_.inGroup())
        return;
    bus_.beginGroup("RECORD"); // Performer::undoRecordingPass looks for this label
    open_ = true;
}

bool Recorder::onEvent(const engine::EngineEvent& e, int scene, int pattern)
{
    using Kind = engine::EngineEvent::Kind;
    if (e.kind == Kind::RecordedNote)
        return onNote(e, scene, pattern);
    if (e.kind != Kind::RecordedHit && e.kind != Kind::ErasedStep)
        return false;
    if (e.scene >= 0 && e.pattern >= 0) // the pattern the engine recorded into (a hit heard before a switch)
    {
        scene = e.scene;
        pattern = e.pattern;
    }
    const core::SceneIndex s {((scene % core::kScenes) + core::kScenes) % core::kScenes};
    const core::PatternIndex p {((pattern % core::kPatterns) + core::kPatterns) % core::kPatterns};
    const core::TrackIndex t {e.track % core::kTracks};
    const int step = e.step % core::kStepsPerPattern; // the track's own step (TRACK LENGTH: the engine's run step mod)
    const edit::StepAt at {s, p, t, step};
    const auto& sceneNow = bus_.project().scenes[static_cast<std::size_t>(s.value())];
    if (e.kind == Kind::RecordedHit && sceneNow.trackIsNote(t.value()))
        return false; // a note track's hit is its RecordedNote: the note carries the pitch, the grid follows it.
                      // No cell, no NOTE lock: the step looks exactly like a hand-entered one (the same colour).
    begin();
    if (e.kind == Kind::ErasedStep)
    {
        model::StepCell cell = bus_.project().scenes[static_cast<std::size_t>(s.value())]
                                   .patterns[static_cast<std::size_t>(p.value())]
                                   .cells[static_cast<std::size_t>(t.value())][static_cast<std::size_t>(step)];
        if (cell.trig != model::Trig::Off)
        {
            cell.trig = model::Trig::Off;
            bus_.execute(std::make_unique<edit::SetStepCell>(at, cell));
        }
        // The step's notes ("as played") go with their step (v1's erase: the whole step).
        domain::clearNotesOfSteps(bus_, domain::TrackPattern {s.value(), p.value(), t.value()},
                                  std::uint64_t {1} << step);
        ++erased_;
        return true;
    }
    model::StepCell cell;
    cell.trig = model::Trig::Full;
    cell.velocity = static_cast<std::uint8_t>(std::clamp<int>(e.value, 1, 127)); // lint-ok: the MIDI velocity range
    cell.offset = static_cast<std::int8_t>(std::clamp<int>(e.offset24, -kMaxOffset, kMaxOffset));
    bus_.execute(std::make_unique<edit::SetStepCell>(at, cell));
    const auto& track = sceneNow.tracks[static_cast<std::size_t>(t.value())];
    const bool midi = track.type == model::TrackType::Midi || track.type == model::TrackType::As1;
    const bool plugin = track.type == model::TrackType::Plugin;
    if (e.pitched && (midi || plugin || track.type == model::TrackType::Sample))
    {
        // The note the hit played: PITCH = the track's + the semitones; on MIDI / AS-1 NOTE = NOTE 1 + the semitones
        // (the stock's NOTE lock, so a SCALE pad's note is kept and shows on the pads); on a plug-in track PITCH =
        // the semitones (what NoteRouter plays back on the note).
        const auto slot = midi ? model::LockSlot::MidiNote : model::LockSlot::Pitch;
        const auto base = midi     ? static_cast<double>(track.midi.notes[0])
                          : plugin ? 0.0
                                   : params::get(bus_.project(), params::ParamId::PlaybackPitch, core::Scope::ofTrack(s, t)).value_or(0.0);
        const double v = params::forLock(slot)->clamp(base + e.semitones);
        bus_.execute(std::make_unique<edit::SetStepLock>(at, slot, edit::SetStepLock::Lock {v}));
    }
    // A SLICE pad's hit (EngineEvent::slice): the step replays the slice that was heard — the slice-number lock the
    // sequencer's steps carry too (without it every recorded trigger would play from the sample's start).
    if (e.slice >= 0)
    {
        const double v = params::forLock(model::LockSlot::Slice)->clamp(e.slice);
        bus_.execute(std::make_unique<edit::SetStepLock>(at, model::LockSlot::Slice, edit::SetStepLock::Lock {v}));
    }
    ++recorded_;
    return true;
}

// A recorded note ("as played"): its exact ticks go into the pattern, and the grid follows the notes
// (model::Pattern::syncNoteSteps): the step it starts in lights a FULL trigger (the lamps and SCENE MANAGER read the
// grid), with the notes' velocity and their earliest start as its offset; a step the notes have left goes dark again.
// Overdub (v1): a note of the same pitch within a 1/32 replaces the earlier one. One command: the note and its grid.
bool Recorder::onNote(const engine::EngineEvent& e, int scene, int pattern)
{
    if (e.scene >= 0 && e.pattern >= 0)
    {
        scene = e.scene;
        pattern = e.pattern;
    }
    const core::SceneIndex s {((scene % core::kScenes) + core::kScenes) % core::kScenes};
    const core::PatternIndex p {((pattern % core::kPatterns) + core::kPatterns) % core::kPatterns};
    const core::TrackIndex t {e.track % core::kTracks};
    if (e.noteStart >= model::kMaxNoteTicks || e.noteLength < 1)
        return false;
    begin();

    const model::Pattern& now = bus_.project().scenes[static_cast<std::size_t>(s.value())]
                                    .patterns[static_cast<std::size_t>(p.value())];
    const auto noteTracks = bus_.project().scenes[static_cast<std::size_t>(s.value())].noteTrackMask();
    model::Pattern next = now;
    constexpr int kReplayTicks = model::kNoteTicksPerStep / 2;
    const model::Note played {static_cast<std::uint8_t>(t.value()), e.note,
                              static_cast<std::uint8_t>(std::clamp<int>(e.value, 1, 127)), e.noteStart,
                              static_cast<std::uint16_t>(std::min<int>(e.noteLength, model::kMaxNoteTicks - e.noteStart))};
    domain::replaceNear(next, t.value(), played, kReplayTicks);
    next.syncNoteSteps(noteTracks);
    bus_.execute(edit::makeSetValue("RECORD", patternValue(s.value(), p.value()), std::move(next),
                                    edit::Coalesce::No));
    ++recorded_;
    return true;
}

void Recorder::update(bool armed, bool running)
{
    if (! open_)
        return;
    if (! bus_.inGroup())
    {
        open_ = false; // closed elsewhere (SHIFT + REC's undo ends it first)
        return;
    }
    if (! armed || ! running)
    {
        bus_.endGroup();
        open_ = false;
    }
}
} // namespace domain
