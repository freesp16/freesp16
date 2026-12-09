// The QUANTIZE popup of a note track (the user's spec): a small menu over the roll — the quantize grid
// (1/1 … 1/32 and the triplets, 1/16 default), the swing −50…+50 % in both directions, and APPLY, which
// quantizes the pattern's notes' starts (domain::quantizeNotes, one undo step). The knob strip binds:
// knob 1 = swing (±5 % a detent), knob 2 = grid; the Selector walks the rows, its push = APPLY; BACK leaves the
// menu without quantizing.

#include "gui/core/Layout.h"
#include "gui/core/Popup.h"
#include "gui/core/PopupSpec.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Touch.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/Button.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>

namespace gui::screens
{
namespace
{
namespace L = layout;
namespace tk = ::gui::tokens;
using Kind = hal::ControlEvent::Kind;

// The standard grids in ticks (120 = a 1/16; the triplets a quarter's third).
struct GridChoice
{
    int ticks;
    std::string_view label;
};
constexpr std::array<GridChoice, 8> kGrids {{{1920, "1/1"},
                                             {960, "1/2"},
                                             {480, "1/4"},
                                             {240, "1/8"},
                                             {120, "1/16"}, // the default (the row the popup opens on)
                                             {60, "1/32"},
                                             {160, "1/8T"},
                                             {80, "1/16T"}}};

constexpr RectF kPanel {336, 96, 608, 416}; // the small menu over the roll (the roll stays readable behind)
constexpr float kRowH = 42, kRowsTop = 64;
constexpr RectF kApply {kPanel.x + kPanel.w - 152, kPanel.y + kPanel.h - 72, 128, 56};
constexpr RectF kSwing {kPanel.x + 232, kPanel.y + kPanel.h - 72, kPanel.w - 408, 56};

// The swing / grid the last APPLY used (the popup reopens there; defaults: 1/16, straight).
int gLastGrid = 120;
int gLastSwing = 0;

class QuantizePopup final : public PopupWidget
{
public:
    QuantizePopup(int track, int gridTicks, int swingPercent, ScreenHost& h)
        : PopupWidget(PopupSpec::Kind::List), track_(track), grid_(gridTicks), swing_(swingPercent), host_(h)
    {
        for (int i = 0; i < static_cast<int>(kGrids.size()); ++i)
            if (kGrids[static_cast<std::size_t>(i)].ticks == grid_)
                focus_ = row_ = i;
    }

    RectF bounds() const noexcept override { return kPanel; }
    std::span<const PopupBinding> bindings() const override { return bindings_; }
    bool swallowsEncoders() const override { return true; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        draw::panel(dl, p, kPanel);
        dl.text(kPanel.x + 24, kPanel.y + 32, Align::Left, TextStyleId::Title, p.text1, "QUANTIZE");
        for (int i = 0; i < static_cast<int>(kGrids.size()); ++i)
        {
            const RectF r {kPanel.x + 24, kRowsTop + kRowH * static_cast<float>(i), 184, kRowH - 6};
            const bool current = kGrids[static_cast<std::size_t>(i)].ticks == grid_;
            Button::draw(dl, ctx, r,
                         {kGrids[static_cast<std::size_t>(i)].label,
                          current ? ButtonStyle::Primary : ButtonStyle::Plain, false, pressedRow_ == i,
                          focus_ == i && current});
        }
        // The swing row: −50…+50 %, both directions (negative = ahead of the grid).
        dl.text(kSwing.x, kSwing.y + 14, Align::Left, TextStyleId::Caption, p.text3, "SWING");
        char value[16];
        const int n = std::snprintf(value, sizeof value, "%d%% %s", std::abs(swing_), swing_ < 0 ? "EARLY" : "LATE");
        dl.text(kSwing.x + kSwing.w, kSwing.y + 32, Align::Right, TextStyleId::Value, p.text1,
                std::string_view(value, static_cast<std::size_t>(std::max(0, n))));
        dl.fill({kSwing.x, kSwing.y + 44, kSwing.w, 1}, p.border);
        dl.fill({kSwing.x, kSwing.y + 44, kSwing.w * (static_cast<float>(swing_) + 50.0f) / 100.0f, 4}, p.accent, 2);
        Button::draw(dl, ctx, kApply, {"APPLY", ButtonStyle::Primary, false, pressedApply_,
                                       focus_ == static_cast<int>(kGrids.size())});
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        const int rows = static_cast<int>(kGrids.size());
        const float x = touch::x(e), y = touch::y(e);
        if (e.kind == Kind::Turn && e.control >= sp16::Control::Knob1 && e.control <= sp16::Control::Knob6)
        {
            const int knob = static_cast<int>(e.control) - static_cast<int>(sp16::Control::Knob1);
            if (knob == 0) // swing
            {
                swing_ = std::clamp(swing_ + e.value * 5, -50, 50);
                return true;
            }
            if (knob == 1) // grid
            {
                row_ = std::clamp(row_ + e.value, 0, rows - 1);
                grid_ = kGrids[static_cast<std::size_t>(row_)].ticks;
                focus_ = row_;
                return true;
            }
            return false;
        }
        if (e.control == sp16::Control::Selector && e.kind == Kind::Turn)
        {
            focus_ = std::clamp(focus_ + e.value, 0, rows);
            if (focus_ < rows)
                row_ = focus_;
            return true;
        }
        if (e.control == sp16::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (focus_ == rows)
                return apply();
            row_ = focus_;
            grid_ = kGrids[static_cast<std::size_t>(row_)].ticks;
            return true;
        }
        if (e.control == sp16::Control::Back && e.kind == Kind::Press)
        {
            closed = true; // the menu is left as it came: nothing is quantized
            return true;
        }
        if (touch::isTouch(e))
        {
            if (contains(kApply, x, y))
            {
                if (e.value == touch::kDown)
                {
                    pressedApply_ = true;
                    return true;
                }
                if (e.value == touch::kUp && pressedApply_)
                {
                    pressedApply_ = false;
                    return apply();
                }
            }
            if (y >= kRowsTop && y < kRowsTop + kRowH * rows && x >= kPanel.x && x < kPanel.x + 220)
            {
                if (e.value == touch::kDown)
                {
                    pressedRow_ = std::clamp(static_cast<int>((y - kRowsTop) / kRowH), 0, rows - 1);
                    return true;
                }
                if (e.value == touch::kUp && pressedRow_ >= 0)
                {
                    row_ = pressedRow_;
                    pressedRow_ = -1;
                    grid_ = kGrids[static_cast<std::size_t>(row_)].ticks;
                    return true;
                }
            }
        }
        (void) ctx;
        return false;
    }

    bool apply()
    {
        gLastGrid = grid_;
        gLastSwing = swing_;
        host_.command({"seq.quantizeNotes", track_, grid_, swing_});
        host_.showToast("Quantized");
        closed = true;
        return true;
    }

    int track_ = 0, grid_ = 120, swing_ = 0, focus_ = 4, row_ = 4;
    bool pressedApply_ = false;
    int pressedRow_ = -1;
    ScreenHost& host_;
    std::array<PopupBinding, 2> bindings_ {PopupBinding {0, "quantize.swing"}, PopupBinding {1, "quantize.grid"}};
};
} // namespace

void openQuantize(ScreenHost& host, int track)
{
    host.showPopup(std::make_unique<QuantizePopup>(track, gLastGrid, gLastSwing, host));
}
} // namespace gui::screens
