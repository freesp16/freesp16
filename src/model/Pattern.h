// Patterns, step cells and step locks (plan §4.1). A pattern always holds 16 tracks × 64 cells; `length` only limits
// playback. Locks are sparse, one record per locked (step, track, slot), kept sorted.
#pragma once

#include "core/Limits.h"
#include "model/Enums.h"
#include "model/Unknown.h"

#include <array>
#include <cstdint>
#include <tuple>
#include <vector>

namespace model
{
struct StepCell // 4 bytes: 16 × 64 cells × 16 patterns × 16 scenes = 1 MB a project
{
    Trig trig = Trig::Off;
    std::uint8_t velocity = 127; // 1–127
    std::int8_t offset = 0;      // micro timing, 1/24 step units (−23…+23)
    std::uint8_t retrig = 0;     // per-step retrigger count (0 = off)
    bool empty() const noexcept { return trig == Trig::Off; }
    friend bool operator== (const StepCell&, const StepCell&) = default;
};
static_assert(sizeof(StepCell) == 4);

struct StepLock
{
    std::uint8_t step = 0, track = 0;
    LockSlot slot = LockSlot::Volume;
    double value = 0.0; // the locked parameter's value, in its ParamSpec unit (frames stay exact)
    LockChange change = LockChange::Revert;
    friend bool operator== (const StepLock&, const StepLock&) = default;
    // The order locks are kept in: by step, track, slot.
    static bool before(const StepLock& a, const StepLock& b) noexcept
    {
        return std::tuple(a.step, a.track, a.slot) < std::tuple(b.step, b.track, b.slot);
    }
};

using TrackSteps = std::array<StepCell, core::kStepsPerPattern>;

// One recorded / entered note ("as played", plan §4.1; ported from v1 MidiNote): its exact start within the
// pattern, so playback does not re-apply the grid's swing or a step's offset. Ticks: 480 a quarter, 120 a step
// (1/16); a 64-step pattern spans 7680 ticks.
inline constexpr int kNoteTicksPerQuarter = 480;
inline constexpr int kNoteTicksPerStep = 120;
inline constexpr int kMaxNoteTicks = base::kStepsPerPattern * kNoteTicksPerStep;

struct Note // 8 bytes; ≤ 1024 a pattern
{
    std::uint8_t track = 0;      // 0–15
    std::uint8_t note = 60;      // 0–127 (C5 in the catalogue's C0 = 0 convention)
    std::uint8_t velocity = 100; // 1–127
    std::uint16_t start = 0;     // ticks from the pattern's start
    std::uint16_t length = kNoteTicksPerStep; // ticks, ≥ 1
    friend bool operator== (const Note&, const Note&) = default;
    // The order notes are kept in: by start, then track, then pitch.
    static bool before(const Note& a, const Note& b) noexcept
    {
        return std::tuple(a.start, a.track, a.note) < std::tuple(b.start, b.track, b.note);
    }
};

struct Pattern
{
    int length = 16; // 4–64 (A p.83); files may hold 1–64
    std::array<bool, core::kTracks> trackMutes {}, trackSolos {};
    // TRACK LENGTH: per track 1–64 steps, 0 = the pattern's length. A track with its own length runs free across the
    // pattern's passes (trackStep); a pattern change starts every track again (the pattern is the master clock).
    std::array<int, core::kTracks> trackLength {};
    std::array<TrackSteps, core::kTracks> cells {}; // cells[track][step] (track-major, as the stock StepData)
    std::vector<StepLock> locks {};                 // sorted by (step, track, slot), no duplicates
    // XFADER: the tracks in the crossfader's group B (the others are in A); a pattern never set: 9–16 in B.
    std::array<bool, core::kTracks> xfadeB {false, false, false, false, false, false, false, false,
                                            true,  true,  true,  true,  true,  true,  true,  true};
    std::vector<Note> notes {};                     // sorted by (start, track, note), no duplicates
    Unknown unknown {};
    friend bool operator== (const Pattern&, const Pattern&) = default;

    // Track t's steps: its TRACK LENGTH, else the pattern's length (1–64).
    int trackSteps(int t) const noexcept;
    // The track's step at run step g (pass × length + step from the run's start): a track with its own length runs
    // free across the passes (g mod its length), the others play the pattern's step (g mod the pattern's length).
    int trackStep(int t, long long g) const noexcept
    {
        const long long n = trackSteps(t);
        return static_cast<int>((g % n + n) % n);
    }

    const StepLock* lock(int step, int track, LockSlot slot) const noexcept;
    void setLock(StepLock lock);
    bool clearLock(int step, int track, LockSlot slot);
    // Restores the notes' invariants in place (after a load or a bulk edit): drop out-of-range, clip lengths,
    // sort by (start, track, note), drop duplicates.
    void sanitizeNotes();
    // The notes of track `t` that start inside step `s` (0-based).
    int notesStartingAt(int track, int step) const noexcept;
    // A note track's grid follows its notes (bit t of `noteTracks` = track t is a note track): every step that
    // starts a note of the track holds a FULL cell (the notes' top velocity, their earliest start as its offset),
    // a FULL cell of a step that starts none is cleared. HALF and PARAM cells are left alone.
    void syncNoteSteps(std::uint16_t noteTracks) noexcept;
};
} // namespace model
