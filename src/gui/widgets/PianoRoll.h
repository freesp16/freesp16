// PianoRoll (v1 ui/widgets/PianoRoll, ported to the v2 canvas and the v2 theme): the SEQUENCE screen's piano roll of
// a note track — the whole pattern always in view, zoom and pan on the pitch axis only.
//
//   panel {16, 152, 1248, 208} (the SEQUENCE body above its trigger strip): ruler + keys + grid + velocity lane
//   (rulerH = 22, laneH = 40, keys 64 wide); the whole pattern always in view.
//
// Interaction (the user's spec, implemented by the SEQUENCE body; the widget exposes the geometry):
//   drag in the note field        pan the pitches (topNote += dy / rowH)
//   drag on the keys' strip       zoom the pitches about the finger ("press and up/down regulates")
//   tap in the note field         select the topmost note of that vertical segment (empty tap: nothing)
//   the wheel with a selection    cycle the notes of the tapped segment
// No time zoom: the playhead (playFraction) always stays on screen.
#pragma once

#include "gui/core/Widget.h"

#include "core/Limits.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>

namespace gui
{
// One sounding note of the view (the app gathers them from the pattern's notes; ticks, 120 = one step).
struct RollNote
{
    std::uint8_t note = 60;      // 0–127
    std::uint8_t velocity = 100; // 1–127
    int start = 0;               // ticks from the pattern's start
    int length = 120;            // ticks, ≥ 1
};

struct PianoRollModel
{
    int lengthSteps = 16;                  // the pattern's length in steps (the roll spans it)
    std::span<const RollNote> notes {};    // sounding in the view (all of the pattern; the roll spans it all)
    std::uint32_t colour = 0;              // the track colour
    bool muted = false;                    // notes at 40 %
    float playFraction = -1;               // 0–1 across the view while playing; negative = none
    int recFrom = -1;                      // the note being recorded and held: its start tick (−1 none), its pitch
    int recTo = 0;                         // and the tick its rectangle has grown to (the playhead while playing)
    int recNote = 60;                      //
    // The pitch view (the body owns it across frames): the pitch at the grid's top edge and a row's height. The
    // defaults are v1's view of a roll with nothing to fit (no notes yet).
    static constexpr float kDefaultTop = 76.0f, kDefaultRowH = 11.0f;
    float topNote = kDefaultTop; // the pitch of the grid's top edge (B4-ish at the default zoom)
    float rowH = kDefaultRowH;   // a row's height in lpx (the default view: 22 rows)
    float fitRowH = 8.0f;   // the fitted height (the host computes it from the notes' range)
    int selected = -1;      // index into notes, −1 = none (the selection ring + the bottom row)
    // The panel on the canvas: the roll takes the upper part of the SEQUENCE body (y contentTop … −120, where the
    // button row begins); below it the host draws the track's step triggers (SequenceScreen's trigger strip).
    RectF panel {16, 152, 1248, 208};
    static constexpr float kRulerH = 22, kGap = 4, kLaneH = 40, kKeyW = 64;
    static constexpr float kMaxRowH = 28.0f; // the zoom-in limit: one semitone = 28 lpx
    RectF inner() const noexcept { return {panel.x + 16, panel.y + 6, panel.w - 32, panel.h - 12}; }
    RectF gridRect() const noexcept
    {
        const auto in = inner();
        return {in.x + kKeyW, in.y + kRulerH + kGap, in.w - kKeyW, in.h - kRulerH - kLaneH - 2 * kGap};
    }
    RectF laneRect() const noexcept
    {
        const auto g = gridRect();
        return {g.x, g.y + g.h + kGap, g.w, kLaneH};
    }
    RectF keysRect() const noexcept { return {inner().x, gridRect().y, kKeyW, gridRect().h}; }
    float noteY(float note) const noexcept { return gridRect().y + (topNote - note) * rowH; }
    float xOfTick(int tick) const noexcept
    {
        const auto g = gridRect();
        const float span = static_cast<float>(std::max(1, lengthSteps)) * 120.0f;
        return g.x + g.w * static_cast<float>(tick) / span;
    }
    int tickAt(float x) const noexcept
    {
        const auto g = gridRect();
        if (x < g.x)
            return 0;
        const float span = static_cast<float>(std::max(1, lengthSteps)) * 120.0f;
        return static_cast<int>((x - g.x) / g.w * span);
    }
    // The pitch under a grid point (the row's bottom edge), −1 outside.
    int noteAt(float x, float y) const noexcept
    {
        const auto g = gridRect();
        if (x < g.x || y < g.y || y >= g.y + g.h)
            return -1;
        return static_cast<int>(std::floor(topNote - (y - g.y) / rowH));
    }
    // The note of the view under a point (the tap's selection; the topmost of overlapping bars), −1 = none.
    int pick(float x, float y) const noexcept;
    // The notes sharing the picked note's pitch row (the wheel cycles them in order).
    void rowOf(int index, int* first, int* count) const noexcept;
};

class PianoRoll final : public Widget
{
public:
    explicit PianoRoll(const PianoRollModel* model = nullptr) noexcept : model_(model) {}
    RectF bounds() const noexcept override { return model_ != nullptr ? model_->panel : RectF {16, 152, 1248, 208}; }
    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (model_ != nullptr)
            draw(dl, ctx, *model_);
    }
    static void draw(DrawList&, const UiContext&, const PianoRollModel&);

private:
    const PianoRollModel* model_;
};
} // namespace gui
