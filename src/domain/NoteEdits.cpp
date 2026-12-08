#include "domain/NoteEdits.h"

#include "domain/ModelSlots.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "model/Project.h"

#include <algorithm>
#include <cmath>

namespace domain
{
namespace
{
const model::Pattern& patternOf(const model::Project& p, TrackPattern at) noexcept
{
    return p.scenes[static_cast<std::size_t>(at.scene & (core::kScenes - 1))]
        .patterns[static_cast<std::size_t>(at.pattern & (core::kPatterns - 1))];
}

model::Pattern withNotes(edit::CommandBus& bus, TrackPattern at)
{
    return patternOf(bus.project(), at);
}

// Every notes' edit goes out through here: the grid of the scene's note tracks follows the notes first
// (model::Pattern::syncNoteSteps), so a step lights exactly while a note starts in it and nowhere else.
void commit(edit::CommandBus& bus, TrackPattern at, model::Pattern next, std::string_view label, edit::Coalesce c)
{
    next.syncNoteSteps(bus.project().scenes[static_cast<std::size_t>(at.scene & (core::kScenes - 1))].noteTrackMask());
    bus.execute(edit::makeSetValue(label, patternValue(at.scene, at.pattern), std::move(next), c));
}

int stepOf(int startTicks) noexcept { return startTicks / model::kNoteTicksPerStep; }
} // namespace

// ---- pure rewrites ----

void insertNote(model::Pattern& p, const model::Note& n)
{
    const auto it = std::lower_bound(p.notes.begin(), p.notes.end(), n, model::Note::before);
    if (it != p.notes.end() && *it == n)
        return;
    p.notes.insert(it, n);
}

bool removeNoteAt(model::Pattern& p, int track, int index)
{
    int i = 0;
    for (auto it = p.notes.begin(); it != p.notes.end(); ++it)
        if (it->track == static_cast<std::uint8_t>(track))
        {
            if (i++ == index)
            {
                p.notes.erase(it);
                return true;
            }
        }
    return false;
}

// Overdub (v1): a note of the same pitch played within `replayTicks` of a recorded one replaces it; further away
// it is a new note. Returns the index the note ended at (−1: inserted nothing).
int replaceNear(model::Pattern& p, int track, const model::Note& n, int replayTicks)
{
    const auto t = static_cast<std::uint8_t>(track & (core::kTracks - 1));
    for (auto it = p.notes.begin(); it != p.notes.end(); ++it)
    {
        if (it->start > n.start + replayTicks)
            break;
        if (it->track == t && it->note == n.note && std::abs(n.start - it->start) < replayTicks)
        {
            *it = n;
            std::sort(p.notes.begin(), p.notes.end(), model::Note::before);
            return static_cast<int>(it - p.notes.begin());
        }
    }
    insertNote(p, n);
    for (int i = 0; i < static_cast<int>(p.notes.size()); ++i)
        if (p.notes[static_cast<std::size_t>(i)] == n)
            return i;
    return -1;
}

// The quantised start of `start` on a grid of `gridTicks` with swing: even grid points stay, odd ones move by
// swing% × grid/2 (positive = later, negative = earlier), clipped into the pattern.
int quantizeNoteStart(int start, int gridTicks, int swingPercent, int lengthSteps) noexcept
{
    if (gridTicks < 1)
        gridTicks = 1;
    const int span = std::max(1, lengthSteps) * model::kNoteTicksPerStep;
    const int k = static_cast<int>(std::llround(static_cast<double>(start) / gridTicks));
    int moved = k * gridTicks;
    if ((k & 1) != 0 && swingPercent != 0)
        moved += static_cast<int>(std::llround(swingPercent / 100.0 * gridTicks / 2.0));
    if (moved >= span)
        return 0; // a note the pattern's end leans past it lands on the next bar's downbeat: the pattern's start
    return std::clamp(moved, 0, std::max(0, span - 1));
}

int clearStepsNotes(model::Pattern& p, int track, std::uint64_t steps)
{
    const auto t = static_cast<std::uint8_t>(track & (core::kTracks - 1));
    const auto n = std::erase_if(p.notes, [&](const model::Note& note) {
        return note.track == t && stepOf(note.start) < core::kStepsPerPattern && (steps >> stepOf(note.start) & 1u) != 0;
    });
    return static_cast<int>(n);
}

int clearTrackNotes(model::Pattern& p, int track)
{
    const auto t = static_cast<std::uint8_t>(track & (core::kTracks - 1));
    const auto n = std::erase_if(p.notes, [t](const model::Note& note) { return note.track == t; });
    return static_cast<int>(n);
}

// ---- commands ----

bool addNote(edit::CommandBus& bus, TrackPattern at, const model::Note& n, edit::Coalesce c)
{
    auto p = withNotes(bus, at);
    const int count = static_cast<int>(p.notes.size());
    insertNote(p, n);
    if (static_cast<int>(p.notes.size()) == count)
        return false;
    commit(bus, at, std::move(p), "NOTE", c);
    return true;
}

bool removeNote(edit::CommandBus& bus, TrackPattern at, int index)
{
    auto p = withNotes(bus, at);
    if (! removeNoteAt(p, at.track, index))
        return false;
    commit(bus, at, std::move(p), "NOTE", edit::Coalesce::No);
    return true;
}

bool moveNote(edit::CommandBus& bus, TrackPattern at, int index, int note, int startTicks, edit::Coalesce c)
{
    auto p = withNotes(bus, at);
    int i = 0;
    for (auto& n : p.notes)
    {
        if (n.track != static_cast<std::uint8_t>(at.track & (core::kTracks - 1)))
            continue;
        if (i++ != index)
            continue;
        n.note = static_cast<std::uint8_t>(std::clamp(note, 0, 127));
        n.start = static_cast<std::uint16_t>(std::clamp(startTicks, 0, model::kMaxNoteTicks - 1));
        std::sort(p.notes.begin(), p.notes.end(), model::Note::before);
        p.notes.erase(std::unique(p.notes.begin(), p.notes.end()), p.notes.end());
        commit(bus, at, std::move(p), "NOTE", c);
        return true;
    }
    return false;
}

bool setNoteLength(edit::CommandBus& bus, TrackPattern at, int index, int lengthTicks, edit::Coalesce c)
{
    auto p = withNotes(bus, at);
    int i = 0;
    for (auto& n : p.notes)
    {
        if (n.track != static_cast<std::uint8_t>(at.track & (core::kTracks - 1)))
            continue;
        if (i++ != index)
            continue;
        const int maxLen = model::kMaxNoteTicks - n.start;
        const int len = std::clamp(lengthTicks, 1, maxLen);
        if (n.length == len)
            return false;
        n.length = static_cast<std::uint16_t>(len);
        commit(bus, at, std::move(p), "NOTE LENGTH", c);
        return true;
    }
    return false;
}

bool setNoteVelocity(edit::CommandBus& bus, TrackPattern at, int index, int velocity, edit::Coalesce c)
{
    auto p = withNotes(bus, at);
    int i = 0;
    for (auto& n : p.notes)
    {
        if (n.track != static_cast<std::uint8_t>(at.track & (core::kTracks - 1)))
            continue;
        if (i++ != index)
            continue;
        const int v = std::clamp(velocity, 1, 127);
        if (n.velocity == v)
            return false;
        n.velocity = static_cast<std::uint8_t>(v);
        commit(bus, at, std::move(p), "NOTE VELOCITY", c);
        return true;
    }
    return false;
}

bool shiftNotes(edit::CommandBus& bus, TrackPattern at, int detents)
{
    auto p = withNotes(bus, at);
    const auto t = static_cast<std::uint8_t>(at.track & (core::kTracks - 1));
    const int span = std::max(1, p.length) * model::kNoteTicksPerStep;
    const int shift = ((detents * model::kNoteTicksPerStep) % span + span) % span; // whole steps, wrapped
    bool moved = false;
    for (auto& n : p.notes)
    {
        if (n.track != t)
            continue;
        const int moved_start = static_cast<int>(n.start + shift) % span;
        if (moved_start != n.start)
        {
            n.start = static_cast<std::uint16_t>(moved_start);
            moved = true;
        }
    }
    if (! moved)
        return false;
    std::sort(p.notes.begin(), p.notes.end(), model::Note::before);
    commit(bus, at, std::move(p), "NOTE SHIFT", edit::Coalesce::Yes);
    return true;
}

int transposeNotes(edit::CommandBus& bus, TrackPattern at, int detents)
{
    if (detents == 0)
        return 0;
    auto p = withNotes(bus, at);
    const auto t = static_cast<std::uint8_t>(at.track & (core::kTracks - 1));
    int moved = 0;
    for (auto& n : p.notes)
    {
        if (n.track != t)
            continue;
        const int note = std::clamp(static_cast<int>(n.note) + detents, 0, 127);
        if (note != static_cast<int>(n.note))
        {
            n.note = static_cast<std::uint8_t>(note);
            ++moved;
        }
    }
    if (moved == 0)
        return 0;
    std::sort(p.notes.begin(), p.notes.end(), model::Note::before);
    commit(bus, at, std::move(p), "TRANSPOSE", edit::Coalesce::No);
    return moved;
}

int quantizeNotes(edit::CommandBus& bus, TrackPattern at, int gridTicks, int swingPercent)
{
    auto p = withNotes(bus, at);
    const auto t = static_cast<std::uint8_t>(at.track & (core::kTracks - 1));
    // The grid spans the track's own loop (its TRACK LENGTH, else the pattern's): notes live there, and a hit that
    // leans past its end lands on the next pass's downbeat (tick 0).
    const int steps = p.trackSteps(t);
    int moved = 0;
    for (auto& n : p.notes)
    {
        if (n.track != t)
            continue;
        const int q = quantizeNoteStart(n.start, gridTicks, swingPercent, steps);
        if (q != n.start)
        {
            n.start = static_cast<std::uint16_t>(q);
            ++moved;
        }
    }
    if (moved == 0)
        return 0;
    std::sort(p.notes.begin(), p.notes.end(), model::Note::before);
    p.notes.erase(std::unique(p.notes.begin(), p.notes.end()), p.notes.end());
    commit(bus, at, std::move(p), "QUANTIZE", edit::Coalesce::No);
    return moved;
}

int clearNotesOfSteps(edit::CommandBus& bus, TrackPattern at, std::uint64_t steps)
{
    auto p = withNotes(bus, at);
    const int n = clearStepsNotes(p, at.track, steps);
    if (n != 0)
        commit(bus, at, std::move(p), "CLEAR", edit::Coalesce::No);
    return n;
}

int clearNotes(edit::CommandBus& bus, TrackPattern at)
{
    auto p = withNotes(bus, at);
    const int n = clearTrackNotes(p, at.track);
    if (n != 0)
        commit(bus, at, std::move(p), "CLEAR", edit::Coalesce::No);
    return n;
}

int noteOneOf(const model::Project& project, int scene, int track) noexcept
{
    const auto& sc = project.scenes[static_cast<std::size_t>(((scene % core::kScenes) + core::kScenes) % core::kScenes)];
    if (! sc.trackIsNote(track))
        return 60;
    return std::clamp(sc.tracks[static_cast<std::size_t>(track & (core::kTracks - 1))].midi.notes[0], 0, 127);
}

bool stepNote(edit::CommandBus& bus, TrackPattern at, int step, int note, int velocity)
{
    if (step < 0 || step >= core::kStepsPerPattern)
        return false;
    const auto& project = bus.project();
    const auto& sc = project.scenes[static_cast<std::size_t>(at.scene & (core::kScenes - 1))];
    if (! sc.trackIsNote(at.track))
        return false;
    const auto ti = static_cast<std::uint8_t>(at.track & (core::kTracks - 1));
    auto p = withNotes(bus, at);
    const int start = step * model::kNoteTicksPerStep;
    const auto before = p.notes.size();
    std::erase_if(p.notes, [&](const model::Note& n) {
        return n.track == ti && n.start >= start && n.start < start + model::kNoteTicksPerStep;
    });
    if (p.notes.size() == before) // nothing to take away: the step gets its note
    {
        const int pitch = note >= 0 ? note : noteOneOf(project, at.scene, at.track);
        insertNote(p, model::Note {ti, static_cast<std::uint8_t>(std::clamp(pitch, 0, 127)),
                                   static_cast<std::uint8_t>(std::clamp(velocity, 1, 127)),
                                   static_cast<std::uint16_t>(start), model::kNoteTicksPerStep});
        // A HALF / PARAM cell of the step is the player's own: the note joins it, the cell stays until the sync.
        auto& cell = p.cells[static_cast<std::size_t>(ti)][static_cast<std::size_t>(step)];
        if (cell.trig == model::Trig::Half || cell.trig == model::Trig::Param)
            cell = model::StepCell {}; // the note is the step's sound now: a FULL cell follows from it
    }
    commit(bus, at, std::move(p), "NOTE", edit::Coalesce::No);
    return true;
}
} // namespace domain
