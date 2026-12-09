#include "engine/seq/Sequencer.h"

#include "engine/seq/ScenePatternSwitcher.h"

#include "model/Pattern.h"

#include <algorithm>
#include <cmath>

namespace engine::seq
{
namespace
{
// Membership tolerance in PPQ: constant, so consecutive blocks ([p0 − e, p1 − e)) still tile the timeline exactly.
// It moves an event that lies within 2·10⁻⁵ frames below a block start (accumulated PPQ rounding) into that block.
constexpr double kEpsPpq = 1e-9;
constexpr int kMaxGridPerSegment = 16; // lint-ok: ≥ (block + early + late window) / step at any tempo up to 999 BPM
constexpr float kMinGateSteps = 0.25f;

int floorDiv(double x) noexcept { return static_cast<int>(std::floor(x)); }
long long floorDiv(long long a, long long b) noexcept { return a >= 0 ? a / b : -((-a + b - 1) / b); }
int wrapStep(int n, int len) noexcept
{
    const int s = n % len;
    return s < 0 ? s + len : s;
}
bool laterOff(const auto& a, const auto& b) noexcept { return a.at > b.at; } // min-heap on the frame
} // namespace

Sequencer::Sequencer() noexcept = default;

void Sequencer::clearSuppress() noexcept
{
    suppress_.fill(0);
    suppressNext_.fill(0);
    supBase_ = 0;
}

void Sequencer::advancePass(long long pass) noexcept
{
    if (pass == supBase_)
        return;
    if (pass == supBase_ + 1)
        suppress_ = suppressNext_;
    else
        suppress_.fill(0);
    suppressNext_.fill(0);
    supBase_ = pass;
}

void Sequencer::prepare(double sampleRate) noexcept
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : core::kEngineRate;
    clearSuppress();
    hasPrev_ = false;
    startRequest_ = false;
    numOffs_ = 0;
    blockStart_ = clock_ = 0;
    for (auto& h : held_)
        h.used = false;
}

void Sequencer::setNoteRoot(int scene, int track, int note1) noexcept
{
    noteRoot_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)] =
        static_cast<std::int16_t>(std::clamp(note1, -1, 127));
}

void Sequencer::setNoteGate(int scene, int track, bool held) noexcept
{
    noteGate_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)] =
        held ? std::uint8_t {1} : std::uint8_t {0};
}

void Sequencer::setSwing(int percent) noexcept
{
    // 0 = straight; 50 = the odd step waits half a step (a dotted feel), 75 = three quarters of one.
    swing_ = std::clamp(percent, 0, kMaxSwing) / 100.0 * kStepPpq;
}

void Sequencer::setTrackOffset(int scene, int track, int offset24) noexcept
{
    trackOffset_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)] =
        static_cast<std::int8_t>(std::clamp(offset24, -kOffsetsPerStep, kOffsetsPerStep));
}

void Sequencer::setGateSteps(int scene, int track, float steps) noexcept
{
    const float g = steps == steps && steps > 0.0f ? std::clamp(steps, kMinGateSteps, kMaxGateSteps) : 0.0f;
    gate_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)] = g;
}

float Sequencer::gateOf(float trackGate, const notes::LockSet* locks) noexcept
{
    float locked = 0.0f;
    if (trackGate > 0.0f && locks != nullptr && locks->get(static_cast<int>(model::LockSlot::MidiLength), locked))
        return std::clamp(locked, kMinGateSteps, kMaxGateSteps);
    return trackGate;
}

std::int64_t Sequencer::gateFrames(const notes::NoteEvent& step) const noexcept
{
    if (! playing_ || ppf_ <= 0.0 || (step.kind != notes::NoteKind::On && step.kind != notes::NoteKind::Half))
        return 0;
    // The pattern that emitted it: the old one before a switch boundary in this block.
    const int scene = boundary_ && step.frame < boundaryFrame_ ? prev_.scene : cur_.scene;
    const float gate = gateOf(gate_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(step.track & kTrackMask)],
                              step.locks);
    if (gate <= 0.0f)
        return 0;
    const auto frames = std::llround(static_cast<double>(gate) * kStepPpq / ppf_);
    return frames < 1 ? 1 : frames;
}

