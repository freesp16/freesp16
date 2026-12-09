// SEQUENCE (07-ui-design/screens/sequence.md; UI-245…249, UI-345, UID-750…761; v1 ui/screens/sequence). Template
// grid, context bar trackContext, no rail: StepGrid + StepRuler of the selected track's shown bar, then TRIGGER TYPE
// (the step keys' entry type, UiState::stepEntry), BAR (follows the bar keys; bars past the pattern length disabled), CLEAR TRIGGERS and QUANTIZE;
// knob strip OFF SET · RETRIGGER CNT · RETRIGGER SPD | SHIFT · SHIFT AREA · TRANSPOSE (separator after column 3).
//   - Step keys toggle target steps (UI-246; cleared on leaving: the targets live in the body). Holding a step key and
//     turning a lockable column still locks (UID-759, the shell's hold + turn); a release after such a turn does not
//     toggle the target. A tap on a cell toggles its target; a long-press (≥ 500 ms) holds the step.
//   - Columns 1–3 act on the targets (UID-755, SEQ-038): while targets exist the columns show the targets' value
//     (`—` when they differ, UID-760) and a turn writes each target's lock (ParamSource::setLock, pattern step 1–64;
//     offsets relative to each target, counts and speeds stepped from the first); with no target the shell edits the
//     track values, which apply to every unlocked step.
//   - SHIFT (column 4, relative) rotates the track's triggers inside SHIFT AREA (BAR = the shown bar, ALL = the
//     pattern) one step per detent (SEQ-036): command `seq.shift`. A note track has no SHIFT AREA (its column is
//     LENGTH): with no note selected the knob shifts every note of the pattern, with one — that note moves in time.
//   - CLEAR TRIGGERS asks first (the domain's destructive message, command `seq.confirmClear`); QUANTIZE zeroes the
//     targets' offsets (all steps of the bar when none) without asking, with a toast (UID-758).
//   - A note track: the piano roll is the screen. Its pitch view is fitted (every note in view) until a drag pans it
//     or the keys' strip zooms it; from then on it is the user's, free over the whole range of the pitches, until the
//     scene or the track changes.
// The pattern's cells and the playing step come from the "sequence" view (SequenceView.h); commands in Commands.md.
// seq.shift has no catalogue row (v1 kept it as a parameter): a screen-local column.
#include "gui/screens/sequence/SequenceView.h"

#include "deck/boards/sp16/Controls.h"

#include "model/Pattern.h"

#include "gui/core/Columns.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ParamColumn.h"
#include "gui/widgets/Segmented.h"
#include "gui/widgets/StepGrid.h"
#include "gui/widgets/PianoRoll.h"
#include "gui/widgets/StepRuler.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace gui::screens
{
void openQuantize(ScreenHost& host, int track); // QuantizePopup.cpp: the roll's QUANTIZE menu

namespace
{
namespace L = layout;
namespace tk = ::gui::tokens;
using Kind = hal::ControlEvent::Kind;

constexpr float kRowY = L::contentBottom - 96; // the button row: 88 tall, 8 above the content bottom (y 536)
// A note track: the piano roll IS the screen — one view of the pattern, no second sequencer beside it. The roll
// fills the whole body (152 … 532, the button row at 536); it stays in step with the hardware sequencer through the
// notes (the grid follows them, model::Pattern::syncNoteSteps), so the step keys' lamps, a trigger's removal and
// every edit on either side show the same notes.
constexpr RectF kRollPanel {16, L::contentTop, 1248, L::contentBottom - 100 - L::contentTop};
// The step path's row has a LENGTH button between TRIGGER TYPE and BAR (TRACK LENGTH, focus id 4); the roll's row
// gives TYPE the room instead.
constexpr RectF kTriggerType {16, kRowY, 352, 88}, kTriggerTypeWide {16, kRowY, 472, 88},
    kLength {384, kRowY, 104, 88}, kBar {504, kRowY, 488, 88}, kClear {1008, kRowY, 120, 88},
    kQuantize {1144, kRowY, 120, 88};
constexpr int kLenFocus = 4; // LENGTH's focus id (the ids 0–3 stay TYPE, BAR, CLEAR, QUANTIZE)
constexpr std::string_view kTypes[] = {"FULL", "HALF", "PARAM"};
constexpr std::string_view kBars[] = {"BAR1", "BAR2", "BAR3", "BAR4"};
constexpr std::string_view kColumnIds[3] = {"seq.offset", "seq.retriggerCount", "seq.retriggerSpeed"};
constexpr int kTargetColumns = 3, kColShift = 3, kBarsMax = core::kStepsPerPattern / kStepsPerBar;
constexpr double kLongPressMs = 500;
constexpr std::uint16_t kBarMask = 0xFFFFu; // lint-ok: one bar's step bits
constexpr float kZoomPerLpx = 0.008f; // the roll's zoom: a drag of 87 lpx on the keys doubles a row's height

int formatShift(const void*, float, char* buf, int n) noexcept // a relative control: each detent rotates one step
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "\xE2\x80\xB9 \xE2\x80\xBA");
}
// Column 4: v1's seq.shift (relative; no model value behind it).
const ColumnSpec kShiftColumn = [] {
    ColumnSpec c;
    c.label = "SHIFT";
    c.kind = ColumnSpec::Kind::Integer;
    c.minValue = -1000;
    c.maxValue = 1000;
    c.format = &formatShift;
    return c;
}();

