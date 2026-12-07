#pragma once

#include "core/Limits.h"

#include <algorithm>

namespace core
{
// Shared by the step keys and the on-screen SEQUENCE editor. Bars are zero-based.
class BarSelection
{
public:
    static constexpr auto kFollowSetting = "sequence.follow";
    static constexpr int kStepsPerBar = kPads;

    int shown() const noexcept { return shown_; }
    bool pinned() const noexcept { return pinned_; }
    bool followEnabled() const noexcept { return enabled_; }

    void enableFollow(bool enabled) noexcept
    {
        if (enabled_ != enabled)
            pinned_ = false;
        enabled_ = enabled;
    }

    void select(int bar) noexcept
    {
        if (enabled_ && pinned_ && bar == shown_)
        {
            pinned_ = false;
            if (playingBar_ >= 0)
                shown_ = playingBar_;
            return;
        }
        shown_ = bar;
        pinned_ = enabled_;
    }

    void limit(int lastBar) noexcept
    {
        shown_ = std::min(shown_, lastBar);
        playingBar_ = std::min(playingBar_, lastBar);
    }

    void observe(int playingBar, int lastBar, bool stepHeld) noexcept
    {
        playingBar_ = std::min(playingBar, lastBar);
        if (! enabled_ || stepHeld)
            return;
        limit(lastBar);
        if (! pinned_ && playingBar_ >= 0)
            shown_ = playingBar_;
    }

private:
    int shown_ = 0;
    int playingBar_ = -1;
    bool enabled_ = false;
    bool pinned_ = false;
};
} // namespace core