void Sequencer::clampOff(std::int32_t noteId, std::int64_t at) noexcept
{
    for (int i = 0; i < numOffs_; ++i)
    {
        auto& o = offs_[static_cast<std::size_t>(i)];
        if (o.noteId != noteId)
            continue;
        if (o.at > at)
        {
            o.at = at < clock_ ? clock_ : at;
            std::make_heap(offs_.begin(), offs_.begin() + numOffs_, laterOff<PendingOff, PendingOff>);
        }
        return;
    }
}

void Sequencer::setRecordArmed(bool armed) noexcept
{
    if (armed_ && ! armed)
        flushHeld(); // the pass ends: held notes close here
    if (armed_ != armed)
        clearSuppress();
    armed_ = armed;
}

void Sequencer::setErase(int track, bool held) noexcept
{
    const auto bit = static_cast<std::uint16_t>(1u << (track & kTrackMask));
    erase_ = static_cast<std::uint16_t>(held ? (erase_ | bit) : (erase_ & ~bit));
}

void Sequencer::push(EngineEvent::Kind kind, int track, int step, int value, int offset24, std::uint8_t origin,
                     RecordPitch pitch, int scene, int pattern, int slice) noexcept
{
    if (events_ == nullptr)
        return;
    EngineEvent e;
    e.kind = kind;
    e.track = static_cast<std::uint8_t>(track & kTrackMask);
    e.step = static_cast<std::uint8_t>(step & (core::kStepsPerPattern - 1));
    e.value = static_cast<std::int16_t>(value);
    e.offset24 = static_cast<std::int8_t>(offset24);
    e.origin = origin;
    e.semitones = pitch.semitones;
    e.pitched = pitch.pitched;
    e.slice = static_cast<std::int8_t>(slice);
    e.scene = static_cast<std::int8_t>(scene);
    e.pattern = static_cast<std::int8_t>(pattern);
    events_->pushEvent(e); // a full queue counts the drop
}

// ---- pending Offs ----

void Sequencer::heapPush(const PendingOff& o) noexcept
{
    offs_[static_cast<std::size_t>(numOffs_++)] = o;
    std::push_heap(offs_.begin(), offs_.begin() + numOffs_, laterOff<PendingOff, PendingOff>);
}

Sequencer::PendingOff Sequencer::heapPop() noexcept
{
    std::pop_heap(offs_.begin(), offs_.begin() + numOffs_, laterOff<PendingOff, PendingOff>);
    return offs_[static_cast<std::size_t>(--numOffs_)];
}

bool Sequencer::pushOff(int track, std::int32_t noteId, int frame, notes::NoteRouter& router) noexcept
{
    notes::NoteEvent e {};
    e.track = static_cast<std::uint8_t>(track & kTrackMask);
    e.kind = notes::NoteKind::Off;
    e.source = notes::NoteSource::Sequencer;
    e.frame = static_cast<std::uint8_t>(std::clamp(frame, 0, kBlockFrames - 1));
    e.noteId = noteId;
    if (router.push(e))
    {
        ++pushed_;
        return true;
    }
    ++routerDropped_;
    return false;
}

void Sequencer::scheduleOff(int track, std::int32_t noteId, std::int64_t at, notes::NoteRouter& router) noexcept
{
    if (at < clock_ && pushOff(track, noteId, static_cast<int>(at - blockStart_), router))
        return; // inside this block
    if (at < clock_)
        at = clock_; // refused: retried at the next block start
    if (numOffs_ == kMaxPendingOffs)
    {
        const PendingOff first = heapPop(); // the earliest one goes now: never lose an Off
        ++offsForced_;
        if (! pushOff(first.track, first.noteId, 0, router))
            heapPush(first); // the router is full too: this one waits (the new one replaces nothing)
        if (numOffs_ == kMaxPendingOffs)
        {
            pushOff(track, noteId, kBlockFrames - 1, router); // no room at all: end it with this block
            return;
        }
    }
    heapPush({at, noteId, static_cast<std::uint8_t>(track & kTrackMask)});
}

