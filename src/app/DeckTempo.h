// The DJS-1000 pitch fader and its live tempo state.
#pragma once

#include <cstdint>
#include <functional>

namespace app
{
// The pitch fader offsets the running tempo without editing the project BPM.
class DeckTempo
{
public:
    std::function<bool(double)> post;
    void move(int raw)
    {
        raw_ = raw;
        apply(false);
    }
    void nextRange()
    {
        range_ = (range_ + 1) % 4;
        apply(false);
    }
    void toggleReset()
    {
        reset_ = ! reset_;
        apply(false);
    }
    bool reset() const noexcept { return reset_; }
    void frame(double bpm, std::uint64_t blocks, bool following, bool nudging);

private:
    // The ranges chosen for freesp16.
    static constexpr int kRanges[] = {6, 10, 16, 50};
    static constexpr int kFaderCentre = 512, kFaderDeadZone = 8, kFaderHalf = 511;
    static constexpr std::uint64_t kSettleBlocks = 32;
    static double faderOffset(int raw) noexcept;
    double offset() const noexcept;
    double target() const noexcept;
    void apply(bool force);
    int raw_ = kFaderCentre, range_ = 0;
    bool reset_ = false, followed_ = false, following_ = false, started_ = false;
    double base_ = 120, posted_ = 0;
    std::uint64_t feedBlock_ = 0, postedAt_ = 0, handBackAt_ = 0;
};
} // namespace app
