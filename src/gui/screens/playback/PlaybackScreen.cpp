// PLAYBACK (07-ui-design/screens/playback.md; UI-235…239, UI-344, UID-700…714; v1 ui/screens/playback). Template
// rail+content, context bar trackContext (BACK + track box). WaveformEditor + OverviewStrip + ZoomGauge of the
// selected track's sample; rail SET SLICE · SET SCALE · REVERSE · GRID SNAP; strip PITCH, START, LOOP START, LENGTH,
// LOOP, TRIGGER MODE (the voice parameters).
//   - START / LOOP START / LENGTH are always stored in sample frames (the engine's unit); END = START + LENGTH.
//     GRID SNAP snaps a dragged START / LOOP START / END flag to the drawn slice grid (the equal grid of N =
//     gridCount, or the moved / added points, SLC-011), and a detent of their knobs moves the flag one grid line,
//     PLY-004.
//   - The active cursor is the flag whose value changed last (encoder, lock or drag); the rotary zooms in time about
//     it, SHIFT + rotary zooms vertically (UI-237); a tap on the overview moves the window (M p.36); a drag on a flag
//     moves it with snapping (UI-209).
//   - While a step is held, locked S / L / E positions show as mod ghost flags (UID-707).
// v2: the sample comes from the "samples" view, the slice grid from "slices" (gui/screens/setslice/SliceView.h).
// v1's playback.gridSnap has no catalogue row yet: GRID SNAP reads OFF until the domain provides the key.
#include "deck/boards/sp16/Controls.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/setslice/SliceView.h"

#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/WaveformEditor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>

namespace gui::screens
{
namespace
{
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
constexpr std::string_view kCursorIds[] = {"playback.start", "playback.loopStart", "playback.length"};
constexpr int kMaxSlices = core::kStepsPerPattern; // SET SLICE: up to 64 slices (SLC-001)
constexpr float kV1FrameSpan = 16777215.0f;         // 2^24 − 1

class PlaybackBody final : public Widget, public RailOwner, public StripOwner
{
public:
    // START / LOOP START / LENGTH step 441 frames a detent: the panel encoder's acceleration is capped by the selected
    // track's sample instead.
    long long stripSteps(int column0, const ColumnSpec& spec, bool fine) const override
    {
        if (column0 < 1 || column0 > 3 || host_ == nullptr)
            return -1;
        if (fine || ! (spec.coarseStep > 0))
            return 0;
        const auto frames = sampleOf(*host_, host_->state().selectedTrack).frames;
        return std::llround(static_cast<double>(frames) / static_cast<double>(spec.coarseStep));
    }

    // START / LOOP START / LENGTH draw their value track over v1's frame span (2^24 − 1 frames, v1's ParamSpec
    // range) while v2 stores up to 2·10^9 frames: a display-only copy of the column's spec, turns keep the catalogue's.
    void stripColumn(int column0, ParamColumnModel& c) const override
    {
        if (column0 < 1 || column0 > 3 || c.spec == nullptr)
            return;
        auto& shown = shownSpecs_[static_cast<std::size_t>(column0 - 1)];
        shown = *c.spec;
        shown.maxValue = std::min(shown.maxValue, kV1FrameSpan);
        c.spec = &shown;
    }

    // GRID SNAP: a detent of the START / LOOP START / LENGTH knobs moves the flag one grid line from the line it is on
    // (the SHIFT turn too: the flag stays on the grid), as a dragged flag lands on the lines (PLY-004). The turn starts
    // from the line, not from the column's own 441-frame step: that one snapped straight back onto the line it started
    // from, so a snapped knob never moved. While a step is held the turn edits the step's lock, as the shell's do.
    bool stripTurn(int column0, const ColumnSpec&, int detents, bool) override
    {
        if (column0 < 1 || column0 > 3 || host_ == nullptr || detents == 0)
            return false;
        auto& h = *host_;
        const auto& st = h.state();
        if (! trackFlag(h, "playback.gridSnap", st.selectedTrack))
            return false; // the shell's own step
        const int k = column0 - 1;
        const auto key = kCursorIds[static_cast<std::size_t>(k)];
        const auto scope = st.trackScope();
        const auto m = model();
        if (! hasGrid(m))
            return false; // no sample or no grid drawn: the shell's own step
        float v = h.values().get(key, scope);
        if (st.stepHeld > 0) // the held step's lock, or the track's value where the step has none
            h.values().lockOf(key, scope, st.heldPatternStep(), v);
        // The flag's frame now: START / LOOP START are frames, LENGTH the END's distance from START (0 or less = the
        // whole sample). A LOOP START below START is shown at START: it moves on from there.
        const bool end = k == 2;
        const std::int64_t now = end   ? (v > 0.0f ? m.start + static_cast<std::int64_t>(v) : m.frames)
                                 : k == 1 ? std::max(static_cast<std::int64_t>(v), m.start)
                                          : static_cast<std::int64_t>(v);
        const auto line = std::clamp<std::int64_t>(nearestLine(now, m, end) + detents, lowestLine(k, m),
                                                   lineCount(m) - 1);
        const std::int64_t at = lineFrame(line, m, end);
        const float nv = end ? static_cast<float>(std::max<std::int64_t>(1, at - m.start))
                             : static_cast<float>(at);
        if (st.stepHeld > 0)
            h.values().setLock(key, scope, st.heldPatternStep(), nv);
        else
            setTrackParam(h, key, st.selectedTrack, nv);
        return true;
    }