void Sequencer::flushOffs(notes::NoteRouter& router, std::int64_t until, bool all) noexcept
{
    while (numOffs_ > 0 && (all || offs_[0].at < until))
    {
        const PendingOff& o = offs_[0];
        const int frame = all ? 0 : static_cast<int>(o.at > blockStart_ ? o.at - blockStart_ : 0);
        if (! pushOff(o.track, o.noteId, frame, router))
            return; // the router is full: the rest go at the next block start
        heapPop();
    }
}

// ---- playback ----

void Sequencer::collect(const BlockContext& ctx, const BlockBuffers::Timing& timing, notes::NoteRouter& router) noexcept
{
    pushed_ = 0;
    const int frames = ctx.frames > 0 ? ctx.frames : kBlockFrames;
    blockStart_ = clock_;
    clock_ += frames;
    const Where now = follow(ctx, timing);
    // The run before a pattern switch, for hits heard before it and taken after it (onLiveHit).
    if (ctx.startedThisBlock || ! ctx.playing)
        hasOlder_ = false;
    else if (hasPrev_ && now.first &&
             (now.scene != cur_.scene || now.pattern != cur_.pattern || now.start != cur_.start))
    {
        older_ = cur_;
        hasOlder_ = true;
    }
    // A new run (another pattern, a locate) drops the "recorded this pass" bits of the one that was recording; a start
    // edge keeps them (stopping cleared them; PAD STARTS SEQ set step 1's while stopped).
    if (hasPrev_ && (now.scene != cur_.scene || now.pattern != cur_.pattern ||
                     (now.first && ! ctx.startedThisBlock && now.start != cur_.start)))
        clearSuppress();
    prev_ = cur_;
    const bool hadPrev = hasPrev_;
    cur_ = now;
    hasPrev_ = true;

    const double p0 = ctx.ppqStart, p1 = ctx.ppqEnd;
    playing_ = ctx.playing && p1 > p0;
    preCount_ = timing.preCount;
    p0_ = p0;
    ppf_ = playing_ ? (p1 - p0) / frames : ctx.bpm / (60.0 * sampleRate_);
    boundary_ = false;
    if (! playing_)
    {
        flushOffs(router, 0, true); // stop / pause: every note the sequencer started ends now
        flushHeld(); // a held recording note ends at the stop (its length closes here)
        if (! ctx.playing && ! preCount_)
            clearSuppress(); // stop ends the pass (the count-in keeps a hit recorded onto step 1)
        return;
    }
    flushOffs(router, clock_, false);

    if (const auto* pd = installed(cur_.scene, cur_.pattern))
    {
        const int len = pd->length > 0 ? pd->length : 1;
        const int n = floorDiv((p0 - cur_.start + kEpsPpq) / kStepPpq);
        playStep_ = n >= 0 ? n % len : (cur_.first ? 0 : wrapStep(n, len));
    }
    else
        playStep_ = 0;

    if (preCount_)
        return; // the transport plays the count-in, no pattern (SEQ-044)

    const auto& b = timing.boundary;
    if (b.has && hadPrev && b.ppq > p0 && b.ppq < p1)
    {
        // Old pattern: [p0, B) and frames [0, boundary.frame); new pattern: [B, p1), from boundary.frame on.
        boundary_ = true;
        boundaryFrame_ = b.frame;
        emit(prev_, p0, b.ppq, false, router, b.frame);
        emitNotes(prev_, p0, b.ppq, router, b.frame);
        emit(cur_, b.ppq, p1, true, router, kBlockFrames);
        emitNotes(cur_, b.ppq, p1, router, kBlockFrames);
    }
    else
    {
        emit(cur_, p0, p1, true, router, kBlockFrames);
        emitNotes(cur_, p0, p1, router, kBlockFrames);
    }
}

