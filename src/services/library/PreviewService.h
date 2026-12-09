// The BROWSE preview's feed (LIB-011, UID-677; ported from v1 services/library/PreviewService without the engine):
// a focus on a file plays at once — a kDebounceMs debounce merely merges fast scrolling into one detent. What is
// decoded first is only the first kScrollSeconds, quick enough to land inside one scroll detent, so every file stabs
// even on a fast scroll; when the focus settles for kSettleMs the full first 30 s are decoded, and it replaces the
// stab exactly when the stab has played through its second — the full slice continues from the stab's end, so the
// two meet seamlessly and the upgrade is never a restart of what was already heard (a file shorter than the slice is
// whole already, no upgrade). Or the
// pool's buffer is used when the file is resident at the engine rate. Either way the buffer goes to `onPlay`, which
// the composition root wires to the engine's preview slot (engine/voice/PreviewVoice; installing it starts one
// playback, fading the previous one out).
// A new focus cancels an in-flight decode; stop() and PREVIEW off call onPlay(nullptr). Switching PREVIEW on plays the
// focused file once, at once.
//
// References: onPlay's receiver takes its own reference (as EngineBridge::installSample does) and returns false when
// it could not take the buffer. Preview buffers that are not pooled belong to this service, which frees one once its
// count is back to 0 (tick(), never on the audio thread). Budget: the slice lands in well under one detent; a 5 s
// file decodes in ≤ 80 ms (bench_decode `decode_preview_5s`), so a settled 30 s slice costs ≤ ~0.5 s.
// Message thread only; the owner calls tick() once per frame.
#pragma once

#include "deck/base/Result.h"
#include "dsp/SampleBuffer.h"
#include "services/library/SamplePool.h"
#include "services/library/Workers.h"

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

namespace services::library
{
class PreviewService
{
public:
    static constexpr double kDebounceMs = 20; // merges a fast scroll's burst; keeps each file audible
    static constexpr double kScrollSeconds = 1; // the first decode: short enough to land within one scroll detent
    static constexpr double kSettleMs = 250;    // the focus stood still this long: decode the full slice
    static constexpr double kMaxSeconds = 30;
    static constexpr std::int64_t kLimitBytes = 256ll << 20; // a preview never takes more than this
    using Clock = std::function<double()>;                   // milliseconds, monotonic (default: base::os)

    PreviewService(SamplePool&, Workers&, double engineRate, Clock clock = {});
    ~PreviewService();
    PreviewService(const PreviewService&) = delete;
    PreviewService& operator= (const PreviewService&) = delete;

    void setEngineRate(double rate) noexcept { rate_ = rate; }
    void focus(const std::filesystem::path& file); // the browser's focus moved to this file (a folder / none: {})
    void setEnabled(bool);                         // browse.preview (default ON)
    bool enabled() const noexcept { return enabled_; }
    void stop(); // silence now (leaving BROWSE, loading the file)
    void tick(); // frame loop: debounce, frees spent buffers

    const std::filesystem::path& focused() const noexcept { return focused_; }
    const std::filesystem::path& playing() const noexcept { return playing_; } // last file handed to onPlay
    std::size_t ownedBuffers() const noexcept { return owned_.size(); }

    // nullptr = stop the preview; `from` = the frame the sound starts at (the settled slice continues where the
    // stab's second left off, never a restart of what was already heard)
    std::function<bool(const dsp::SampleBuffer*, std::int64_t from)> onPlay;
    std::function<void(const base::Error&)> onError; // a file that cannot be previewed

private:
    void start(const std::filesystem::path&, bool slice); // slice: the kScrollSeconds stab, else the full kMaxSeconds
    void publish(const std::filesystem::path&, const dsp::SampleBuffer*, std::int64_t from = 0);
    std::int64_t continuationFrom(const dsp::SampleBuffer&) const noexcept; // the frames the stab played through
    double now() const;
    void supersede() noexcept;
    void dropFull() noexcept;

    SamplePool& pool_;
    Workers& workers_;
    double rate_;
    Clock clock_;
    bool enabled_ = true;
    std::filesystem::path focused_, playing_;
    double focusAt_ = 0;
    bool pending_ = false;
    bool sliced_ = false; // the playing buffer is only the first kScrollSeconds: a settle upgrades it
    double stabAtMs_ = 0; // when the stab's playback started (the upgrade publishes at its second's end)
    const dsp::SampleBuffer* full_ = nullptr; // the decoded full slice waiting for the stab's end
    std::filesystem::path fullFile_;
    std::shared_ptr<std::atomic<bool>> inFlight_; // the decode in flight's cancel flag
    std::vector<const dsp::SampleBuffer*> owned_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};
} // namespace services::library