    // The rail (SET SLICE · SET SCALE · REVERSE · GRID SNAP) is the shell's; the rotary zooms the waveform (UI-237), so
    // the rail gets the focus with SHIFT + push (Shell) and turning past GRID SNAP returns it here.
    bool railFocusEnter(int) override { return true; }

    explicit PlaybackBody(const BodyArgs& a) noexcept : host_(a.host) {}
    RectF bounds() const noexcept override { return {224, L::contentTop, 1040, L::contentH}; }

    // The editor model of the selected track now (also used by the tests).
    WaveformModel model() const
    {
        WaveformModel m;
        if (host_ == nullptr)
            return m;
        auto& h = *host_;
        const auto& st = h.state();
        const int t = st.selectedTrack;
        view_ = sampleOf(h, t);
        m.colour = theme::trackColour(padColour(h, t));
        m.overview = view_.empty() ? nullptr : view_.overview;
        m.frames = view_.frames;
        m.gridSnap = trackFlag(h, "playback.gridSnap", t);
        m.gridCount = SliceView {}.gridCount;
        if (const auto* sl = h.viewAs<SliceView>("slices")) // the track's slice grid and its points (SLC-011)
        {
            m.gridCount = sl->gridCount;
            const auto n = std::min<std::size_t>(sl->starts.size(), kMaxSlices);
            if (n > 0 && sl->customPoints)
            {
                std::copy_n(sl->starts.begin(), n, points_.begin());
                points_[n] = view_.frames;
                m.slicePoints = {points_.data(), n + 1};
            }
        }
        m.loop = trackFlag(h, "playback.loop", t);
        m.reverse = trackFlag(h, "playback.reverse", t);
        const float vs = trackParam(h, "playback.start", t), vl = trackParam(h, "playback.loopStart", t),
                    vn = trackParam(h, "playback.length", t, static_cast<float>(m.frames));
        m.start = toFrames(vs, m);
        m.loopStart = std::max(m.start, toFrames(vl, m));
        m.end = std::clamp<std::int64_t>(m.start + static_cast<std::int64_t>(vn), m.start, m.frames);
        if (m.end <= m.start)
            m.end = m.frames;
        m.loopStart = std::min(m.loopStart, std::max<std::int64_t>(m.start, m.end - 1));
        const float pos = h.feeds().position(t);
        m.play = pos >= 0 && m.frames > 0 ? static_cast<std::int64_t>(pos * static_cast<float>(m.frames)) : -1;
        // Active cursor: the value that changed last (UID-704).
        const float now[3] = {vs, vl, vn};
        for (int k = 0; k < 3; ++k)
        {
            if (now[k] != last_[k] && seen_)
                active_ = k;
            last_[k] = now[k];
        }
        seen_ = true;
        m.activeCursor = active_;
        // Step hold: the locked positions as ghosts.
        if (st.stepHeld > 0)
            for (int k = 0; k < 3; ++k)
            {
                float v = 0;
                if (h.values().lockOf(kCursorIds[k], st.trackScope(), st.heldPatternStep(), v))
                {
                    m.ghostMask |= static_cast<std::uint8_t>(1u << k);
                    m.lockGhosts[static_cast<std::size_t>(k)] =
                        k == 2 ? std::min(m.frames, m.start + static_cast<std::int64_t>(v)) : toFrames(v, m);
                }
            }
        m.zoomX = zoomX_;
        m.zoomY = zoomY_;
        m.zoomCentre = centre_;
        return m;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto m = model();
        WaveformEditor::drawEditor(dl, ctx, WaveformEditor::kEditor, m);
        WaveformEditor::drawOverview(dl, ctx, WaveformEditor::kOverview, m);
        WaveformEditor::drawZoomGauge(dl, ctx, WaveformEditor::kGaugeX, WaveformEditor::kGaugeY, zoomLevel());
    }