// The switcher's pass start moves forward by whole passes at every wrap (ScenePatternSwitcher.h, boundary contract):
// the same run, one pass number further per pass. Anything else — another scene or pattern, a start edge, a locate
// backwards, a pass start that is not whole passes later (a length edit the switcher saw first) — begins a new run.
Sequencer::Where Sequencer::follow(const BlockContext& ctx, const BlockBuffers::Timing& timing) const noexcept
{
    Where w {timing.scene & kSceneMask, timing.pattern & kPatternMask, timing.patternStartPpq, 0, true};
    if (! hasPrev_ || w.scene != cur_.scene || w.pattern != cur_.pattern || ctx.startedThisBlock)
        return w;
    if (w.start == cur_.start)
    {
        w.pass = cur_.pass;
        w.first = cur_.first;
        return w;
    }
    const PatternData* pd = installed(w.scene, w.pattern);
    const double passPpq = (pd != nullptr && pd->length > 0 ? pd->length : kDefaultLength) * kStepPpq;
    const double passes = (w.start - cur_.start) / passPpq;
    const double whole = std::floor(passes + 0.5);
    if (whole >= 1.0 && std::fabs(passes - whole) < 1e-6)
    {
        w.pass = cur_.pass + static_cast<long long>(whole);
        w.first = false;
    }
    return w;
}

// The pattern notes ("as played") of the same segment the steps played in: their exact starts (the grid's swing
// and a step's offset are not re-applied), gated by their own length. A note past the pattern's end is hidden
// (it comes back with the length, v1 semantics).
void Sequencer::emitNotes(const Where& w, double a, double b, notes::NoteRouter& router, int frameEnd) noexcept
{
    const PatternData* pd = installed(w.scene, w.pattern);
    if (pd == nullptr || pd->notes.empty())
        return;
    const double tickPpq = kStepPpq / model::kNoteTicksPerStep; // one tick in PPQ
    const double lo = a - kEpsPpq, hi = b - kEpsPpq;
    const int len = pd->length > 0 ? pd->length : 1;
    const double passPpq = len * kStepPpq;
    const double p0 = p0_, ppf = ppf_;
    // A block can span a pass boundary (16 steps = 4 quarters ≈ half a second): the notes of BOTH passes the window
    // reaches must fire, or a note at the pattern's start goes silent on every loop after the first pass. The passes
    // the window [lo, hi) reaches, from the pass `w` names (its tick 0 sits at w.start):
    int passLo = static_cast<int>(std::floor((lo - w.start) / passPpq));
    if (passLo < 0)
        passLo = 0; // nothing before the run's first pass
    const int passHi = static_cast<int>(std::floor((hi - w.start) / passPpq));
    // Notes are sorted by start: the first one that can still sound into the window (a longer note before it may
    // reach in) — the simple scan from the window's start minus the longest note is exact and cheap.
    std::size_t i = 0;
    const int reach = static_cast<int>(std::max(0.0, std::floor((lo - w.start) / tickPpq)));
    while (i < pd->notes.size() && pd->notes[i].start + model::kMaxNoteTicks <= reach)
        ++i;
    for (int pass = passLo; pass <= passHi; ++pass)
    {
        const double base = w.start + pass * passPpq;
        for (; i < pd->notes.size(); ++i)
        {
            const auto& n = pd->notes[i];
            const double at = base + n.start * tickPpq;
            if (at >= hi)
                break;
            const int maxStart = len * model::kNoteTicksPerStep;
            if (n.start >= maxStart)
                continue; // hidden: beyond the pattern's length
            const double end = at + std::min<int>(n.length, maxStart - n.start) * tickPpq;
            if (at < lo)
                continue; // started before this window: the window that held its start pushed it
            const int frame = frameAt(at, p0, ppf);
            if (frame >= frameEnd)
                continue; // the old pattern's events stop before the boundary frame
            notes::NoteEvent e {};
            e.track = n.track;
            e.velocity = n.velocity;
            e.kind = notes::NoteKind::On;
            e.source = notes::NoteSource::Sequencer;
            e.frame = static_cast<std::uint8_t>(frame);
            e.ducks = true;
            e.keyed = true; // the note plays exactly its key (MidiOutGen skips the track's NOTE chord)
            e.key = n.note;
            e.noteTicks = n.length; // the wire Off lands at the note's own end, not the track's LENGTH
            e.noteId = router.newNoteId();
            if (! router.push(e))
            {
                ++routerDropped_;
                continue;
            }
            ++pushed_;
            const auto frames = std::llround((end - at) / ppf);
            scheduleOff(n.track, e.noteId, blockStart_ + frame + (frames < 1 ? 1 : frames), router);
        }
        i = 0; // the next pass scans the notes from the top (its tick 0 is the pattern's tick 0)
    }
}

