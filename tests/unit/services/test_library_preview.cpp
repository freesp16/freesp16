// Preview feed (LIB-011, UID-677; ported from v1 tests/unit/library/test_preview.cpp): a focus plays its first-second
// slice at once (fast scrolling stabs every file), a new focus cancels the one in flight, settling upgrades the stab to
// the full 30 s once, PREVIEW off is silent and switching it on plays the focused file once, preview buffers are freed
// once the engine lets go, a resident file previews from the pool.
#include "LibraryTestAudio.h"

#include "services/library/PreviewService.h"

#include <catch_amalgamated.hpp>

using namespace services::library;
namespace fs = std::filesystem;

namespace
{
fs::path writeSample(const fs::path& file, std::int64_t frames, double hz)
{
    libtest::Spec s;
    REQUIRE(libtest::writeFile(file, libtest::encode(s, {libtest::sine(frames, hz, 44100)})));
    return file;
}

// The engine's preview slot: one reference while installed.
struct PreviewSlot
{
    ~PreviewSlot() { dsp::release(installed); }
    bool play(const dsp::SampleBuffer* b)
    {
        if (! accept && b != nullptr)
            return false;
        dsp::retain(b);
        dsp::release(std::exchange(installed, b));
        ++plays;
        return true;
    }
    const dsp::SampleBuffer* installed = nullptr;
    int plays = 0;
    bool accept = true;
};

struct Fixture
{
    libtest::TempDir tmp {"preview"};
    Workers workers {2};
    SamplePool pool {workers};
    PreviewSlot engine;
    double now = 0;
    PreviewService preview {pool, workers, 44100, [this] { return now; }};
    Fixture()
    {
        preview.onPlay = [this](const dsp::SampleBuffer* b) { return engine.play(b); };
    }
    ~Fixture()
    {
        workers.drain();
        preview.stop();
    }
};
} // namespace

TEST_CASE("lib.preview: a focus stabs at once, fast scrolling still plays, settling upgrades to the full slice",
          "[library][preview]")
{
    Fixture f;
    const auto a = writeSample(f.tmp / "a.wav", 44100 * 40, 100); // 40 s: a 1 s stab, then the settled 30 s
    const auto b = writeSample(f.tmp / "b.wav", 2000, 200);       // 45 ms: the slice is the whole file
    const auto c = writeSample(f.tmp / "c.wav", 44100 * 10, 300);

    f.preview.focus(a);
    f.now = 100;
    f.preview.tick();
    f.workers.drain();
    REQUIRE(f.engine.plays == 1); // the stab starts at once, it does not wait for the focus to settle
    REQUIRE(f.engine.installed != nullptr);
    CHECK(f.engine.installed->frames == 44100); // the first second only
    CHECK(f.preview.playing() == a);

    // A decode in flight is cancelled by the next focus; the scrolled-to file still plays its own stab.
    f.preview.focus(c);
    f.now = 125;
    f.preview.tick(); // c's decode starts (never drained: b's focus cancels it)
    f.preview.focus(b);
    f.now = 150;
    f.preview.tick();
    f.workers.drain();
    REQUIRE(f.engine.plays == 2);
    CHECK(f.engine.installed->frames == 2000); // b is whole already: no settle-upgrade follows
    f.now = 500;
    f.preview.tick();
    f.workers.drain();
    CHECK(f.engine.plays == 2);

    // Settled on a long file: the full slice replaces the stab, exactly once.
    f.preview.focus(a);
    f.now = 535;
    f.preview.tick();
    f.workers.drain();
    REQUIRE(f.engine.installed->frames == 44100);
    f.now = 800; // 265 ms after the focus: settled
    f.preview.tick();
    f.workers.drain();
    REQUIRE(f.engine.installed->frames == 44100 * 30);
    f.preview.tick();
    f.workers.drain();
    CHECK(f.engine.plays == 4);
    f.preview.tick();
    CHECK(f.preview.ownedBuffers() == 1); // the replaced stab was released by the engine and freed

    f.preview.stop();
    CHECK(f.engine.installed == nullptr);
    CHECK(f.preview.playing().empty());
    f.preview.tick();
    CHECK(f.preview.ownedBuffers() == 0); // the full slice the engine let go of is freed too
}

