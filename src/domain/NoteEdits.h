// The notes' ("as played") edits of one track of a pattern (v1's MIDI-recording semantics, ported into the v2
// command bus): each call is one undo step (a whole-pattern edit::SetValue, exact undo; consecutive drags of one
// gesture coalesce). Notes are kept sorted by (start, track, note), no duplicates. Message thread only.
//
//   addNote         inserts (sorted); false = an exact duplicate
//   removeNote      the note at `index` (the roll's selection) goes
//   moveNote        re-pitches and/or re-times; true when something moved
//   setNoteLength   the note's length in ticks (1 … up to the pattern's end)
//   setNoteVelocity 1–127
//   quantizeNotes   every start onto the grid (gridTicks: 30 = 1/32 … 1920 = 1/1; triplets 40/80/160), swing
//                   −50…+50 % moves every odd grid position (k·grid, odd k) back (negative) or forward (positive)
//                   by swing% × grid/2; returns the moved count
//   clearNotesOfSteps  the notes whose start step is in `steps` (bit s = step s) — CLEAR TRIGGERS of that track;
//                      returns the removed count
//   clearNotes      every note of the track in the pattern
#pragma once

#include "domain/StepEdits.h" // TrackPattern
#include "edit/Commands.h"     // Coalesce
#include "model/Pattern.h"

#include <cstdint>
#include <vector>

namespace domain
{
// The pure rewrites (tests, previews): applied in place, keeping the invariants (sorted, no duplicates, in range).
void insertNote(model::Pattern&, const model::Note&);
bool removeNoteAt(model::Pattern&, int track, int index);
int replaceNear(model::Pattern&, int track, const model::Note& n, int replayTicks); // overdub: replaces within
int quantizeNoteStart(int start, int gridTicks, int swingPercent, int lengthSteps) noexcept;
int clearStepsNotes(model::Pattern&, int track, std::uint64_t steps);
int clearTrackNotes(model::Pattern&, int track);

bool addNote(edit::CommandBus&, TrackPattern, const model::Note&, edit::Coalesce c = edit::Coalesce::No);
bool removeNote(edit::CommandBus&, TrackPattern, int index);
bool moveNote(edit::CommandBus&, TrackPattern, int index, int note, int startTicks,
              edit::Coalesce c = edit::Coalesce::Yes);
bool setNoteLength(edit::CommandBus&, TrackPattern, int index, int lengthTicks,
                   edit::Coalesce c = edit::Coalesce::Yes);
bool setNoteVelocity(edit::CommandBus&, TrackPattern, int index, int velocity,
                     edit::Coalesce c = edit::Coalesce::Yes);
// Every note of the track rotates by `detents` steps inside the pattern (wrap, the sub-step place kept): the
// roll's whole-notes shift. Consecutive detents are one undo step.
bool shiftNotes(edit::CommandBus&, TrackPattern, int detents);
// Every note of the track moves by `detents` semitones (clamped 0–127; SHIFT + the SHIFT knob's transpose).
int transposeNotes(edit::CommandBus&, TrackPattern, int detents);
int quantizeNotes(edit::CommandBus&, TrackPattern, int gridTicks, int swingPercent);
int clearNotesOfSteps(edit::CommandBus&, TrackPattern, std::uint64_t steps);
int clearNotes(edit::CommandBus&, TrackPattern);

// A note track's step key (the panel's, a tap on the SEQUENCE strip): a step without notes gets a note on it (the
// track's NOTE 1 unless `note` ≥ 0), a step with notes loses them; the grid follows (Pattern::syncNoteSteps). False:
// nothing changed.
bool stepNote(edit::CommandBus& bus, TrackPattern at, int step, int note = -1, int velocity = 100);
// The track's NOTE 1 (MIDI / AS-1 / PLUGIN: midi.notes[0]; else 60), what a step key puts on an empty step.
int noteOneOf(const model::Project& project, int scene, int track) noexcept;
} // namespace domain
