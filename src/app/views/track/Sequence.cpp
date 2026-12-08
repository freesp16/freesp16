// SEQUENCE (sequence/Commands.md): view "sequence" (the selected track's cells of the current pattern, the playing
// step), the value seq.trackLength (TRACK LENGTH) and the commands seq.shift, seq.confirmClear, seq.quantize over
// domain/StepEdits.
#include "app/views/track/TrackShared.h"

#include "domain/StepEdits.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "domain/NoteEdits.h"
#include "engine/notes/TrackSettings.h"
#include "gui/screens/sequence/SequenceView.h"
#include "model/Project.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>

namespace app::track
{
namespace
{
using gui::StepKind;

gui::StepKind kindOf(model::Trig t) noexcept
{
    switch (t)
    {
    case model::Trig::Full:
        return StepKind::Full;
    case model::Trig::Half:
        return StepKind::Half;
    case model::Trig::Param:
        return StepKind::Param;
    case model::Trig::Off:
        break;
    }
    return StepKind::Empty;
}

int formatSteps(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%d", static_cast<int>(std::lround(v)));
}

// seq.trackLength: the scope's track's steps in the current pattern (TRACK LENGTH 1–64; the pattern's length = follow
// the pattern), so any strip or screen binds it as a value.
class TrackLengthValue final : public gui::ParamSource
{
public:
    explicit TrackLengthValue(Shared& s) : sh_(s)
    {
        spec_.label = "LENGTH";
        spec_.kind = gui::ColumnSpec::Kind::Integer;
        spec_.minValue = 1;
        spec_.maxValue = core::kStepsPerPattern;
        spec_.format = &formatSteps;
    }
    const gui::ColumnSpec* spec(std::string_view key) const override { return key == kKey ? &spec_ : nullptr; }
    float get(std::string_view key, std::uint16_t scope) const override
    {
        if (key != kKey)
            return 0.0f;
        const auto at = where(scope);
        const auto& pat = sh_.project().scenes[static_cast<std::size_t>(at.scene)].patterns[static_cast<std::size_t>(
            at.pattern)];
        return static_cast<float>(pat.trackSteps(at.track));
    }
    void set(std::string_view key, std::uint16_t scope, float value) override
    {
        if (key == kKey)
            domain::setTrackLength(sh_.bus(), where(scope), static_cast<int>(std::lround(value)));
    }

private:
    static constexpr std::string_view kKey = "seq.trackLength";
    domain::TrackPattern where(std::uint16_t scope) const noexcept
    {
        return {scope >> 4 & (core::kScenes - 1), sh_.pattern(), scope & (core::kTracks - 1)};
    }
    Shared& sh_;
    gui::ColumnSpec spec_;
};

struct SequencePart
{
    explicit SequencePart(Shared& s) : sh(s), trackLength(s) {}
    Shared& sh;
    gui::screens::SequenceView view;
    TrackLengthValue trackLength;
    std::vector<gui::RollNote> noteBuf;

    const gui::screens::SequenceView* fill()
    {
        const auto& p = sh.project();
        const auto& scene = p.scenes[static_cast<std::size_t>(sh.scene())];
        const auto& pat = scene.patterns[static_cast<std::size_t>(sh.pattern())];
        const int t = sh.track();
        const auto& seq = scene.tracks[static_cast<std::size_t>(t)].seq;
        view.patternLength = std::clamp(pat.length, core::kMinPatternSteps, core::kStepsPerPattern);
        view.trackLength = pat.trackLength[static_cast<std::size_t>(t)];
        view.length = pat.trackSteps(t);
        const auto& cells = pat.cells[static_cast<std::size_t>(t)];
        for (int s = 0; s < core::kStepsPerPattern; ++s)
        {
            const auto& c = cells[static_cast<std::size_t>(s)];
            auto& v = view.cells[static_cast<std::size_t>(s)];
            v = {};
            v.kind = kindOf(c.trig);
            v.offset24 = c.offset;
            v.retrigCount = c.retrig > 0 ? c.retrig : seq.retriggerCount;
            v.retrigSpeed = seq.retriggerSpeed;
        }
        for (const auto& l : pat.locks) // sorted by step: one pass
        {
            if (l.track != t)
                continue;
            auto& v = view.cells[l.step & (core::kStepsPerPattern - 1)];
            v.locked = true;
            const int value = static_cast<int>(std::lround(l.value));
            if (l.slot == model::LockSlot::Offset)
                v.offset24 = value;
            else if (l.slot == model::LockSlot::RetriggerCount)
                v.retrigCount = value;
            else if (l.slot == model::LockSlot::RetriggerSpeed)
                v.retrigSpeed = value;
        }
        // The pattern's step, then the track's: the pattern is the master clock (TRACK LENGTH).
        view.playStep = sh.trackPlayStep(view.patternLength, view.trackLength > 0 ? view.length : 0, &view.playFraction);
        view.recNoteTrack = sh.recNoteTrack();
        view.recNote = sh.recNote();
        view.recNoteStart = sh.recNoteStart();
        // The notes ("as played") of a note track: the roll shows them all, the grid keeps the step keys' entry.
        const auto type = scene.tracks[static_cast<std::size_t>(t)].type;
        view.noteTrack = engine::notes::isNoteTrack(type);
        noteBuf.clear();
        if (view.noteTrack)
            for (const auto& n : pat.notes)
                if (n.track == static_cast<std::uint8_t>(t))
                    noteBuf.push_back({n.note, n.velocity, n.start, n.length});
        view.notes = noteBuf;
        return &view;
    }

    domain::TrackPattern at(int track) const noexcept
    {
        return {sh.scene(), sh.pattern(), track & (core::kTracks - 1)};
    }