TEST_CASE("lib.preview: a fast scroll keeps sounding — a decode in flight is not cancelled, the newest lands",
          "[library][preview]")
{
    Fixture f;
    const auto a = writeSample(f.tmp / "a.wav", 44100 * 40, 100);
    const auto b = writeSample(f.tmp / "b.wav", 44100 * 40, 200);
    const auto c = writeSample(f.tmp / "c.wav", 44100 * 40, 300);
    const auto d = writeSample(f.tmp / "d.wav", 44100 * 40, 400);

    // The storm: a detent every 30 ms, the tick 20 ms into it (the debounce) starts the slice, and it lands —
    // the next focus does not kill a decode in flight (the old behavior left the whole scroll silent).
    int at = 0;
    int plays = 0;
    for (const auto& file : {a, b, c, d, a, b})
    {
        f.preview.focus(file);
        f.now = at + 20;
        f.preview.tick();
        f.workers.drain();
        at += 30;
        if (f.engine.installed != nullptr && f.preview.playing() == file)
            ++plays;
    }
    CHECK(plays >= 5); // the scroll was audible throughout, not silent until a folder change

    // Leaving to the folder stops; coming back plays the focused file again.
    f.preview.focus({}); // a folder: stops the preview
    f.workers.drain();
    CHECK(f.engine.installed == nullptr);
    f.now = at + 100;
    f.preview.focus(c);
    f.now = at + 130; // the debounce passes
    f.preview.tick();
    f.workers.drain();
    REQUIRE(f.preview.playing() == c);
    REQUIRE(f.engine.installed != nullptr);
}

TEST_CASE("lib.preview: PREVIEW off is silent, switching it on plays at once; pooled, folders, damaged files",
          "[library][preview]")
{
    Fixture f;
    const auto a = writeSample(f.tmp / "a.wav", 1000, 100);
    f.preview.setEnabled(false);
    f.preview.focus(a);
    f.now = 1000;
    f.preview.tick();
    f.workers.drain();
    CHECK(f.engine.installed == nullptr);
    f.preview.setEnabled(true); // no debounce
    f.workers.drain();
    CHECK(f.engine.installed != nullptr);

    // A resident file previews from the pool (no decode, no own buffer).
    const auto c = writeSample(f.tmp / "c.wav", 3000, 100);
    SampleHandle pooled;
    f.pool.request({c, 44100}, [&](base::Result<SampleHandle> r, const LoadInfo&) {
        if (r)
            pooled = std::move(r.value());
    });
    f.workers.drain();
    f.now = 2000;
    f.preview.focus(c);
    f.now = 2200;
    f.preview.tick();
    CHECK(f.engine.installed == pooled.get());
    f.preview.tick();
    CHECK(f.preview.ownedBuffers() == 0);

    // Focus on a folder stops; an undecodable file reports and stays silent.
    f.preview.focus(f.tmp.dir());
    CHECK(f.engine.installed == nullptr);
    std::string error;
    f.preview.onError = [&](const base::Error& e) { error = e.message; };
    const auto bad = f.tmp / "bad.wav";
    REQUIRE(libtest::writeFile(bad, {'n', 'o', 'p', 'e', ' ', 'n', 'o', 'p', 'e', ' ', 'n', 'o', 'p', 'e'}));
    f.now = 3000;
    f.preview.focus(bad);
    f.now = 3200;
    f.preview.tick();
    f.workers.drain();
    CHECK_FALSE(error.empty());
    CHECK(f.engine.installed == nullptr);

    // A refused hand-over (the engine's queue full) leaves nothing playing; the buffer is freed on the next tick.
    f.engine.accept = false;
    f.preview.focus(a);
    f.now = 4000;
    f.preview.tick();
    f.workers.drain();
    CHECK(f.preview.playing().empty());
    f.preview.tick();
    CHECK(f.preview.ownedBuffers() == 0);
}