// A relative control's caption (SHIFT / NOTE): each detent moves the note one step / one semitone.
int formatRelative(const void*, float, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "\xE2\x80\xB9 \xE2\x80\xBA");
}
// The roll's note columns: SHIFT AREA's place is LENGTH (the selected note's duration), TRANSPOSE's is NOTE.
const ColumnSpec kNoteLengthColumn = [] {
    ColumnSpec c;
    c.label = "LENGTH";
    c.kind = ColumnSpec::Kind::Integer;
    c.minValue = -1000;
    c.maxValue = 1000;
    c.format = &formatRelative;
    return c;
}();
const ColumnSpec kNoteColumn = [] {
    ColumnSpec c;
    c.label = "NOTE";
    c.kind = ColumnSpec::Kind::Integer;
    c.minValue = -1000;
    c.maxValue = 1000;
    c.format = &formatRelative;
    return c;
}();
int segmentAt(RectF r, int count, float x, float y) noexcept
{
    if (! contains(r, x, y) || count <= 0)
        return -1;
    return std::clamp(static_cast<int>((x - r.x) / (r.w / static_cast<float>(count))), 0, count - 1);
}

class SequenceBody final : public Widget, public StripOwner
{
public:
    explicit SequenceBody(const BodyArgs& a) noexcept : host_(a.host) { roll_.panel = kRollPanel; }

    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const_cast<SequenceBody*>(this)->sync(ctx.nowMs);
        const auto& v = view();
        if (v.noteTrack)
        {
            rollModel(ctx.nowMs);
            PianoRoll::draw(dl, ctx, roll_);
        }
        else
        {
            const auto& m = model(ctx.nowMs);
            StepGrid::draw(dl, ctx, m);
            StepRuler::draw(dl, ctx, m);
        }