    bool dirty(double) const override
    {
        return host_ != nullptr && host_->feeds().position(host_->state().selectedTrack) >= 0;
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == sp16::Control::Selector && e.kind == Kind::Turn)
        {
            zoom(e.value, host_->state().shift);
            return true;
        }
        if (touch::isTouch(e))
            return touchAt(e);
        return false;
    }

private:
    static std::int64_t toFrames(float v, const WaveformModel& m) noexcept
    {
        return std::clamp<std::int64_t>(static_cast<std::int64_t>(v), 0, m.frames);
    }
    // A sample with a grid behind its waveform: the slice points, or an equal grid of two or more.
    static bool hasGrid(const WaveformModel& m) noexcept
    {
        return m.frames > 0 && (m.slicePoints.size() >= 2 || m.gridCount > 1);
    }
    // GRID SNAP's grid (the one drawn behind the waveform) as the lines a flag takes, by index 0 … lineCount − 1: the
    // equal grid of N = gridCount (START / LOOP START take positions 1 … N at (n − 1)·frames / N; the END flag takes N
    // too, from the second position to the sample's end), or the moved / added slice points — their list ends with the
    // sample's end, which only the END takes.
    static std::int64_t lineCount(const WaveformModel& m) noexcept
    {
        return m.slicePoints.size() >= 2 ? static_cast<std::int64_t>(m.slicePoints.size()) - 1
                                         : static_cast<std::int64_t>(std::max(1, m.gridCount));
    }
    static std::int64_t lineFrame(std::int64_t line, const WaveformModel& m, bool end) noexcept
    {
        if (m.slicePoints.size() >= 2)
            return m.slicePoints[static_cast<std::size_t>(line + (end ? 1 : 0))];
        return (line + (end ? 1 : 0)) * m.frames / std::max<std::int64_t>(1, m.gridCount);
    }
    // The line nearest to frame f (the equal grid's in whole numbers, so no line's position is rounded twice; half
    // way rounds up).
    static std::int64_t nearestLine(std::int64_t f, const WaveformModel& m, bool end) noexcept
    {
        const std::int64_t count = lineCount(m);
        if (m.slicePoints.size() < 2)
        {
            const auto n = std::max<std::int64_t>(1, m.gridCount);
            const std::int64_t scaled = std::clamp<std::int64_t>(f, 0, m.frames) * n;
            const std::int64_t g = scaled / m.frames + ((scaled % m.frames) * 2 >= m.frames ? 1 : 0);
            return std::clamp<std::int64_t>(g - (end ? 1 : 0), 0, count - 1);
        }
        std::int64_t best = 0;
        for (std::int64_t k = 1; k < count; ++k)
            if (std::llabs(lineFrame(k, m, end) - f) < std::llabs(lineFrame(best, m, end) - f))
                best = k;
        return best;
    }
    // The lowest line flag k (0 S, 1 L, 2 E) takes: LOOP START's is the first at or after START, the END's the first
    // past it (a region keeps START ≤ LOOP START < END); without one, the last line.
    static std::int64_t lowestLine(int k, const WaveformModel& m) noexcept
    {
        const bool end = k == 2;
        const std::int64_t count = lineCount(m);
        std::int64_t lo = 0;
        if (k > 0)
            while (lo + 1 < count &&
                   (end ? lineFrame(lo, m, true) <= m.start : lineFrame(lo, m, false) < m.start))
                ++lo;
        return lo;
    }
    // The grid line nearest to f while GRID SNAP is on (the grid drawn behind the waveform).
    static std::int64_t snapFrame(std::int64_t f, int k, const WaveformModel& m) noexcept
    {
        if (! m.gridSnap || ! hasGrid(m))
            return f;
        const bool end = k == 2;
        return lineFrame(std::max(nearestLine(f, m, end), lowestLine(k, m)), m, end);
    }
    float zoomLevel() const noexcept
    {
        const double maxZoom = std::max(2.0, static_cast<double>(view_.frames) / 944.0);
        return static_cast<float>(std::log2(zoomX_) / std::log2(maxZoom));
    }
    void zoom(int detents, bool vertical)
    {
        if (vertical)
        {
            zoomY_ = std::clamp(zoomY_ * std::pow(2.0, detents / 4.0), 1.0, 8.0);
            return;
        }
        const auto m = model();
        const double maxZoom = std::max(1.0, static_cast<double>(m.frames) / 944.0);
        zoomX_ = std::clamp(zoomX_ * std::pow(2.0, detents / 2.0), 1.0, maxZoom);
        if (m.frames > 0) // zoom about the active cursor (UI-237)
        {
            const std::int64_t at = active_ == 0 ? m.start : active_ == 1 ? m.loopStart : m.end;
            centre_ = static_cast<double>(at) / static_cast<double>(m.frames);
        }
    }
    bool touchAt(const hal::ControlEvent& e)
    {
        const float x = touch::x(e), y = touch::y(e);
        const auto m = model();
        constexpr RectF plot {232, L::editorY, 944, L::editorH};
        if (e.value == touch::kUp)
        {
            drag_ = -1;
            return true;
        }
        if (e.value == touch::kDrag && drag_ >= 0)
        {
            moveCursor(drag_, WaveformEditor::frameAt(m, plot, x + grabDx_), m);
            return true;
        }
        if (e.value != touch::kDown)
            return false;
        const auto ov = WaveformEditor::kOverview;
        if (contains(ov, x, y) && m.frames > 0)
        {
            centre_ = static_cast<double>(std::clamp((x - ov.x - 24) / (ov.w - 48), 0.0f, 1.0f)); // move the window
            return true;
        }
        if (! contains(WaveformEditor::kEditor, x, y) || m.frames <= 0)
            return contains(WaveformEditor::kEditor, x, y);
        const float xs = WaveformEditor::xOf(m, plot, m.start), xl = WaveformEditor::xOf(m, plot, m.loopStart),
                    xe = WaveformEditor::xOf(m, plot, m.end);
        const bool top = y < 152 + 180;
        int best = -1;
        float bestD = 28;
        const float cand[3] = {xs + 12, xl + 12, xe - 12};
        for (int k = 0; k < 3; ++k)
        {
            if ((k == 1 && ! m.loop) || (k == 0) != top)
                continue;
            const float d = std::fabs(cand[k] - x);
            if (d < bestD)
                bestD = d, best = k;
        }
        if (best >= 0)
        {
            drag_ = best;
            active_ = best;
            grabDx_ = (best == 0 ? xs : best == 1 ? xl : xe) - x; // the marker keeps its offset from the finger
        }
        return true;
    }
    void moveCursor(int k, std::int64_t frame, const WaveformModel& m)
    {
        const int t = host_->state().selectedTrack;
        frame = std::clamp<std::int64_t>(snapFrame(frame, k, m), 0, m.frames);
        if (k == 2)
            setTrackParam(*host_, "playback.length", t, static_cast<float>(std::max<std::int64_t>(1, frame - m.start)));
        else
            setTrackParam(*host_, kCursorIds[k], t, static_cast<float>(frame));
    }