void Sequencer::emit(const Where& w, double a, double b, bool current, notes::NoteRouter& router, int frameEnd) noexcept
{
    const PatternData* pd = installed(w.scene, w.pattern);
    if (pd == nullptr)
        return;
    const int len = pd->length > 0 ? pd->length : 1;
    const double lo = a - kEpsPpq, hi = b - kEpsPpq;
    // Grid steps that can land in [lo, hi): a step fires at most 1 step early (offset −24) and swing + 1 step late.
    int nLo = static_cast<int>(std::ceil((lo - w.start - swing_ - kStepPpq) / kStepPpq));
    int nHi = static_cast<int>(std::ceil((hi - w.start + kStepPpq) / kStepPpq)); // exclusive
    const int nMin = w.first ? 0 : -len; // nothing fires before the run's first pass; else the previous pass's tail
    if (nLo < nMin)
        nLo = nMin;
    if (nHi - nLo > kMaxGridPerSegment)
        nHi = nLo + kMaxGridPerSegment;
    if (current)
        advancePass(w.pass + floorDiv(static_cast<long long>(nLo), len)); // the oldest grid pass that can still fire
    const double p0 = p0_, ppf = ppf_;
    const double offsetPpq = kStepPpq / kOffsetsPerStep;
    const auto& offsets = trackOffset_[static_cast<std::size_t>(w.scene)];
    const auto& gates = gate_[static_cast<std::size_t>(w.scene)];
    std::uint64_t noBits = 0;

    const long long runBase = w.pass * len; // the run step of this pass's step 1 (TRACK LENGTH)
    for (int n = nLo; n < nHi; ++n)
    {
        const int s = wrapStep(n, len);
        const double grid = w.start + n * kStepPpq + ((s & 1) != 0 ? swing_ : 0.0);
        for (int t = 0; t < kTracks; ++t)
        {
            // The track's step: the pattern's, or (its own length) the run step mod that length, free across passes.
            const int own = pd->trackLength[static_cast<std::size_t>(t)];
            const int src = own > 0 ? static_cast<int>(runBase + n - floorDiv(runBase + n, own) * own) : s;
            if ((pd->triggerMask[static_cast<std::size_t>(t)] >> src & 1u) == 0)
                continue;
            const StepCell& c = pd->cells[static_cast<std::size_t>(src)][static_cast<std::size_t>(t)];
            const int off = c.ownOffset() ? c.offset24 : offsets[static_cast<std::size_t>(t)];
            const double at = grid + off * offsetPpq;
            if (at < lo || at >= hi)
                continue;
            if (current)
            {
                const long long pass = w.pass + floorDiv(static_cast<long long>(n), len);
                auto& rec = pass == supBase_       ? suppress_[static_cast<std::size_t>(t)]
                            : pass == supBase_ + 1 ? suppressNext_[static_cast<std::size_t>(t)]
                                                   : noBits;
                if ((rec >> s & 1u) != 0)
                {
                    rec &= ~(std::uint64_t {1} << s); // the live hit already sounded this pass
                    continue;
                }
                if ((erase_ >> t & 1u) != 0)
                {
                    push(EngineEvent::Kind::ErasedStep, t, src, 0, 0); // the track's own step
                    continue;
                }
            }
            const int frame = frameAt(at, p0, ppf); // the switcher's rounding (boundary contract)
            if (frame >= frameEnd)
                continue; // the old pattern's events stop before the boundary frame
            // A note track's step that starts a note stays silent: the notes are its sound (a PARAM cell keeps
            // applying its locks).
            if ((pd->noteTracks >> t & 1u) != 0 && c.kind != notes::NoteKind::LockOnly
                && (pd->noteStarts[static_cast<std::size_t>(t)] >> s & 1u) != 0)
                continue;
            notes::NoteEvent e {};
            e.track = static_cast<std::uint8_t>(t);
            e.velocity = c.velocity;
            e.semitones = 0;
            e.kind = c.kind;
            e.source = notes::NoteSource::Sequencer;
            e.frame = static_cast<std::uint8_t>(frame);
            e.ducks = c.kind != notes::NoteKind::LockOnly;
            e.locks = pd->lockOf(c);
            // The step's gate: its LENGTH lock, else the track's; a gated note carries its own id for the Off.
            const float gate = c.kind == notes::NoteKind::LockOnly ? 0.0f : gateOf(gates[static_cast<std::size_t>(t)], e.locks);
            if (gate > 0.0f)
                e.noteId = router.newNoteId();
            if (! router.push(e))
            {
                ++routerDropped_;
                continue;
            }
            ++pushed_;
            if (gate > 0.0f)
            {
                const auto frames = std::llround(static_cast<double>(gate) * kStepPpq / ppf);
                scheduleOff(t, e.noteId, blockStart_ + frame + (frames < 1 ? 1 : frames), router);
            }
        }
    }
}