        SegmentedModel type {kTypes, triggerType(), 0, "TRIGGER TYPE", 0, focus_ == 0};
        Segmented::draw(dl, ctx, v.noteTrack ? kTriggerTypeWide : kTriggerType, type);
        if (! v.noteTrack)
        {
            // TRACK LENGTH: the selected track's steps; PRIMARY while the rotary / a tap edits it.
            char len[24];
            std::snprintf(len, sizeof len, v.trackLength > 0 ? "%d" : "%d PTN", v.length);
            Button::draw(dl, ctx, kLength,
                         {"LENGTH", editing_ ? ButtonStyle::Primary : ButtonStyle::Plain, false, pressed_ == kLenFocus,
                          focus_ == kLenFocus, len});
        }
        const int bars = barCount();
        SegmentedModel shown {kBars, bar() - 1, static_cast<std::uint32_t>(0xF & ~((1u << bars) - 1)), "BAR", 0,
                              focus_ == 1};
        Segmented::draw(dl, ctx, kBar, shown);
        Button::draw(dl, ctx, kClear, {"CLEAR", ButtonStyle::Plain, false, pressed_ == 2, focus_ == 2, "TRIGGERS"});
        Button::draw(dl, ctx, kQuantize, {"QUANTIZE", ButtonStyle::Plain, false, pressed_ == 3, focus_ == 3});
    }

    bool dirty(double) const override { return targets_ != 0 || (host_ != nullptr && host_->state().playing); }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr)
            return false;
        if (sp16::isStep(e.control) && (e.kind == Kind::Press || e.kind == Kind::Release))
        {
            stepKey(sp16::indexOf(e.control), e.kind == Kind::Press);
            return true;
        }
        if (e.kind == Kind::Press && e.control >= sp16::Control::Bar1 && e.control <= sp16::Control::Bar4)
        {
            selectBar(static_cast<int>(e.control) - static_cast<int>(sp16::Control::Bar1) + 1);
            return true;
        }
        if (e.control == sp16::Control::Selector && e.kind == Kind::Turn)
        {
            if (! view().noteTrack)
            {
                if (editing_) // LENGTH: a step per detent, 1–64
                    stepLength(e.value);
                else
                    stepFocus(e.value); // TRIGGER TYPE → LENGTH → BAR → CLEAR → QUANTIZE
                return true;
            }
            // The selector walks the screen's elements as in every menu: TRIGGER TYPE → BAR → CLEAR → QUANTIZE →
            // the roll's notes → round again. Among the notes a turn cycles them; past the first or the last it
            // steps out to the neighbouring element.
            if (! rollNotes_)
            {
                const bool any = ! view().notes.empty(); // an empty roll is not stepped into: nothing to select there
                focus_ += e.value;
                if (focus_ > 3 && any)
                {
                    rollNotes_ = true; // into the notes from QUANTIZE: the first one
                    selectNote(0);
                }
                else if (focus_ < 0 && any)
                {
                    rollNotes_ = true; // into the notes from TRIGGER TYPE: the last one
                    selectNote(static_cast<int>(view().notes.size()) - 1);
                }
                else
                    focus_ = std::clamp(focus_, 0, 3);
                return true;
            }
            const int count = static_cast<int>(view().notes.size());
            if (count == 0)
            {
                rollNotes_ = false; // nothing to cycle: back to the elements
                focus_ = std::clamp(focus_ + e.value, 0, 3);
                return true;
            }
            int at = selectedIndex();
            if (at < 0)
                at = e.value > 0 ? 0 : count - 1;
            else
            {
                at += e.value;
                if (at < 0)
                {
                    rollNotes_ = false; // before the first note: QUANTIZE
                    focus_ = 3;
                    return true;
                }
                if (at >= count)
                {
                    rollNotes_ = false; // after the last note: TRIGGER TYPE
                    focus_ = 0;
                    return true;
                }
            }
            selectNote(at);
            return true;
        }
        if (e.control == sp16::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (rollNotes_)
            {
                // The push deletes the selected note (the roll's own affordance; undoable like every note edit). The
                // selector goes on to the next note, else to the one before it; with the last note gone, out of the
                // roll to TRIGGER TYPE (the element after the notes). The neighbour is read first: in the application
                // the view follows the model as soon as the command has run.
                const int sel = selectedIndex();
                if (sel < 0)
                    return true;
                const auto& notes = view().notes;
                const int count = static_cast<int>(notes.size());
                const int next = sel + 1 < count ? sel + 1 : sel > 0 ? sel - 1 : -1;
                const RollNote neighbour = next >= 0 ? notes[static_cast<std::size_t>(next)] : RollNote {};
                host_->command({"seq.noteRemove", host_->state().selectedTrack - 1, sel});
                if (next >= 0)
                    selectIdentity(neighbour.note, neighbour.start);
                else
                {
                    rollNotes_ = false;
                    selValid_ = false;
                    focus_ = 0;
                }
                return true;
            }
            activate(focus_, -1);
            return true;
        }
        if (touch::isTouch(e))
        {
            // A press begins a touch: a gesture that lost its release (a popup took it) is over. A roll gesture in
            // flight takes its drag and its release wherever the finger is.
            if (view().noteTrack && e.value == touch::kDown)
                rollZoom_ = rollPanning_ = false;
            if (view().noteTrack && (rollZoom_ || rollPanning_))
            {
                if (e.value == touch::kDrag)
                    return rollMove(touch::y(e));
                if (e.value == touch::kUp)
                {
                    rollZoom_ = rollPanning_ = false;
                    return true;
                }
            }
            return touchAt(e, ctx);
        }
        return false;
    }

    // --- the knob strip (StripOwner): columns 1–3 on the targets, SHIFT; a note track's roll columns ---
    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        if (view().noteTrack)
        {
            if (key == "seq.shiftArea")
                return &kNoteLengthColumn; // SHIFT AREA → LENGTH (the selected note's duration)
            if (key == "seq.transpose")
                return &kNoteColumn;       // TRANSPOSE → NOTE (the selected note's pitch, shown by name)
            if (key == "seq.offset")
                return gui::columns::find("midi.scale.area"); // OFF SET → the pads' note range (SET SCALE (MIDI) AREA)
        }
        return key == "seq.shift" ? &kShiftColumn : nullptr;
    }
    void stripColumn(int column, ParamColumnModel& c) const override
    {
        // The selected note: LENGTH shows its duration in steps, NOTE its name (C#5), else the values read.
        if (view().noteTrack && c.spec != nullptr && host_ != nullptr)
        {
            // OFF SET without SHIFT is the pads' note range: SET SCALE (MIDI) AREA's own value and format.
            if (c.spec->label == "AREA")
            {
                const float area = host_->values().get("midi.scale.area", host_->state().trackScope());
                auto& text = columnText_[static_cast<std::size_t>(std::clamp(column, 0, kTargetColumns - 1))];
                const int len = c.spec->formatValue(area, text.data(), static_cast<int>(text.size()));
                c.value = area;
                c.valueText = std::string_view(text.data(), static_cast<std::size_t>(std::max(0, len)));
                return;
            }
            // LENGTH and NOTE read the selected note; without a selection they stay empty.
            const std::int32_t idx = rollSelected_ = selectedIndex();
            if ((c.spec->label == "LENGTH" || c.spec->label == "NOTE") && idx < 0)
            {
                c.valueText = "\xE2\x80\x94"; // — : nothing selected, nothing to show
                return;
            }
        }
        if (view().noteTrack && (rollSelected_ = selectedIndex()) >= 0 && c.spec != nullptr && host_ != nullptr)
        {
            const auto& n = view().notes[static_cast<std::size_t>(rollSelected_)];
            auto& text = columnText_[static_cast<std::size_t>(std::clamp(column, 0, kTargetColumns - 1))];
            if (c.spec->label == "NOTE")
            {
                static constexpr std::string_view kNames[] = {"C",  "C#", "D",  "D#", "E",  "F",
                                                              "F#", "G",  "G#", "A",  "A#", "B"};
                const int len = std::snprintf(text.data(), text.size(), "%.*s%d",
                                              static_cast<int>(kNames[static_cast<std::size_t>(n.note % 12)].size()),
                                              kNames[static_cast<std::size_t>(n.note % 12)].data(), n.note / 12);
                c.valueText = std::string_view(text.data(), static_cast<std::size_t>(std::max(0, len)));
                c.value = static_cast<float>(n.note);
                return;
            }
            if (c.spec->label == "LENGTH")
            {
                const int len = std::snprintf(text.data(), text.size(), "%.2f", static_cast<double>(n.length) / 120.0);
                c.valueText = std::string_view(text.data(), static_cast<std::size_t>(std::max(0, len)));
                c.value = static_cast<float>(n.length) / 120.0f;
                return;
            }
        }
        if (column >= kTargetColumns || targets_ == 0 || host_ == nullptr || host_->state().stepHeld > 0)
            return;
        float first = 0;
        bool mixed = false;
        int n = 0;
        for (int i = 0; i < core::kStepsPerPattern; ++i)
            if ((targets_ >> i & 1u) != 0)
            {
                const float v = targetValue(column, i);
                if (n++ == 0)
                    first = v;
                else if (v != first)
                    mixed = true;
            }
        c.value = first;
        if (mixed)
            c.valueText = "\xE2\x80\x94"; // — (UID-760)
        else if (c.spec != nullptr)
        {
            auto& text = columnText_[static_cast<std::size_t>(column)];
            const int len = c.spec->formatValue(first, text.data(), static_cast<int>(text.size()));
            c.valueText = std::string_view(text.data(), static_cast<std::size_t>(std::max(0, len)));
        }
    }
    long long stripSteps(int column, const ColumnSpec&, bool) const override
    {
        return column == kColShift ? 0 : -1; // SHIFT moves the steps one place per detent
    }
    bool stripTurn(int column, const ColumnSpec& spec, int detents, bool fine) override
    {
        if (host_ == nullptr || host_->state().stepHeld > 0)
            return false; // hold + turn: the shell writes the held step's lock
        const int track = host_->state().selectedTrack - 1;
        if (view().noteTrack)
        {
            // OFF SET: with SHIFT the track's whole-note shift (every note rotates by detents steps); without it
            // the pads' note range — SET SCALE (MIDI) AREA, stepped by its own catalogue spec.
            if (column == 0)
            {
                if (fine)
                {
                    if (detents != 0)
                        host_->command({"seq.notesShift", track, detents});
                    return true;
                }
                if (const auto* area = gui::columns::find("midi.scale.area"); area != nullptr)
                {
                    const auto scope = host_->state().trackScope();
                    const float v = host_->values().get("midi.scale.area", scope);
                    host_->values().set("midi.scale.area", scope, area->step(v, detents * 4, false)); // four a detent
                    return true;
                }
                return false;
            }
            // The selected note: SHIFT moves it in time, LENGTH sets its duration, NOTE re-pitches it,
            // RETRIGGER CNT/SPD are its retrigger's count and spacing.
            const int sel = rollSelected_ = selectedIndex();
            if (sel >= 0 && sel < static_cast<int>(view().notes.size()))
            {
                const auto& n = view().notes[static_cast<std::size_t>(sel)];
                const int step = fine ? 30 : 120; // fine = a tick's third; a step otherwise
                if (column == kColShift)
                {
                    const int start = std::clamp(n.start + detents * step, 0, view().length * 120 - 1);
                    host_->command({"seq.noteMove", track, sel, (static_cast<int>(n.note) << 16) | start});
                    selNote_ = n.note, selStart_ = start, selValid_ = true; // the identity rides its note
                    return true;
                }
                if (spec.label == "LENGTH")
                {
                    host_->command({"seq.noteLength", track, sel,
                                    std::clamp(n.length + detents * step, 1, view().length * 120 - n.start)});
                    return true;
                }
                if (spec.label == "NOTE")
                {
                    const int pitch = std::clamp(static_cast<int>(n.note) + detents, 0, 127);
                    host_->command({"seq.noteMove", track, sel, (pitch << 16) | n.start});
                    selNote_ = static_cast<std::uint8_t>(pitch), selStart_ = n.start, selValid_ = true;
                    return true;
                }
                return false;
            }
            if (column == kColShift) // SHIFT (SEQ-036); SHIFT held: the knob transposes every note instead
            {
                if (host_->state().shift)
                {
                    host_->command({"seq.transposeNotes", track, detents, 0});
                    return true;
                }
                // The roll has no SHIFT AREA (its column is LENGTH) and shows the whole pattern, not a bar: the knob
                // shifts the notes of every bar (a selected note's SHIFT moved that one note above).
                host_->command({"seq.shift", track, -1, detents});
                return true;
            }
            return false; // a note track's other columns have no track value of their own
        }
        if (column == kColShift) // SHIFT (SEQ-036)
        {
            const bool all = std::lround(trackParam(*host_, "seq.shiftArea", track + 1, 1)) != 0;
            host_->command({"seq.shift", track, all ? -1 : bar() - 1, detents});
            return true;
        }
        if (column >= kTargetColumns || targets_ == 0)
            return false; // no target: the shell edits the track value
        // The targets' new values: OFF SET relative to each target's own, counts and speeds stepped from the first.
        const std::string_view key = kColumnIds[static_cast<std::size_t>(column)];
        const auto scope = host_->state().trackScope();
        float first = 0;
        bool seen = false;
        for (int i = 0; i < core::kStepsPerPattern; ++i)
            if ((targets_ >> i & 1u) != 0)
            {
                const float own = targetValue(column, i);
                if (! seen)
                    first = own, seen = true;
                host_->values().setLock(key, scope, i + 1, spec.step(column == 0 ? own : first, detents, fine));
            }
        return true;
    }
