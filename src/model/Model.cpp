#include "model/Reflect.h"

#include <algorithm>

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
} // namespace model