// ---- recording ----

void Sequencer::onLiveHit(const notes::NoteEvent& e, bool pitched) noexcept
{
    if (! armed_ || e.kind != notes::NoteKind::On)
        return;
    const bool repeat = e.source == notes::NoteSource::Repeat;
    if (e.source != notes::NoteSource::Pad && e.source != notes::NoteSource::Midi && ! repeat)
        return; // SEQ-016: pad and MIDI hits are recorded, and the touch strip's REPEAT hits (ours, RIB-008)
    const int track = e.track & kTrackMask;
    // A pitched hit (a MIDI note, a SCALE pad or the touch strip's REPEAT of a held SCALE pad) keeps its semitones.
    const RecordPitch pitch {pitched, pitched ? e.semitones : std::int8_t {0}};
    // A repeat is recorded into the running pass only: it never starts the transport or fills a count-in. Its
    // recordFrames is 0, or (a quantised pad press played late) back to the grid line it belongs to.
    if (repeat && (! playing_ || preCount_))
        return;
    const std::uint8_t origin = repeat ? EngineEvent::kOriginRepeat : EngineEvent::kOriginLive;
    // The slice a SLICE pad's hit played: its slice-number lock (voice/SlicePadLocks; the touch strip's REPEAT of the
    // pad carries the same one). The step replays it (EngineEvent::slice).
    int slice = -1;
    float lockedSlice = 0.0f;
    if (e.locks != nullptr && e.locks->get(static_cast<int>(model::LockSlot::Slice), lockedSlice) &&
        lockedSlice >= 0.0f)
        slice = static_cast<int>(lockedSlice + 0.5f);
    if (preCount_)
    {
        // SEQ-044 (our choice): a hit late in the count-in (closer to step 1 than to the count-in's last grid point) is
        // recorded onto step 1 of the first pass, which starts at PPQ 0.
        const Where first {cur_.scene, cur_.pattern, 0.0, 0, true};
        const double hit = p0_ + (e.frame + e.recordFrames) * ppf_; // where it was heard
        record(track, e.velocity, hit, first, true, EngineEvent::kOriginLive, pitch,
               e.source == notes::NoteSource::Midi ? e.key : -1, e.noteId, slice);
        return;
    }
    if (! playing_)
    {
        if (! padStarts_)
            return;
        // SEQ-047: the first hit while stopped starts the transport and is recorded on step 1 (it sounded now, so
        // step 1 must not sound again when the pass starts).
        startRequest_ = true;
        suppress_[static_cast<std::size_t>(track)] |= 1u;
        push(EngineEvent::Kind::RecordedHit, track, 0, e.velocity, 0, EngineEvent::kOriginLive, pitch, cur_.scene,
             cur_.pattern, slice);
        return;
    }
    // Where the hit was heard (a pad's recordFrames: the output latency back, Engine::heardOffset), not where the
    // render is when the engine takes it.
    const int at = e.frame + e.recordFrames;
    const double hit = p0_ + at * ppf_;
    const bool before = boundary_ && at < boundaryFrame_; // recorded into the old pattern's grid
    if (! before && hasOlder_ && cur_.first && hit < cur_.start - kEpsPpq)
    {
        record(track, e.velocity, hit, older_, false, origin, pitch,
               e.source == notes::NoteSource::Midi ? e.key : -1, e.noteId, slice); // heard before the switch
        return;
    }
    record(track, e.velocity, hit, before ? prev_ : cur_, ! before, origin, pitch,
           e.source == notes::NoteSource::Midi ? e.key : -1, e.noteId, slice);
}