    ScreenHost* host_;
    double zoomX_ = 1, zoomY_ = 1, centre_ = 0.5;
    int drag_ = -1;
    float grabDx_ = 0;
    mutable SampleView view_ {};
    mutable std::array<std::int64_t, kMaxSlices + 1> points_ {};
    mutable std::array<ColumnSpec, 3> shownSpecs_ {};
    mutable float last_[3] = {0, 0, 0};
    mutable bool seen_ = false;
    mutable int active_ = 0;
};

std::unique_ptr<Widget> makeWaveformEditor(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<PlaybackBody>(a);
}
constexpr RailItemSpec kPlaybackRail[] = {{RailItemSpec::Kind::Button, "SET SLICE", "track.playback.setSlice"},
                                          {RailItemSpec::Kind::Button, "SET SCALE", "track.playback.setScale"},
                                          {RailItemSpec::Kind::Toggle, "REVERSE", {}, "playback.reverse"},
                                          {RailItemSpec::Kind::Toggle, "GRID SNAP", {}, "playback.gridSnap"}};
} // namespace

void registerPlayback(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("WaveformEditor", &makeWaveformEditor);
    screens.add(ScreenSpec {.id = "track.playback",
                            .title = "PLAYBACK",
                            .parent = "track.menu",
                            .body = BodyTemplate::RailContent,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = kPlaybackRail,
                            .bodyComponent = "WaveformEditor",
                            .strip = {"PLAYBACK",
                                      {"playback.pitch", "playback.start", "playback.loopStart", "playback.length",
                                       "playback.loop", "track.triggerMode"}}});
}
} // namespace gui::screens
