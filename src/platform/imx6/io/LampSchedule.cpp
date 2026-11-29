// The TX lamp frame schedule (see LampSchedule.h). Device-independent.
#include "platform/imx6/io/LampSchedule.h"

#include <algorithm>

namespace platform::imx6::io
{
namespace
{
TxFrame dark(bool djs)
{
    TxFrame f(djs);
    f.finish();
    return f;
}
} // namespace

LampSchedule::LampSchedule(bool djs) : frames_(dark(djs)), current_(dark(djs)) {}

void LampSchedule::publish(const TxFrame& frame) noexcept
{
    if (standby())
        return;
    frames_.write() = frame;
    frames_.publish();
}

void LampSchedule::setHardMute(bool on) noexcept
{
    if (hardMute_.exchange(on, std::memory_order_acq_rel) != on)
        flags_.fetch_add(1, std::memory_order_release);
}

void LampSchedule::enterStandby() noexcept
{
    hardMute_.store(true, std::memory_order_release);
    if (! standby_.exchange(true, std::memory_order_acq_rel))
        flags_.fetch_add(1, std::memory_order_release);
}

bool LampSchedule::take(std::int64_t now, TxFrame& out, std::int64_t& waitNs, bool audioMuted) noexcept
{
    if (audioMuted != audioMuted_)
    {
        audioMuted_ = audioMuted;
        changed_ = true;
    }
    if (frames_.fresh())
    {
        const TxFrame& f = frames_.read();
        if (! (f == current_))
        {
            current_ = f;
            changed_ = true;
        }
    }
    if (const auto flags = flags_.load(std::memory_order_acquire); flags != flagsSeen_)
    {
        flagsSeen_ = flags;
        changed_ = true;
    }
    const std::int64_t since = sentOnce_ ? now - lastSentNs_ : kHeartbeatNs;
    const bool due = (changed_ && since >= kMinGapNs) || since >= kHeartbeatNs;
    if (due)
    {
        if (standby())
        {
            out = TxFrame(current_.djs1000());
            out.setStandby(true);
            out.setHardMute(true);
        }
        else
        {
            out = current_;
            out.setHardMute(hardMuted() || audioMuted_);
        }
        out.finish();
        changed_ = false;
        lastSentNs_ = now;
        sentOnce_ = true;
    }
    const std::int64_t elapsed = now - lastSentNs_;
    waitNs = changed_ ? kMinGapNs - elapsed : kHeartbeatNs - elapsed;
    waitNs = std::max<std::int64_t>(waitNs, 1'000'000);
    return due;
}
} // namespace platform::imx6::io