void Sequencer::record(int track, int velocity, double hitPpq, const Where& w, bool current, std::uint8_t origin,
                       RecordPitch pitch, int key, std::int32_t noteId, int slice) noexcept
{
    const PatternData* pd = installed(w.scene, w.pattern);
    const int len = pd != nullptr && pd->length > 0 ? pd->length : kDefaultLength;
    const double steps = (hitPpq - w.start) / kStepPpq;
    // Before the run's first step (the count-in's end, the sub-frame before a RESTART boundary): quantised as the end
    // of a "pass −1", kept only when it lands on step 1 (wrapped); up to one step early. In a later pass a hit before
    // the pass start (heard before the wrap, taken after it) is the previous pass's: the grid continues.
    const bool early = steps < 0.0 && w.first;
    if (early && steps < -1.0)
        return;
    const double passBase = early ? -static_cast<double>(len) : std::floor(steps / len) * len;
    const double pos = steps - passBase; // 0 ≤ pos < len
    const double swingSteps = swing_ / kStepPpq;
    const auto q = quantizeHit(pos, len, gridIn24ths(quantize_, len), swingSteps);
    if (early && ! q.wrapped)
        return; // closer to the count-in than to step 1: nothing to record into

    // When does the stored trigger play? (in steps from this pass's start; a wrapped one in the next pass)
    const bool offsetLocked = q.offset24 != 0; // the recorder writes an OFF SET lock only for a non-zero offset
    const auto& offsets = trackOffset_[static_cast<std::size_t>(w.scene)];
    const int off = offsetLocked ? q.offset24 : offsets[static_cast<std::size_t>(track)];
    const double plays = (q.wrapped ? len : 0) + q.step + ((q.step & 1) != 0 ? swingSteps : 0.0) +
                         static_cast<double>(off) / kOffsetsPerStep;
    const long long n = static_cast<long long>(passBase) + q.step + (q.wrapped ? len : 0); // its grid index
    // TRACK LENGTH: a free-running track keeps the hit on its own step (the run step mod its length).
    const int own = pd != nullptr ? pd->trackLength[static_cast<std::size_t>(track)] : 0;
    const long long runStep = w.pass * len + n;
    const int trackStep = own > 0 ? static_cast<int>(runStep - floorDiv(runStep, own) * own) : q.step;
    if (current && plays > pos + 1e-9 && ! (early && plays < len)) // (early: a negative offset never plays in pass 0)
    {
        const long long pass = w.pass + floorDiv(n, len);
        const auto bit = std::uint64_t {1} << q.step;
        if (pass == supBase_)
            suppress_[static_cast<std::size_t>(track)] |= bit;
        else if (pass == supBase_ + 1)
            suppressNext_[static_cast<std::size_t>(track)] |= bit;
    }
    push(EngineEvent::Kind::RecordedHit, track, trackStep, velocity, q.offset24, origin, pitch, w.scene, w.pattern,
         slice);

    // The note itself, when this is a note track: exact ticks (the step above is its approximation). A held pad
    // (GATE / TOGGLE) or a MIDI note holds until its Off; a ONE SHOT pad sounds the step's length.
    const int note1 = noteRoot_[static_cast<std::size_t>(w.scene)][static_cast<std::size_t>(track)];
    if (note1 < 0)
        return;
    // The note as it sounds (MidiOutGen::trackOut): NOTE 1 + the hit's semitones (the pad's key and, in SCALE
    // mode, its degree); a MIDI note its own key.
    const int note = key >= 0 ? std::clamp(key, 0, 127) : std::clamp(note1 + pitch.semitones, 0, 127);
    // PAD QUANTIZE on: the note's start snaps to the grid it was hit against (its residual keeps the micro-timing;
    // a hit that leaned past the pattern's end lands on its start — the next bar's downbeat). Off: as played.
    const int startTick = quantize_ == model::QuantizeUnit::Off
                              ? tickAt(pos)
                              : std::clamp(q.step * model::kNoteTicksPerStep +
                                               q.offset24 * (model::kNoteTicksPerStep / kOffsetsPerStep),
                                           0, model::kMaxNoteTicks - 1);
    const auto& gates = noteGate_[static_cast<std::size_t>(w.scene)];
    if (gates[static_cast<std::size_t>(track)] == 0 || origin == EngineEvent::kOriginRepeat)
    {
        pushNote(track, note, velocity, startTick, model::kNoteTicksPerStep, q.step, q.offset24, origin, w.scene,
                 w.pattern);
        return;
    }
    int slot = -1;
    for (int i = 0; i < kMaxHeldNotes; ++i)
        if (! held_[static_cast<std::size_t>(i)].used)
        {
            slot = i;
            break;
        }
    if (slot < 0)
    {
        pushNote(track, note, velocity, startTick, model::kNoteTicksPerStep, q.step, q.offset24, origin, w.scene,
                 w.pattern); // the hold table is full: record the step's length
        return;
    }
    auto& h = held_[static_cast<std::size_t>(slot)];
    h.used = true;
    h.noteId = noteId;
    h.track = static_cast<std::uint8_t>(track);
    h.note = static_cast<std::uint8_t>(note);
    h.velocity = static_cast<std::uint8_t>(velocity);
    h.startPpq = hitPpq;
    h.startTick = startTick;
    h.scene = w.scene;
    h.patternIndex = w.pattern;
    h.pass = w.pass;
    h.first = w.first;
    h.pattern = pd;
}

