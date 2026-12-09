// The BROWSE preview feed (PreviewService.h).
#include "services/library/PreviewService.h"

#include "deck/os/Time.h"
#include "services/library/Decoder.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <system_error>

namespace services::library
{
namespace fs = std::filesystem;

namespace
{
bool isFile(const fs::path& p)
{
    std::error_code ec;
    return ! p.empty() && fs::is_regular_file(p, ec);
}
} // namespace

PreviewService::PreviewService(SamplePool& pool, Workers& workers, double engineRate, Clock clock)
    : pool_(pool), workers_(workers), rate_(engineRate), clock_(std::move(clock))
{
}

PreviewService::~PreviewService()
{
    *alive_ = false;
    supersede();
    dropFull();
    // Buffers the engine still holds are released by it later; only spent ones are freed here.
    for (const auto* b : owned_)
        if (b->refs.load(std::memory_order_acquire) == 0)
            dsp::freeSampleBuffer(b);
}

double PreviewService::now() const
{
    return clock_ ? clock_() : static_cast<double>(base::os::monotonicNs()) / 1.0e6;
}

void PreviewService::dropFull() noexcept
{
    if (full_ == nullptr)
        return;
    full_ = nullptr; // owned_: freed by the sweep once its refs (none) are back to 0
}

void PreviewService::supersede() noexcept
{
    if (inFlight_)
        inFlight_->store(true);
    inFlight_.reset();
}

void PreviewService::focus(const fs::path& file)
{
    if (file == focused_ && pending_)
        return;
    focused_ = file;
    // An in-flight slice decode KEEPS RUNNING: a fast scroll moves faster than decodes finish, and cancelling
    // each one leaves the scroll silent. The flight's completion publishes only when it is still the newest
    // (the inFlight_ identity), so a stale decode never overrides a newer stab.
    if (! isFile(file))
        supersede(); // a folder / none: whatever decodes would play a file the cursor already left
    dropFull();
    sliced_ = false; // the stab of the previous focus is not this one's
    pending_ = enabled_ && isFile(file);
    focusAt_ = now();
    if (! pending_ && ! playing_.empty())
        stop(); // focus on a folder or a missing file: moving away stops the old preview
}

void PreviewService::setEnabled(bool on)
{
    if (on == enabled_)
        return;
    enabled_ = on;
    if (! on)
    {
        stop();
        return;
    }
    if (isFile(focused_))
    {
        pending_ = false;
        start(focused_, false); // LIB-011: switching on plays the focused file once, at once
    }
}

void PreviewService::stop()
{
    supersede();
    dropFull();
    pending_ = false;
    sliced_ = false;
    playing_.clear();
    if (onPlay)
        onPlay(nullptr, 0);
}

void PreviewService::tick()
{
    if (pending_ && now() - focusAt_ >= kDebounceMs)
    {
        pending_ = false;
        start(focused_, true); // the stab: the slice lands within one detent, the scroll hears every file
    }
    else if (! pending_ && sliced_ && now() - focusAt_ >= kSettleMs)
    {
        // The focus settled: decode the full slice (once); it replaces the stab exactly when the stab has played
        // its second through — the full slice begins at the file's 0, so the two meet with no restart.
        sliced_ = false;
        if (full_ == nullptr)
            start(focused_, false);
    }
    if (full_ != nullptr && now() - stabAtMs_ >= kScrollSeconds * 1000.0)
    {
        // The stab's second is over (or the clock says it should be): the full slice takes over where it left off.
        publish(fullFile_, full_, continuationFrom(*full_));
        full_ = nullptr;
    }
    std::erase_if(owned_, [this](const dsp::SampleBuffer* b) {
        if (b == full_ || b->refs.load(std::memory_order_acquire) != 0)
            return false; // the waiting full slice is spent only after it publishes (or dropFull)
        dsp::freeSampleBuffer(b);
        return true;
    });
}

void PreviewService::publish(const fs::path& file, const dsp::SampleBuffer* buffer, const std::int64_t from)
{
    if (onPlay && onPlay(buffer, from))
    {
        playing_ = file;
        stabAtMs_ = now();
    }
}

// The frames of `buffer` the stab's second covered: the settled slice continues from there, not from the file's 0
// (a restart would play the first second twice — the double playback a long file's upgrade used to be).
std::int64_t PreviewService::continuationFrom(const dsp::SampleBuffer& buffer) const noexcept
{
    return std::min(buffer.frames, static_cast<std::int64_t>(std::llround(buffer.sampleRate * kScrollSeconds)));
}

void PreviewService::start(const fs::path& file, const bool slice)
{
    if (! slice)
        sliced_ = false; // the full slice is whole by definition
    if (const dsp::SampleBuffer* resident = pool_.find(file, rate_))
    {
        sliced_ = false; // the pool holds whole files
        publish(file, resident);
        return;
    }
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    inFlight_ = cancel;
    struct Out
    {
        std::optional<base::Result<DecodedAudio>> decoded;
    };
    auto out = std::make_shared<Out>();
    std::weak_ptr<bool> alive = alive_;
    workers_.run(
        [file, rate = rate_, cancel, out, slice] {
            if (cancel->load())
                return;
            DecodeReport report;
            DecodeOptions options;
            options.maxSeconds = slice ? kScrollSeconds : kMaxSeconds;
            options.cancel = cancel.get();
            options.limitBytes = kLimitBytes;
            out->decoded.emplace(Decoder::decode(file, rate, report, options));
        },
        [this, alive, file, cancel, out, slice] {
            if (alive.expired() || ! out->decoded)
                return;
            auto& r = *out->decoded;
            if (cancel->load())
                return; // a folder / stop: whatever it decoded would play a file the cursor already left
            // A superseded SLICE still plays into an unclaimed slot: on the unit a decode is slower than the
            // detents, and dropping every stale one leaves the scroll silent until it ends. The stab is a second
            // at most, and the focused file's own land (or the settle upgrade) takes the slot back. A stale FULL
            // slice and a stale stab over a claimed slot keep their drop.
            if (inFlight_ != cancel && (! slice || (! playing_.empty() && playing_ != file)))
                return; // superseded: a full slice always, a stab only over a claimed slot
            if (inFlight_ == cancel)
                inFlight_.reset(); // only the current flight's completion retires it (a stale stab leaves it)
            if (! r)
            {
                if (onError)
                    onError(r.error());
                return;
            }
            const dsp::SampleBuffer* buffer = r.value().buffer.release();
            owned_.push_back(buffer);
            if (slice)
            {
                sliced_ = buffer->frames >= static_cast<std::int64_t>(buffer->sampleRate * kScrollSeconds);
                // a file shorter than the slice is whole already: no settle-upgrade follows
            }
            else if (playing_ == file && now() - stabAtMs_ < kScrollSeconds * 1000.0)
            {
                // This focus's stab is still playing its second: hold the full slice until that second is over —
                // the two meet seamlessly instead of the restart the upgrade used to be.
                dropFull();
                full_ = buffer;
                fullFile_ = file;
                return;
            }
            // A stab of this file was heard: the slice continues from the stab's end. A slow decode lands here after
            // the stab's second is already over — the same continuation, only later.
            publish(file, buffer, playing_ == file ? continuationFrom(*buffer) : 0);
        });
}
} // namespace services::library
