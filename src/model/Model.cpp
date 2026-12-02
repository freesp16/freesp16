#include "model/Reflect.h"

#include <algorithm>
#include <cstdint>

namespace model
{
// Every struct of fields.def: positive unique tags, every member listed.
#define APP_MODEL_STRUCT(S)                                                                                            \
    static_assert(detail::tagsValid<S>(), "fields.def: " #S " has a tag <= 0 or a tag used twice");                   \
    static_assert(reflectionComplete<S>(), "fields.def: " #S " has a member that is not in the table (or one too many)");
#define APP_FIELD(S, m, tag, param)
#define APP_MODEL_END(S)
#include "model/fields.def"
#undef APP_MODEL_STRUCT
#undef APP_FIELD
#undef APP_MODEL_END

int Pattern::trackSteps(int t) const noexcept
{
    const int own = t >= 0 && t < core::kTracks ? trackLength[static_cast<std::size_t>(t)] : 0;
    return std::clamp(own > 0 ? own : length, 1, core::kStepsPerPattern);
}

const StepLock* Pattern::lock(int step, int track, LockSlot slot) const noexcept
{
    const StepLock key {static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(track), slot, 0.0, {}};
    const auto it = std::lower_bound(locks.begin(), locks.end(), key, StepLock::before);
    if (it == locks.end() || StepLock::before(key, *it))
        return nullptr;
    return &*it;
}

void Pattern::setLock(StepLock l)
{
    const auto it = std::lower_bound(locks.begin(), locks.end(), l, StepLock::before);
    if (it != locks.end() && ! StepLock::before(l, *it))
        *it = l;
    else
        locks.insert(it, l);
}

bool Pattern::clearLock(int step, int track, LockSlot slot)
{
    const StepLock key {static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(track), slot, 0.0, {}};
    const auto it = std::lower_bound(locks.begin(), locks.end(), key, StepLock::before);
    if (it == locks.end() || StepLock::before(key, *it))
        return false;
    locks.erase(it);
    return true;
}

// The notes' invariants, restored in place after a load or any bulk edit: every note inside the pattern's span,
// velocity 1–127, length ≥ 1 (clipped at the span's end), no duplicates, the (start, track, note) order.
void Pattern::sanitizeNotes()
{
    notes.erase(std::remove_if(notes.begin(), notes.end(),
                   [](const Note& n) {
                       return n.track >= base::kTracks || n.note > 127 || n.velocity == 0 ||
                              n.start >= kMaxNoteTicks;
                   }),
        notes.end());
    for (auto& n : notes)
    {
        n.track = static_cast<std::uint8_t>(std::min<int>(n.track, base::kTracks - 1));
        n.note = static_cast<std::uint8_t>(std::min<int>(n.note, 127));
        n.velocity = static_cast<std::uint8_t>(std::clamp<int>(n.velocity, 1, 127));
        n.length = static_cast<std::uint16_t>(
            std::clamp<int>(n.length, 1, static_cast<int>(kMaxNoteTicks) - static_cast<int>(n.start)));
    }
    std::sort(notes.begin(), notes.end(), Note::before);
    notes.erase(std::unique(notes.begin(), notes.end()), notes.end());
}

int Pattern::notesStartingAt(int track, int step) const noexcept
{
    const int lo = step * kNoteTicksPerStep;
    int n = 0;
    for (const auto& note : notes)
        if (note.track == track && note.start >= lo && note.start < lo + kNoteTicksPerStep)
            ++n;
    return n;
}

// A note track's grid follows its notes: every step that starts a note holds a FULL cell (the lamps, SCENE MANAGER and
// the step keys read the grid; the engine leaves such a step to the notes), every FULL cell of a step that starts no
// note is cleared. The cell's velocity is its notes' top and its offset their earliest start's, so a FULL cell written
// by hand and the grid it is derived from read alike. HALF and PARAM cells are the player's own (a PARAM cell carries
// locks without a note) and are left alone. The track's notes must be sorted (sanitizeNotes / the edits keep them so).
void Pattern::syncNoteSteps(std::uint16_t noteTracks) noexcept
{
    for (int t = 0; t < base::kTracks; ++t)
    {
        if ((noteTracks >> t & 1u) == 0)
            continue;
        const auto ti = static_cast<std::size_t>(t);
        std::int8_t offset[base::kStepsPerPattern] {};
        std::uint8_t top[base::kStepsPerPattern] {};
        std::int8_t seen[base::kStepsPerPattern] {};
        for (const auto& n : notes)
        {
            if (n.track != t)
                continue;
            const int s = n.start / kNoteTicksPerStep;
            if (s >= base::kStepsPerPattern)
                continue;
            if (seen[s] == 0 || n.start % kNoteTicksPerStep < offset[s])
                offset[s] = static_cast<std::int8_t>((n.start % kNoteTicksPerStep) * 24 / kNoteTicksPerStep);
            top[s] = std::max(top[s], n.velocity);
            seen[s] = 1;
        }
        for (int s = 0; s < base::kStepsPerPattern; ++s)
        {
            auto& c = cells[ti][static_cast<std::size_t>(s)];
            if (seen[s] != 0)
            {
                c.trig = Trig::Full;
                c.velocity = top[s];
                c.offset = offset[s];
            }
            else if (c.trig == Trig::Full)
                c = StepCell {};
        }
    }
}

const SampleRef* Project::sample(std::string_view id) const noexcept
{
    for (const auto& s : samples)
        if (s.id == id)
            return &s;
    return nullptr;
}

std::unique_ptr<Project> newProject()
{
    auto p = std::make_unique<Project>();
    for (int s = 0; s < core::kScenes; ++s)
    {
        auto& scene = p->scenes[static_cast<std::size_t>(s)];
        scene.colour = s % kPaletteColours;
        for (int t = 0; t < core::kTracks; ++t)
            scene.tracks[static_cast<std::size_t>(t)].colour = t % kPaletteColours;
    }
    return p;
}

namespace
{
// engine::notes::isNoteTrack's rule (TrackSettings.h): MIDI, AS-1 and PLUGIN tracks play their notes as written.
constexpr bool noteTrack(TrackType t) noexcept
{
    return t == TrackType::Midi || t == TrackType::As1 || t == TrackType::Plugin;
}
} // namespace

std::uint16_t Scene::noteTrackMask() const noexcept
{
    std::uint16_t m = 0;
    for (int t = 0; t < base::kTracks; ++t)
        if (noteTrack(tracks[static_cast<std::size_t>(t)].type))
            m = static_cast<std::uint16_t>(m | (1u << t));
    return m;
}

bool Scene::trackIsNote(int t) const noexcept
{
    return t >= 0 && t < base::kTracks && noteTrack(tracks[static_cast<std::size_t>(t)].type);
}
} // namespace model