    bool confirmClear(const gui::UiCommand& c)
    {
        const auto where = at(c.a);
        const auto& pat = sh.project().scenes[static_cast<std::size_t>(where.scene)]
                              .patterns[static_cast<std::size_t>(where.pattern)];
        // b < 0: every trigger the track stores, all 64 steps — length included (the SEQUENCE screen's CLEAR
        // TRIGGERS); else the bar's mask.
        const std::uint64_t steps = c.b < 0 ? ~std::uint64_t {0}
                                            : domain::barSteps(std::clamp(c.b, 0, 3),
                                                               c.c != 0 ? static_cast<std::uint32_t>(c.c) : 0xFFFFu);
        const int n = domain::countTriggers(pat, where.track, steps);
        if (n == 0)
            return false;
        auto run = [this, where, steps] { domain::clearTriggers(sh.bus(), where, steps); };
        if (sh.ctx.host == nullptr) // no shell to ask (tests, the console): the question is answered CLEAR
        {
            run();
            return true;
        }
        gui::MessageRequest m;
        m.icon = gui::glyph::Kind::Caution;
        m.title = "CLEAR TRIGGERS";
        char line[96];
        if (c.b < 0)
            std::snprintf(line, sizeof line, "Clear %d trigger%s on track %d?", n, n == 1 ? "" : "s", where.track + 1);
        else
            std::snprintf(line, sizeof line, "Clear %d trigger%s on track %d, bar %d?", n, n == 1 ? "" : "s",
                          where.track + 1, std::clamp(c.b, 0, 3) + 1);
        m.lines.emplace_back(line);
        m.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"CLEAR", gui::ButtonStyle::Destructive}};
        m.defaultButton = 0; // CANCEL is the default of a destructive question
        m.onResult = [run](int button) {
            if (button == 1)
                run();
        };
        sh.ctx.host->showMessage(std::move(m));
        return true;
    }
};
} // namespace

void registerSequence(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<SequencePart>(sh);
    r.addView("sequence", [part] { return static_cast<const void*>(part->fill()); });
    r.addValues(&part->trackLength);
    r.addCommand("seq.shift", [part](const gui::UiCommand& c) {
        domain::shiftSteps(part->sh.bus(), part->at(c.a), c.b < 0 ? -1 : std::clamp(c.b, 0, 3), c.c);
        return true;
    });
    r.addCommand("seq.transposeNotes", [part](const gui::UiCommand& c) {
        return domain::transposeNotes(part->sh.bus(), part->at(c.a), std::clamp(c.b, -24, 24)) != 0;
    });
    r.addCommand("seq.confirmClear", [part](const gui::UiCommand& c) { return part->confirmClear(c); });
    r.addCommand("seq.quantize", [part](const gui::UiCommand& c) {
        const std::uint32_t mask = c.c != 0 ? static_cast<std::uint32_t>(c.c) : 0xFFFFu;
        domain::quantizeOffsets(part->sh.bus(), part->at(c.a), domain::barSteps(std::clamp(c.b, 0, 3), mask));
        return true;
    });
    // The notes' ("as played") edits of the roll: a = the track, b/c per command (ticks, 120 = one step).
    r.addCommand("seq.noteAdd", [part](const gui::UiCommand& c) {
        model::Note n {static_cast<std::uint8_t>(c.a & (core::kTracks - 1)), static_cast<std::uint8_t>(std::clamp(c.c, 0, 127)),
                       100, static_cast<std::uint16_t>(std::clamp(c.b, 0, model::kMaxNoteTicks - 1)),
                       model::kNoteTicksPerStep};
        domain::addNote(part->sh.bus(), part->at(c.a), n);
        return true;
    });
    // A note track's step key (the SEQUENCE screen's, the hardware step keys being captured there): a step without
    // notes gets the track's NOTE 1, a step with notes loses them — the same edit as Performer::setStepTrigger.
    r.addCommand("seq.stepNote", [part](const gui::UiCommand& c) {
        return domain::stepNote(part->sh.bus(), part->at(c.a), std::clamp(c.b, 0, core::kStepsPerPattern - 1));
    });
    r.addCommand("seq.noteRemove", [part](const gui::UiCommand& c) {
        domain::removeNote(part->sh.bus(), part->at(c.a), c.b);
        return true;
    });
    r.addCommand("seq.noteMove", [part](const gui::UiCommand& c) { // b = index, c = (note << 16) | start
        domain::moveNote(part->sh.bus(), part->at(c.a), c.b, (c.c >> 16) & 0xFF, c.c & 0xFFFF);
        return true;
    });
    r.addCommand("seq.noteLength", [part](const gui::UiCommand& c) {
        domain::setNoteLength(part->sh.bus(), part->at(c.a), c.b, std::max(1, c.c));
        return true;
    });
    // Every note of the track rotates by c steps inside the pattern (the roll's whole-notes shift).
    r.addCommand("seq.notesShift", [part](const gui::UiCommand& c) {
        return domain::shiftNotes(part->sh.bus(), part->at(c.a), c.c);
    });
    r.addCommand("seq.noteVelocity", [part](const gui::UiCommand& c) {
        domain::setNoteVelocity(part->sh.bus(), part->at(c.a), c.b, std::clamp(c.c, 1, 127));
        return true;
    });
    r.addCommand("seq.quantizeNotes", [part](const gui::UiCommand& c) { // b = grid ticks, c = swing −50…+50 %
        domain::quantizeNotes(part->sh.bus(), part->at(c.a), std::max(1, c.b), std::clamp(c.c, -50, 50));
        return true;
    });
    r.addCommand("seq.clearNotes", [part](const gui::UiCommand& c) {
        domain::clearNotes(part->sh.bus(), part->at(c.a));
        return true;
    });
}
} // namespace app::track
