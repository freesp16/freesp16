// The BROWSE preview feed (PreviewService.h).
#include "services/library/PreviewService.h"

#include "deck/os/Time.h"
#include "services/library/Decoder.h"

#include <algorithm>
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
    // Buffers the engine still holds are released by it later; only spent ones are freed here.
    for (const auto* b : owned_)
        if (b->refs.load(std::memory_order_acquire) == 0)
            dsp::freeSampleBuffer(b);
}

double PreviewService::now() const
{
    return clock_ ? clock_() : static_cast<double>(base::os::monotonicNs()) / 1.0e6;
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
    pending_ = false;
    sliced_ = false;
    playing_.clear();
    if (onPlay)
        onPlay(nullptr);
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
        sliced_ = false;
        // The focus settled: the full slice replaces the stab — or a stale stab that outlived it on the slot.
        start(focused_, false);
    }
    std::erase_if(owned_, [](const dsp::SampleBuffer* b) {
        if (b->refs.load(std::memory_order_acquire) != 0)
            return false;
        dsp::freeSampleBuffer(b);
        return true;
    });
}

void PreviewService::publish(const fs::path& file, const dsp::SampleBuffer* buffer)
{
    if (onPlay && onPlay(buffer))
        playing_ = file;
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
                sliced_ = buffer->frames >= static_cast<std::int64_t>(buffer->sampleRate * kScrollSeconds);
            // a file shorter than the slice is whole already: no settle-upgrade follows
            publish(file, buffer);
        });
}
} // namespace services::library