private:
    const SequenceView& view() const noexcept
    {
        static const SequenceView kEmpty {}; // rt-ok: message-thread constant, the empty pattern
        const auto* v = host_ != nullptr ? host_->viewAs<SequenceView>("sequence") : nullptr;
        return v != nullptr ? *v : kEmpty;
    }
    int barCount() const noexcept
    {
        return std::clamp((view().length + kStepsPerBar - 1) / kStepsPerBar, 1, kBarsMax);
    }
    // The bar shown: the UI state's, which the BAR keys set too (inside the pattern length).
    int bar() const noexcept { return std::clamp(host_->state().shownBar + 1, 1, barCount()); }
    int firstStep() const noexcept { return (bar() - 1) * kStepsPerBar; }
    // TRIGGER TYPE: the UI state's, which the step keys enter on every screen.
    int triggerType() const { return host_ != nullptr ? std::clamp(host_->state().stepEntry, 0, 2) : 0; }
    void setTriggerType(int type) { host_->state().stepEntry = type; }

    // The grid model now.
    const StepGridModel& model(double nowMs) const
    {
        auto& m = model_;
        if (host_ == nullptr)
            return m;
        auto& h = *host_;
        const auto& st = h.state();
        const auto& v = view();
        const int t = st.selectedTrack;
        m.track = t;
        m.length = v.trackLength > 0 ? v.trackLength : v.length; // TRACK LENGTH: past it the grid greys
        m.bar = bar();
        m.colour = theme::trackColour(padColour(h, t));
        m.muted = st.tracks[static_cast<std::size_t>((t - 1) & (core::kTracks - 1))].muted;
        for (int n = 0; n < kStepsPerBar; ++n)
            m.cells[static_cast<std::size_t>(n)] = v.cells[static_cast<std::size_t>(firstStep() + n)];
        m.targets = static_cast<std::uint16_t>(targets_ >> firstStep() & kBarMask);
        const bool phase = std::fmod(nowMs, 500.0) < 250.0; // target marks flash at 2 Hz (UID-755)
        m.flashing = phase ? m.targets : 0;
        m.heldStep = st.stepHeld;
        m.playStep = 0;
        m.playFraction = 0;
        if (st.playing && v.playStep > 0 && (v.playStep - 1) / kStepsPerBar == bar() - 1)
        {
            m.playStep = (v.playStep - 1) % kStepsPerBar + 1;
            m.playFraction = v.playFraction;
        }
        return m;
    }

    // The roll's model: the whole pattern always in view; the pitch view persists in the body.
    const PianoRollModel& rollModel(double nowMs) const
    {
        auto& r = roll_;
        const auto& st = host_->state();
        const auto& v = view();
        r.panel = kRollPanel; // above the trigger strip
        r.lengthSteps = v.length;
        r.notes = v.notes;
        r.colour = theme::trackColour(padColour(*host_, st.selectedTrack));
        r.muted = st.tracks[static_cast<std::size_t>((st.selectedTrack - 1) & (core::kTracks - 1))].muted;
        // The fitted row height: the notes' range (two octaves from a C when they fit, v1's fit).
        int low = 127, high = 0;
        for (const auto& n : v.notes)
        {
            low = std::min(low, static_cast<int>(n.note));
            high = std::max(high, static_cast<int>(n.note));
        }
        const bool empty = low > high; // nothing yet: the roll's own default view, there is no range to fit
        if (empty)
            low = 48, high = 84; // C3–B5's neighbourhood
        high = std::min(127, std::max(high + 2, low + 23)); // at least two octaves, two notes of margin
        low = std::max(0, low - 2);
        r.fitRowH = empty ? PianoRollModel::kDefaultRowH : roll_.gridRect().h / static_cast<float>(high - low + 1);
        // The screen's first frame shows the roll as it is fitted. Until it the model has its default rows (never 0:
        // a touch handled before that frame divides by them), and the view is not the user's, whatever such a touch
        // did. Every later frame keeps the rows the user zoomed to, never below the fit nor above the zoom-in limit.
        if (! rollSized_)
            r.rowH = r.fitRowH, rollUserView_ = false;
        r.rowH = std::clamp(r.rowH, r.fitRowH, PianoRollModel::kMaxRowH);
        rollSized_ = true;
        // Another scene or track: the view is fitted again (the zoom stays).
        if (rollViewScene_ != st.scene || rollViewTrack_ != st.selectedTrack)
            rollUserView_ = false;
        rollViewScene_ = st.scene;
        rollViewTrack_ = st.selectedTrack;
        // Fitted: the range's top row is the grid's top row, every note in view. The user's view stays where the pan
        // or the zoom left it, always over the pitches: at the lowest C0 is the bottom row, at the highest 127 (G10)
        // the top row.
        if (! rollUserView_)
            r.topNote = empty ? PianoRollModel::kDefaultTop : static_cast<float>(high);
        r.topNote = std::clamp(r.topNote, roll_.gridRect().h / r.rowH - 1.0f, 127.0f);
        rollSelected_ = selectedIndex(); // the identity (pitch + start) resolved against the current notes
        r.selected = rollSelected_;
        r.playFraction = -1.0f;
        int playTick = -1;
        if (st.playing && v.playStep > 0)
        {
            r.playFraction = (static_cast<float>(v.playStep - 1) + v.playFraction) / static_cast<float>(v.length);
            playTick = static_cast<int>((static_cast<float>(v.playStep - 1) + v.playFraction) * 120.0f);
        }
        // The note being recorded and held on this track: its rectangle grows to the playhead until the release.
        r.recFrom = -1;
        if (st.recArmed && v.recNoteTrack == st.selectedTrack - 1)
        {
            r.recFrom = v.recNoteStart;
            r.recNote = v.recNote;
            r.recTo = playTick >= 0 ? std::max(playTick, v.recNoteStart + 8) : v.recNoteStart + 8;
        }
        (void) nowMs;
        return r;
    }

    // ---- the roll's gestures (the user's spec): the touch only scrolls; the notes are chosen by the selector ----
    //   drag the note field  pans the pitches (whether or not the finger is over a note)
    //   the keys' strip      press + drag up/down zooms the pitches about the finger
    //   the velocity lane    opens the MOTION tab (the velocity graph)
    //   the selector         walks the elements and, among the notes, cycles them (never the touch)
    // The pan and the zoom are the user's view from their first lpx of travel (rollUserView_), kept across frames.
    // A zoom is measured from the press, not from the last event: the finger's whole travel counts, event by event.
    bool rollTouch(const hal::ControlEvent& e, UiContext&)
    {
        const float x = touch::x(e), y = touch::y(e);
        const auto keys = roll_.keysRect();
        const auto lane = roll_.laneRect();
        if (e.value == touch::kUp)
        {
            rollZoom_ = rollPanning_ = false;
            return true;
        }
        if (e.value != touch::kDown)
            return false;
        if (y >= lane.y) // the velocity lane: open the motion tab (the velocity graph)
        {
            if (host_->open("track.motion"))
                host_->setBackTarget("track.sequence"); // BACK returns to the roll, not to the track menu
            return true;
        }
        if (y >= keys.y && x < keys.x + keys.w) // the keys' strip: press + drag up/down zooms, about the finger
        {
            rollZoom_ = true;
            zoomRowH_ = roll_.rowH;
            zoomY_ = y;
            zoomAnchor_ = roll_.topNote - (y - roll_.gridRect().y) / roll_.rowH; // the pitch under the finger
            return true;
        }
        rollPanning_ = true; // the note field: the drag pans, whatever it lands on
        touchY_ = y;
        return true;
    }

    // The lowest pitch the view can have at its top edge: C0 as its bottom row.
    float lowestTop() const noexcept { return roll_.gridRect().h / roll_.rowH - 1.0f; }

    bool rollMove(float y)
    {
        const auto g = roll_.gridRect();
        if (rollZoom_)
        {
            // Dragged up: the rows grow. The pitch that was under the finger stays under it.
            roll_.rowH = std::clamp(zoomRowH_ * std::exp(-(y - zoomY_) * kZoomPerLpx), roll_.fitRowH,
                                    PianoRollModel::kMaxRowH);
            roll_.topNote = std::clamp(zoomAnchor_ + (y - g.y) / roll_.rowH, lowestTop(), 127.0f);
            if (roll_.rowH > roll_.fitRowH)
                rollUserView_ = true;
            else if (y > zoomY_)
                rollUserView_ = false; // zoomed out as far as it goes: the notes' range again
            return true;
        }
        if (! rollPanning_)
            return false;
        const float dy = y - touchY_;
        if (dy != 0.0f) // the rows follow the finger, a row per row's height
        {
            roll_.topNote = std::clamp(roll_.topNote + dy / roll_.rowH, lowestTop(), 127.0f);
            rollUserView_ = true;
            touchY_ = y;
        }
        return true;
    }

    // The selection is a note's identity (pitch + start), not an index: sorting after every move would make the
    // highlight jump between notes (and an erased duplicate made notes disappear — both fixed).
    void selectNote(int index)
    {
        if (index < 0 || index >= static_cast<int>(view().notes.size()))
            return;
        const auto& n = view().notes[static_cast<std::size_t>(index)];
        selectIdentity(n.note, n.start);
    }
    void selectIdentity(std::uint8_t note, int start)
    {
        selNote_ = note;
        selStart_ = start;
        selValid_ = true;
        // The selector's note is in view: a zoomed-in view that scrolled past it follows (the note a quarter down).
        const float rows = roll_.gridRect().h / roll_.rowH;
        const float pitch = static_cast<float>(note);
        if (rollUserView_ && (pitch > roll_.topNote || pitch < roll_.topNote - rows + 1.0f))
            roll_.topNote = std::clamp(pitch + (rows - 1.0f) * 0.25f, lowestTop(), 127.0f);
    }

    // The selected note's index now (the first with its pitch and start), −1 when the selection is empty.
    int selectedIndex() const
    {
        if (! selValid_)
            return -1;
        const auto& v = view();
        for (int i = 0; i < static_cast<int>(v.notes.size()); ++i)
        {
            const auto& n = v.notes[static_cast<std::size_t>(i)];
            if (n.note == selNote_ && n.start == selStart_)
                return i;
        }
        return -1;
    }

    // Step i's (0-based) value of column k: its lock, else the track value (SEQ-038).
    float targetValue(int k, int step) const
    {
        const std::string_view key = kColumnIds[static_cast<std::size_t>(k)];
        const auto scope = host_->state().trackScope();
        float v = 0;
        if (host_->values().lockOf(key, scope, step + 1, v))
            return v;
        return host_->values().get(key, scope);
    }

    // --- step keys / cells ---
    void stepKey(int n, bool down)
    {
        if (down)
        {
            pressStep_ = n;
            for (int k = 0; k < kTargetColumns; ++k)
                pressLocked_[static_cast<std::size_t>(k)] = lockNow(k, n, pressLock_[static_cast<std::size_t>(k)]);
            return;
        }
        if (n != pressStep_)
            return;
        pressStep_ = 0;
        for (int k = 0; k < kTargetColumns; ++k) // hold + turn made a lock: no toggle (UID-759)
        {
            float v = 0;
            const bool locked = lockNow(k, n, v);
            if (locked != pressLocked_[static_cast<std::size_t>(k)] ||
                (locked && v != pressLock_[static_cast<std::size_t>(k)]))
                return;
        }
        // A note track: the step key is the trigger, as on the hardware elsewhere — a step without notes gets the
        // track's NOTE 1, a step with notes loses them (the grid, the lamps and the roll follow the notes). The
        // hold ≥ 500 ms kept the step for a lock: its release only selects the target.
        if (view().noteTrack && host_->state().stepHeld != firstStep() + n)
            host_->command({"seq.stepNote", host_->state().selectedTrack - 1, firstStep() + n - 1, 0});
        toggleTarget(n);
    }
    bool lockNow(int k, int n, float& v) const
    {
        return host_->values().lockOf(kColumnIds[static_cast<std::size_t>(k)], host_->state().trackScope(), firstStep() + n, v);
    }
    void toggleTarget(int n) { targets_ ^= std::uint64_t {1} << (firstStep() + n - 1); }
    void selectBar(int b)
    {
        if (b >= 1 && b <= barCount())
            host_->state().shownBar = b - 1; // bars past the length stay disabled (UID-754)
    }

    // --- bottom row ---
    // `true`: the control opened a popup, which takes the touch's release (the button is not held by the finger).
    bool activate(int control, int segment)
    {
        if (control != kLenFocus)
            editing_ = false;
        bool opened = false;
        switch (control)
        {
        case 0:
            setTriggerType(segment >= 0 ? segment : (triggerType() + 1) % 3);
            break;
        case kLenFocus: // a push or a middle tap starts / ends the edit; a tap on the left / right third steps
            if (editing_ && segment == 0)
                stepLength(-1);
            else if (editing_ && segment == 2)
                stepLength(1);
            else
                editing_ = ! editing_;
            break;
        case 1:
            selectBar(segment >= 0 ? segment + 1 : bar() % barCount() + 1);
            break;
        case 2:
            opened = askClear();
            break;
        case 3:
            opened = quantize();
            break;
        default:
            break;
        }
        focus_ = control;
        return opened;
    }

    // The step path's focus order: TYPE, LENGTH (id 4), BAR, CLEAR, QUANTIZE.
    void stepFocus(int d)
    {
        constexpr int order[] = {0, kLenFocus, 1, 2, 3};
        int at = 0;
        while (at < static_cast<int>(std::size(order)) && order[at] != focus_)
            ++at;
        focus_ = order[std::clamp(at + d, 0, static_cast<int>(std::size(order)) - 1)];
    }

    // TRACK LENGTH by `by` steps (1–64; the pattern's length follows the pattern).
    void stepLength(int by)
    {
        const int n = std::clamp(view().length + by, 1, core::kStepsPerPattern);
        setTrackParam(*host_, "seq.trackLength", host_->state().selectedTrack, static_cast<float>(n));
        host_->state().shownBar = std::min(host_->state().shownBar, (n - 1) / kStepsPerBar);
    }

    // The steps an action works on: the shown bar's targets, else every step of the bar (bit n = step n + 1).
    std::uint16_t barSteps() const noexcept
    {
        const auto shown = static_cast<std::uint16_t>(targets_ >> firstStep() & kBarMask);
        return shown != 0 ? shown : kBarMask;
    }

    // `true`: the domain's message asks first, and takes the touch's release.
    bool askClear()
    {
        const auto& v = view();
        int triggers = 0;
        for (int n = 0; n < v.length; ++n)
            triggers += v.cells[static_cast<std::size_t>(n)].kind != StepKind::Empty ? 1 : 0;
        if (triggers == 0)
        {
            host_->showToast("No triggers to clear");
            return false;
        }
        // The domain asks "Clear N triggers on track T?" (CANCEL / CLEAR) and clears on CLEAR — every trigger of
        // the track's pattern (b = −1: all bars, the user's spec), the notes with them on a note track.
        host_->command({"seq.confirmClear", host_->state().selectedTrack - 1, -1, 0});
        return true;
    }

    // `true`: the roll's QUANTIZE menu opened, and takes the touch's release.
    bool quantize()
    {
        if (view().noteTrack) // the roll: the QUANTIZE menu (grid + swing + APPLY), not the offsets'
        {
            openQuantize(*host_, host_->state().selectedTrack - 1);
            return true;
        }
        const auto& v = view();
        const auto mask = barSteps();
        int moved = 0;
        for (int n = 0; n < kStepsPerBar; ++n)
        {
            const auto& c = v.cells[static_cast<std::size_t>(firstStep() + n)];
            moved += (mask >> n & 1u) != 0 && c.kind != StepKind::Empty && c.offset24 != 0 ? 1 : 0;
        }
        host_->command({"seq.quantize", host_->state().selectedTrack - 1, bar() - 1, mask});
        char text[48];
        std::snprintf(text, sizeof text, "Quantized %d trigger%s", moved, moved == 1 ? "" : "s");
        host_->showToast(text);
        return false;
    }

    bool touchAt(const hal::ControlEvent& e, UiContext& ctx)
    {
        const float x = touch::x(e), y = touch::y(e);
        const bool note = view().noteTrack;
        if (note && y >= kRollPanel.y && y < kRollPanel.y + kRollPanel.h && e.value != touch::kDrag)
            return rollTouch(e, ctx); // the roll's panel: its own gestures
        if (e.value == touch::kUp)
        {
            if (touchStep_ > 0)
            {
                if (heldByTouch_)
                {
                    if (host_->state().stepHeld == touchStep_)
                        host_->state().stepHeld = 0;
                }
                else
                    toggleTarget(touchStep_);
            }
            touchStep_ = 0;
            heldByTouch_ = false;
            pressed_ = -1;
            return true;
        }
        if (e.value != touch::kDown)
            return false;
        bool opened = false; // the press opened a popup
        if (! note)
            if (const int n = StepGrid::stepAt(x, y); n > 0)
            {
                touchStep_ = n;
                touchAtMs_ = ctx.nowMs;
                heldByTouch_ = false;
                return true;
            }
        if (const int seg = segmentAt(note ? kTriggerTypeWide : kTriggerType, 3, x, y); seg >= 0)
            activate(0, seg);
        else if (! note && contains(kLength, x, y))
        {
            pressed_ = kLenFocus;
            activate(kLenFocus, segmentAt(kLength, 3, x, y));
        }
        else if (const int b = segmentAt(kBar, kBarsMax, x, y); b >= 0)
            activate(1, b);
        else if (contains(kClear, x, y))
        {
            pressed_ = 2;
            opened = activate(2, -1);
        }
        else if (contains(kQuantize, x, y))
        {
            pressed_ = 3;
            opened = activate(3, -1);
        }
        else
            return false;
        // The press opened a popup: the popup takes the release, so the button is not left showing its press.
        if (opened)
            pressed_ = -1;
        return true;
    }

    // --- per frame: long-press hold ---
    void sync(double nowMs)
    {
        if (host_ == nullptr)
            return;
        if (touchStep_ > 0 && ! heldByTouch_ && nowMs - touchAtMs_ >= kLongPressMs)
        {
            heldByTouch_ = true;
            host_->state().stepHeld = touchStep_; // a long-press holds the step (sequence.md "Interactions")
        }
    }

    ScreenHost* host_;
    mutable StepGridModel model_ {};
    mutable PianoRollModel roll_ {};
    // The roll's gesture state: the touch in flight (a pan or a zoom), and where the selector stands.
    float touchY_ = 0; // the pan: where the finger was
    bool rollZoom_ = false, rollPanning_ = false;
    bool rollNotes_ = false;    // the selector is among the roll's notes (else over the screen's elements)
    bool editing_ = false;      // LENGTH takes the rotary's turns (the step path)
    std::uint8_t selNote_ = 60; // the selection's identity: pitch + start (stable across re-sorts)
    int selStart_ = 0;
    bool selValid_ = false;
    mutable int rollSelected_ = -1; // the selected note's index as of the last frame (resolved from the identity)
    // The roll's pitch view: fitted until the user pans or zooms it (their view stays, until the scene or the track
    // changes). A zoom starts from the press: the row height then, where the finger went down, and the pitch under it.
    mutable bool rollUserView_ = false;
    mutable bool rollSized_ = false; // a frame fitted the rows (until then: the model's default row height)
    mutable int rollViewScene_ = 1, rollViewTrack_ = 1;
    float zoomRowH_ = 0, zoomY_ = 0, zoomAnchor_ = 0;
    mutable int bar_ = 1;
    std::uint64_t targets_ = 0; // bit s = pattern step s (0-based) is a target
    int focus_ = 0;             // TRIGGER TYPE has the focus on entry (mockup)
    int pressed_ = -1;
    int pressStep_ = 0;
    std::array<bool, kTargetColumns> pressLocked_ {};
    std::array<float, kTargetColumns> pressLock_ {};
    int touchStep_ = 0;
    double touchAtMs_ = 0;
    bool heldByTouch_ = false;
    mutable std::array<std::array<char, 24>, kTargetColumns> columnText_ {};
};

std::unique_ptr<Widget> makeSequenceBody(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<SequenceBody>(a);
}
} // namespace

void registerSequence(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("StepGrid", &makeSequenceBody);
    screens.add(ScreenSpec {.id = "track.sequence",
                            .title = "SEQUENCE",
                            .parent = "track.menu",
                            .body = BodyTemplate::Grid,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = {},
                            .bodyComponent = "StepGrid",
                            .strip = {"SEQUENCE",
                                      {"seq.offset", "seq.retriggerCount", "seq.retriggerSpeed", "seq.shift",
                                       "seq.shiftArea", "seq.transpose"},
                                      1u << 3}}); // separator before column 4 (KnobStrip groupMask)
}
} // namespace gui::screens