Sequencer::RecNote Sequencer::recNote() const noexcept
{
    for (const auto& h : held_)
        if (h.used)
            return {static_cast<std::int8_t>(h.track), h.note, h.startTick};
    return {};
}

void Sequencer::closeHeld(int index, double endPpq) noexcept
{
    auto& h = held_[static_cast<std::size_t>(index)];
    int length = static_cast<int>(std::llround((endPpq - h.startPpq) / kStepPpq * model::kNoteTicksPerStep));
    length = std::clamp(length, 1, model::kMaxNoteTicks - h.startTick);
    pushNote(h.track, h.note, h.velocity, h.startTick, length,
             std::min(h.startTick / model::kNoteTicksPerStep, core::kStepsPerPattern - 1), 0,
             EngineEvent::kOriginLive, h.scene, h.patternIndex);
    h.used = false;
}

void Sequencer::flushHeld() noexcept
{
    for (int i = 0; i < kMaxHeldNotes; ++i)
        if (held_[static_cast<std::size_t>(i)].used)
            closeHeld(i, p0_);
}

void Sequencer::onLiveOff(const notes::NoteEvent& e) noexcept
{
    if (! armed_)
        return;
    // A lift during the pre-count closes the note it started (the press was recorded onto step 1): dropping it
    // left the note held forever, and the first recording pass lost every pad that was pressed in the count.
    const int track = e.track & kTrackMask;
    for (int i = kMaxHeldNotes - 1; i >= 0; --i) // the newest held note of this track ends
    {
        const auto& h = held_[static_cast<std::size_t>(i)];
        if (h.used && h.track == track
            && (e.noteId == notes::kNoNote || h.noteId == e.noteId || h.note == e.key))
        {
            closeHeld(i, p0_ + e.frame * ppf_);
            return;
        }
    }
}

void Sequencer::pushNote(int track, int note, int velocity, int startTick, int lengthTick, int step, int offset24,
                         std::uint8_t origin, int scene, int pattern) noexcept
{
    if (events_ == nullptr)
        return;
    EngineEvent e;
    e.kind = EngineEvent::Kind::RecordedNote;
    e.track = static_cast<std::uint8_t>(track & kTrackMask);
    e.step = static_cast<std::uint8_t>(step & (core::kStepsPerPattern - 1));
    e.value = static_cast<std::int16_t>(velocity);
    e.offset24 = static_cast<std::int8_t>(offset24);
    e.origin = origin;
    e.scene = static_cast<std::int8_t>(scene);
    e.pattern = static_cast<std::int8_t>(pattern);
    e.note = static_cast<std::uint8_t>(note);
    e.noteStart = static_cast<std::uint16_t>(startTick);
    e.noteLength = static_cast<std::uint16_t>(lengthTick);
    events_->pushEvent(e);
}

int Sequencer::tickAt(double posSteps) noexcept
{
    const auto tick = static_cast<int>(std::llround(posSteps * model::kNoteTicksPerStep));
    return std::clamp(tick, 0, model::kMaxNoteTicks - 1);
}
} // namespace engine::seq
