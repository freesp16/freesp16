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
    bool play(const dsp::SampleBuffer* b, std::int64_t from = 0)
    {
        if (! accept && b != nullptr)
            return false;
        dsp::retain(b);
        dsp::release(std::exchange(installed, b));
        lastFrom = from;
        ++plays;
        return true;
    }
    const dsp::SampleBuffer* installed = nullptr;
    std::int64_t lastFrom = -1; // the frame the last play started at (the upgrade continues, it never restarts)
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
        preview.onPlay = [this](const dsp::SampleBuffer* b, std::int64_t from) { return engine.play(b, from); };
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

    // A decode in flight keeps running: the scrolled-to file plays its own stab, and a stale slice plays only into
    // an unclaimed slot (b's short decode lands last here, so c's stale stab is dropped over b's claim).
    f.preview.focus(c);
    f.now = 125;
    f.preview.tick(); // c's decode starts
    f.preview.focus(b);
    f.now = 150;
    f.preview.tick();
    f.workers.drain();
    REQUIRE(f.engine.plays == 2); // a's stab, then b's; c's stale stab never claimed the slot back
    CHECK(f.engine.installed->frames == 2000); // b owns the slot; b is whole: no settle-upgrade follows
    f.now = 500;
    f.preview.tick();
    f.workers.drain();
    CHECK(f.engine.plays == 2); // no settle for b: it is whole already

    // Settled on a long file: the full slice replaces the stab exactly when the stab's second is over — no restart.
    f.preview.focus(a);
    f.now = 535;
    f.preview.tick();
    f.workers.drain();
    REQUIRE(f.engine.installed->frames == 44100);
    CHECK(f.engine.lastFrom == 0); // the stab starts at the file's 0
    f.now = 800; // 265 ms after the focus: settled, the full decodes but waits for the stab's end
    f.preview.tick();
    f.workers.drain();
    CHECK(f.engine.installed->frames == 44100); // the stab keeps playing: no restart at the upgrade
    f.now = 1600; // the stab's second (from 535 + 1000) is over: the full slice meets it seamlessly
    f.preview.tick();
    f.workers.drain();
    REQUIRE(f.engine.installed->frames == 44100 * 30);
    CHECK(f.engine.lastFrom == 44100); // it continues from the stab's end: the first second is not played again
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

TEST_CASE("lib.preview: a settle that lands after the stab's second continues from it, not from the file's 0",
          "[library][preview]")
{
    // The unit's decodes are slower than the stab's second: the settled slice's completion arrives after the stab
    // played its second through — it publishes at once and continues from the stab's end (a 4–8 s loop played its
    // first second again before: the double playback).
    Fixture f;
    const auto a = writeSample(f.tmp / "a.wav", 44100 * 40, 100); // 40 s: the stab, then the settled 30 s

    f.preview.focus(a);
    f.now = 100;
    f.preview.tick();
    f.workers.drain();
    REQUIRE(f.engine.plays == 1);
    REQUIRE(f.engine.installed->frames == 44100);
    CHECK(f.engine.lastFrom == 0);

    f.now = 800; // settled: the full slice's decode starts (the stab's second runs to 100 + 1000)
    f.preview.tick();
    f.now = 1700; // the decode lands after the stab's second is over
    f.workers.drain();
    REQUIRE(f.engine.plays == 2);
    CHECK(f.engine.installed->frames == 44100 * 30);
    CHECK(f.engine.lastFrom == 44100); // from the stab's end: the first second is not played again

    f.preview.stop();
    CHECK(f.engine.installed == nullptr);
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

TEST_CASE("lib.preview: decodes slower than the detents still stab every file (the unit's stick)")
{
    Fixture f;
    const auto a = writeSample(f.tmp / "a.wav", 44100 * 40, 100);
    const auto b = writeSample(f.tmp / "b.wav", 44100 * 40, 200);
    const auto c = writeSample(f.tmp / "c.wav", 44100 * 40, 300);

    // A detent every 30 ms, the tick starting each slice; NO drain between them (a decode outlasts the scroll).
    // Each landed slice publishes its own stab — the scroll is audible throughout, not silent until its end.
    for (const auto& file : {a, b, c})
    {
        f.preview.focus(file);
        f.now += 20;
        f.preview.tick();
    }
    f.workers.drain();
    CHECK(f.engine.plays >= 2); // the scroll was audible: b's slice took the empty slot, c's own land followed
    CHECK(f.preview.playing() == c); // the focused file owns the slot in the end
    // The settle upgrade takes the slot back even from a stale stab: the full slice of the focused file at the
    // stab's end (the last stab landed at the drain above; its second ends 1000 ms later).
    f.now += 1100;
    f.preview.tick();
    f.workers.drain();
    REQUIRE(f.engine.installed->frames == 44100 * 30);
    // Leaving to the folder still stops (a cancelled decode never publishes).
    f.preview.focus({});
    f.workers.drain();
    f.now += 100;
    f.preview.tick();
    CHECK(f.engine.installed == nullptr);
}

TEST_CASE("lib.preview: the settle upgrade never restarts the sound — the full slice lands at the stab's end")
{
    Fixture f;
    const auto a = writeSample(f.tmp / "a.wav", 44100 * 40, 100); // 40 s: the stab is its first second

    // The full decode lands while the stab is still playing (a fast decode): it waits for the stab's second.
    f.preview.focus(a);
    f.now = 100;
    f.preview.tick();
    f.workers.drain(); // the stab plays from now on (stabAt = 100)
    REQUIRE(f.engine.installed != nullptr);
    CHECK(f.engine.installed->frames == 44100);
    const int playsAfterStab = f.engine.plays;
    f.now = 300; // settled: the full decode starts (once), it lands fast and WAITS
    f.preview.tick();
    f.workers.drain();
    CHECK(f.engine.plays == playsAfterStab); // nothing restarts while the stab plays
    f.preview.tick();
    f.workers.drain();
    CHECK(f.engine.plays == playsAfterStab);
    f.now = 1100; // the stab's second is over: the full slice takes over from the file's 0 — a seamless meet
    f.preview.tick();
    f.workers.drain();
    REQUIRE(f.engine.installed->frames == 44100 * 30);
    CHECK(f.engine.plays == playsAfterStab + 1); // exactly one hand-over, no restart in between
}
