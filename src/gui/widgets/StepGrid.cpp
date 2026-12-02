#include "gui/widgets/StepGrid.h"

#include "gui/theme/Draw.h"

#include <algorithm>

#include <cstdio>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
constexpr const char* kNumbers[] = {"1", "2",  "3",  "4",  "5",  "6",  "7",  "8",
                                    "9", "10", "11", "12", "13", "14", "15", "16"};
} // namespace

int StepGrid::stepAt(float x, float y) noexcept
{
    if (y < kCellY - 8 || y >= kCellY + kCellH + 8 || x < kCellX0 - 8)
        return 0;
    const int n = static_cast<int>((x - kCellX0 + 8) / kPitch) + 1;
    return n >= 1 && n <= kStepsPerBar ? n : 0;
}

int StepGrid::stepAtTop(float x, float y, float top, float cellH, float numbers) noexcept
{
    const float cellY = top + numbers;
    if (y < cellY - 8 || y >= cellY + cellH + 8 || x < kCellX0 - 8)
        return 0;
    const int n = static_cast<int>((x - kCellX0 + 8) / kPitch) + 1;
    return n >= 1 && n <= kStepsPerBar ? n : 0;
}

void StepGrid::draw(DrawList& dl, const UiContext& ctx, const StepGridModel& m)
{
    dl.fill(kPanel, ctx.palette.surface1, tk::radiusM);
    drawAt(dl, ctx, m, kCellY - 48.0f);
}

void StepGrid::drawAt(DrawList& dl, const UiContext& ctx, const StepGridModel& m, float top, float cellH, float numbers)
{
    const auto& p = ctx.palette;
    const float cellY = top + numbers;
    const float muted = m.muted ? 0.4f : 1.0f;
    for (int n = 1; n <= kStepsPerBar; ++n)
    {
        const RectF r {kCellX0 + kPitch * static_cast<float>(n - 1), cellY, kCellW, cellH};
        // Past the track's length (TRACK LENGTH): kept but not played, greyed to a quarter.
        const bool past = (m.bar - 1) * kStepsPerBar + n > m.length;
        const float dim = past ? 0.25f * muted : muted;
        const auto colour = theme::withOpacity(m.colour, dim);
        const float cx = r.x + r.w / 2;
        const bool boxed = (n - 1) % 4 == 0; // 1, 5, 9, 13 (UID-751)
        // The numbers as the grid has them: the box 26 above the cells' top, its digit 16 above (a strip whose
        // numbers band is tighter keeps the same 10 lpx between the box and the digit).
        const float digitY = cellY - std::min(16.0f, numbers * 0.45f);
        if (boxed)
            dl.stroke({cx - 14, digitY - 10, 28, 20}, past ? p.text3 : p.text2, 1, tk::radiusXs);
        dl.text(cx, digitY, Align::Centre, TextStyleId::Caption, past ? p.text3 : boxed ? p.text1 : p.text2,
                kNumbers[n - 1]);
        const bool target = (m.targets >> (n - 1) & 1u) != 0;
        if (target)
            dl.fill({r.x - 4, r.y - 4, r.w + 8, r.h + 8}, p.accentWeak, tk::radiusM);
        dl.fill(r, theme::withOpacity(p.surface3, dim), tk::radiusS);
        const auto& c = m.cells[static_cast<std::size_t>(n - 1)];
        // A locked step (any p-lock) in a lighter tint of the track colour, as on the step keys.
        const auto cellColour = c.locked ? theme::withOpacity(0xFF000000u | theme::lockedTint(m.colour), dim) : colour;
        switch (c.kind)
        {
        case StepKind::Full:
            dl.fill(r, cellColour, tk::radiusS);
            break;
        case StepKind::Half: // OQ-09: HALF drawn as the bottom half
            dl.fill({r.x, r.y + r.h / 2, r.w, r.h / 2}, cellColour, tk::radiusS);
            break;
        case StepKind::Param:
            dl.stroke({r.x + 1, r.y + 1, r.w - 2, r.h - 2}, cellColour, 2, tk::radiusS);
            dl.fill({cx - 4, r.y + r.h / 2 - 4, 8, 8}, p.mod, 4);
            break;
        case StepKind::Empty:
            break;
        }
        if (c.kind != StepKind::Empty && c.retrigCount > 1)
        {
            char buf[16]; // lint-ok: text buffer size
            std::snprintf(buf, sizeof buf, "\xC3\x97%d", c.retrigCount);
            const auto text = c.kind == StepKind::Param ? p.text1 : p.onAccent;
            dl.text(cx, r.y + 18, Align::Centre, TextStyleId::Caption, past ? theme::withOpacity(text, 0.4f) : text,
                    buf);
        }
        if (n == m.playStep)
            dl.stroke({r.x - 3, r.y - 3, r.w + 6, r.h + 6}, p.playhead, 2, tk::radiusM);
        if (n == m.heldStep)
            draw::focusRing(dl, p, r, tk::radiusS);
    }
}
} // namespace gui
