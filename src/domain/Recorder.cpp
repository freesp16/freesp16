#include "domain/Recorder.h"

#include "domain/NoteEdits.h"

#include "edit/CommandBus.h"
#include "edit/Commands.h"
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
        domain::clearNotesOfSteps(bus_, at, std::uint64_t {1} << step);
        ++erased_;
        return true;
    }
    model::StepCell cell;
    cell.trig = model::Trig::Full;
    cell.velocity = static_cast<std::uint8_t>(std::clamp<int>(e.value, 1, 127)); // lint-ok: the MIDI velocity range
    cell.offset = static_cast<std::int8_t>(std::clamp<int>(e.offset24, -kMaxOffset, kMaxOffset));
    bus_.execute(std::make_unique<edit::SetStepCell>(at, cell));
    const auto& track = bus_.project().scenes[static_cast<std::size_t>(s.value())].tracks[static_cast<std::size_t>(t.value())];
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
    ++recorded_;
    return true;
}

// A recorded note ("as played"): its exact ticks go into the pattern; the step it starts in gets a FULL trigger
// (the lamps and SCENE MANAGER read the grid). Overdub (v1): a note of the same pitch within a 1/32 replaces the
// earlier one; if that one sat on another step and none is left there, the orphaned trigger is cleared.
bool Recorder::onNote(const engine::EngineEvent& e, int scene, int pattern)
{
    if (e.scene >= 0 && e.pattern >= 0)
    {
        scene = e.scene;
        pattern = e.pattern;
    }
    const base::SceneIndex s {((scene % base::kScenes) + base::kScenes) % base::kScenes};
    const base::PatternIndex p {((pattern % base::kPatterns) + base::kPatterns) % base::kPatterns};
    const base::TrackIndex t {e.track % base::kTracks};
    const TrackPattern at {s.value(), p.value(), t.value()};
    begin();

    // Overdub: replace a same-pitch note played within a 1/32 (kReplayTicks) of this one; else add.
    auto next = bus_.project().scenes[static_cast<std::size_t>(s.value())]
                    .patterns[static_cast<std::size_t>(p.value())];
    constexpr int kReplayTicks = model::kNoteTicksPerStep / 2;
    model::Note note {static_cast<std::uint8_t>(t.value()), e.note,
                      static_cast<std::uint8_t>(std::clamp<int>(e.value, 1, 127)),
                      e.noteStart, e.noteLength};
    const int replaced = domain::replacedNear(next, t.value(), note, kReplayTicks);
    const int oldStart = replaced >= 0
                             ? static_cast<int>(
                                 next.notes[static_cast<std::size_t>(replaced)].start)
                             : -1;
    domain::insertOrReplace(next, t.value(), note, kReplayTicks);
    // The step approximation: a FULL trigger on the note's step, unless that step already holds one of the track.
    const int step = e.noteStart / model::kNoteTicksPerStep;
    if (step >= 0 && step < base::kStepsPerPattern)
    {
        auto& cell = next.cells[static_cast<std::size_t>(t.value())][static_cast<std::size_t>(step)];
        cell.trig = model::Trig::Full;
        cell.velocity = note.velocity;
        const int off24 = static_cast<int>(
            std::clamp<int>((e.noteStart - step * model::kNoteTicksPerStep) * 24 / model::kNoteTicksPerStep, -23, 23));
        cell.offset = static_cast<std::int8_t>(off24);
        // The replaced note's orphaned step: when it moved to another step and none is left there, clear the cell.
        if (replaced >= 0 && oldStart / model::kNoteTicksPerStep != step)
        {
            const int oldStep = oldStart / model::kNoteTicksPerStep;
            bool left = false;
            for (const auto& n : next.notes)
                left = left || (n.track == note.track && n.start / model::kNoteTicksPerStep == oldStep);
            if (! left)
                next.cells[static_cast<std::size_t>(t.value())][static_cast<std::size_t>(oldStep)] = {};
        }
    }
    bus_.execute(std::make_unique<edit::SetPatternNotes>(base::PatternIndex {p}, s, std::move(next)));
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
