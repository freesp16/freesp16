// freesp16's own effects added in one go (fx/effects/Limiter, StereoImager, TransientShaper, FreqShifter, Resonator):
// what each promises, measured on its output. LIMITER: the ceiling holds on hot material, quiet material passes at
// unity 63 samples late. STEREO IMAGER: neutral settings are transparent, WIDTH 0 is mono, SPACE keeps the mono sum,
// MONO BASS removes low side content only. TRANSIENT SHAPER: neutral is unity, ATTACK lifts onsets, SUSTAIN cuts
// tails. FREQ SHIFTER: a sine moves by SHIFT hertz in the right direction (one sideband), RING gives both, SPREAD
// moves the right side the other way, FEEDBACK 100 % stays bounded. RESONATOR: the strings ring at the chord's
// pitches (in tune with the damping on), decay in about DECAY to −60 dB, and stay bounded.
#include "deck/os/Fpu.h"
#include "fx/effects/FreqShifter.h"
#include "fx/effects/Limiter.h"
#include "fx/effects/Resonator.h"
#include "fx/effects/StereoImager.h"
#include "fx/effects/TransientShaper.h"
#include "unit/fx/FxTestUtil.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace
{
constexpr int N = core::kBlockFrames;
constexpr double kFs = 48000.0;
constexpr double kPi = 3.141592653589793;

struct Stereo
{
    std::vector<float> l, r;
    explicit Stereo(std::size_t n = 0) : l(n, 0.0f), r(n, 0.0f) {}
    std::size_t size() const { return l.size(); }
};

struct Noise // xorshift32, uniform in (−a, a)
{
    std::uint32_t s = 0x5EED1600u;
    float next(float a)
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return a * (static_cast<float>(s >> 8) * (2.0f / 16777216.0f) - 1.0f);
    }
};

template <class E> std::unique_ptr<E> make(std::initializer_list<float> v)
{
    auto e = std::make_unique<E>();
    e->prepare(kFs, N);
    int k = 0;
    for (float x : v)
        e->setParam(k++, x);
    e->reset();
    return e;
}

// Runs whole blocks (the input is padded to a block multiple).
Stereo run(fx::EffectBase& e, Stereo in)
{
    const base::os::ScopedDenormalsOff ftz;
    const std::size_t n = (in.size() + N - 1) / N * N;
    in.l.resize(n, 0.0f);
    in.r.resize(n, 0.0f);
    const auto ctx = fxtest::context(kFs);
    for (std::size_t i = 0; i < n; i += N)
        e.process(in.l.data() + i, in.r.data() + i, ctx);
    return in;
}

Stereo sine(double hz, double seconds, float amp = 0.5f)
{
    Stereo s(static_cast<std::size_t>(seconds * kFs));
    for (std::size_t i = 0; i < s.size(); ++i)
        s.l[i] = s.r[i] = amp * static_cast<float>(std::sin(2.0 * kPi * hz * static_cast<double>(i) / kFs));
    return s;
}

// The magnitude of `hz` in x[from, from + len) (Hann window, normalised so a full-scale sine reads 1).
double level(const std::vector<float>& x, double hz, std::size_t from, std::size_t len)
{
    double re = 0.0, im = 0.0, wsum = 0.0;
    for (std::size_t i = 0; i < len; ++i)
    {
        const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(len));
        const double ph = 2.0 * kPi * hz * static_cast<double>(i) / kFs;
        re += w * static_cast<double>(x[from + i]) * std::cos(ph);
        im += w * static_cast<double>(x[from + i]) * std::sin(ph);
        wsum += w;
    }
    return 2.0 * std::sqrt(re * re + im * im) / wsum;
}
double db(double a)
{
    return 20.0 * std::log10(std::max(a, 1e-12));
}
float peak(const std::vector<float>& x, std::size_t from = 0, std::size_t to = SIZE_MAX)
{
    float p = 0.0f;
    for (std::size_t i = from; i < std::min(to, x.size()); ++i)
        p = std::max(p, std::fabs(x[i]));
    return p;
}
double rms(const std::vector<float>& x, std::size_t from, std::size_t len)
{
    double s = 0.0;
    for (std::size_t i = from; i < from + len; ++i)
        s += static_cast<double>(x[i]) * static_cast<double>(x[i]);
    return std::sqrt(s / static_cast<double>(len));
}
bool finite(const Stereo& s)
{
    for (std::size_t i = 0; i < s.size(); ++i)
        if (!std::isfinite(s.l[i]) || !std::isfinite(s.r[i]))
            return false;
    return true;
}
} // namespace

// ------------------------------------------------------------------------------------------------------ LIMITER

TEST_CASE("fx.limiter: the laws", "[fx][limiter]")
{
    using fx::Limiter;
    CHECK(Limiter::gainDb(0.0f) == 0.0f);
    CHECK(Limiter::gainDb(1.0f) == 24.0f);
    CHECK(Limiter::ceilingDb(0.0f) == Catch::Approx(-12.0f));
    CHECK(Limiter::ceilingDb(1.0f) == 0.0f);
    CHECK(Limiter::releaseMs(0.0f) == Catch::Approx(1.0f));
    CHECK(Limiter::releaseMs(1.0f) == Catch::Approx(1000.0f));
}

TEST_CASE("fx.limiter: the ceiling holds on hot material, quiet material passes at unity", "[fx][limiter]")
{
    const float ceilV = 110.0f / 120.0f; // −1.0 dB
    const float ceil = std::pow(10.0f, -1.0f / 20.0f);
    for (float gainV : {0.0f, 0.5f, 1.0f})
    {
        INFO("gain v " << gainV);
        auto lim = make<fx::Limiter>({gainV, ceilV, 0.5f, 1.0f, 0.0f, 0.0f});
        // drums-ish: noise bursts with peaks up to +12 dBFS, a sine under them
        Stereo in(static_cast<std::size_t>(kFs));
        Noise n;
        for (std::size_t i = 0; i < in.size(); ++i)
        {
            const float env = std::exp(-static_cast<float>(i % 12000) / 1500.0f);
            const float s = 0.3f * static_cast<float>(std::sin(2.0 * kPi * 80.0 * static_cast<double>(i) / kFs));
            in.l[i] = 4.0f * env * n.next(1.0f) + s;
            in.r[i] = 3.0f * env * n.next(1.0f) + s;
        }
        const auto out = run(*lim, in);
        CHECK(peak(out.l) <= ceil);
        CHECK(peak(out.r) <= ceil);
        CHECK(peak(out.l) > 0.9f * ceil); // it limits, not just attenuates
        CHECK(lim->telemetry(fx::Limiter::kTelGainReduction) >= 0.0f);
    }
    // quiet: unity, kLatency late, at GAIN 0
    auto lim = make<fx::Limiter>({0.0f, 1.0f, 0.5f, 1.0f, 0.0f, 0.0f});
    const auto in = sine(440.0, 0.1, 0.25f);
    const auto out = run(*lim, in);
    for (std::size_t i = 0; i + fx::Limiter::kLatency < in.size(); ++i)
    {
        INFO(i);
        REQUIRE(out.l[i + fx::Limiter::kLatency] == Catch::Approx(in.l[i]).margin(1e-6));
    }
}

TEST_CASE("fx.limiter: the gain moves smoothly into a peak (no step at the look-ahead's edge)", "[fx][limiter]")
{
    auto lim = make<fx::Limiter>({0.0f, 108.0f / 120.0f, 0.5f, 1.0f, 0.0f, 0.0f}); // −1.2 dB
    Stereo in(static_cast<std::size_t>(0.2 * kFs));
    for (std::size_t i = 0; i < in.size(); ++i) // a 0.25 sine, then a single sample at 2.0
        in.l[i] = in.r[i] = 0.25f * static_cast<float>(std::sin(2.0 * kPi * 100.0 * static_cast<double>(i) / kFs));
    const std::size_t at = 4800 + 120; // on a crest of the sine
    in.l[at] = in.r[at] = 2.0f;
    const auto out = run(*lim, in);
    const float ceil = std::pow(10.0f, -1.2f / 20.0f);
    CHECK(out.l[at + fx::Limiter::kLatency] == Catch::Approx(ceil).epsilon(1e-3)); // the peak lands on the ceiling
    // ahead of it the gain falls over the window (min then mean: a linear ramp), not at once
    auto gainAt = [&](std::size_t i) { return out.l[i + fx::Limiter::kLatency] / in.l[i]; };
    const float g = ceil / 2.0f;
    CHECK(gainAt(at - 100) == Catch::Approx(1.0f).margin(1e-4));
    CHECK(gainAt(at - 32) == Catch::Approx(0.5f * (1.0f + g)).margin(0.03f));
    CHECK(gainAt(at - 1) == Catch::Approx(g).margin(0.02f));
}

// ------------------------------------------------------------------------------------------------ STEREO IMAGER

TEST_CASE("fx.imager: neutral is transparent, WIDTH 0 is mono", "[fx][imager]")
{
    Stereo in(static_cast<std::size_t>(0.2 * kFs));
    Noise n;
    for (std::size_t i = 0; i < in.size(); ++i)
    {
        in.l[i] = n.next(0.5f);
        in.r[i] = n.next(0.5f);
    }
    auto neutral = make<fx::StereoImager>({0.5f, 0.0f, 0.0f, 0.0f, 0.5f, 1.0f});
    const auto a = run(*neutral, in);
    for (std::size_t i = 0; i < in.size(); ++i)
    {
        REQUIRE(a.l[i] == Catch::Approx(in.l[i]).margin(1e-6));
        REQUIRE(a.r[i] == Catch::Approx(in.r[i]).margin(1e-6));
    }
    auto mono = make<fx::StereoImager>({0.0f, 0.0f, 0.0f, 0.0f, 0.5f, 1.0f});
    const auto b = run(*mono, in);
    for (std::size_t i = 0; i < in.size(); ++i)
    {
        REQUIRE(b.l[i] == b.r[i]);
        REQUIRE(b.l[i] == Catch::Approx(0.5f * (in.l[i] + in.r[i])).margin(1e-6));
    }
}

TEST_CASE("fx.imager: SPACE widens a mono source and keeps its mono sum", "[fx][imager]")
{
    Stereo in(static_cast<std::size_t>(0.3 * kFs));
    Noise n;
    for (std::size_t i = 0; i < in.size(); ++i)
        in.l[i] = in.r[i] = n.next(0.5f);
    auto e = make<fx::StereoImager>({0.5f, 1.0f, 0.0f, 0.0f, 0.5f, 1.0f});
    const auto out = run(*e, in);
    double side = 0.0;
    for (std::size_t i = 0; i < in.size(); ++i)
    {
        REQUIRE(out.l[i] + out.r[i] == Catch::Approx(2.0f * in.l[i]).margin(1e-5));
        side += static_cast<double>(std::fabs(out.l[i] - out.r[i]));
    }
    CHECK(side / static_cast<double>(in.size()) > 0.05);
}

TEST_CASE("fx.imager: MONO BASS takes the low side content out, keeps the high", "[fx][imager]")
{
    using fx::StereoImager;
    // the side alone: L = s, R = −s
    auto sideSine = [](double hz)
    {
        auto s = sine(hz, 0.5, 0.5f);
        for (float& x : s.r)
            x = -x;
        return s;
    };
    const float mono120 = 61.0f / 100.0f;
    CHECK(StereoImager::monoBassHz(mono120) == Catch::Approx(122.0f).margin(2.0f));
    auto e = make<StereoImager>({0.5f, 0.0f, mono120, 0.0f, 0.5f, 1.0f});
    const auto low = run(*e, sideSine(40.0));
    const std::size_t from = static_cast<std::size_t>(0.25 * kFs), len = static_cast<std::size_t>(0.2 * kFs);
    CHECK(db(level(low.l, 40.0, from, len) / 0.5) < -18.0);
    e->reset();
    const auto high = run(*e, sideSine(2000.0));
    CHECK(db(level(high.l, 2000.0, from, len) / 0.5) == Catch::Approx(0.0).margin(0.5));
}

// --------------------------------------------------------------------------------------------- TRANSIENT SHAPER

namespace
{
// Decaying noise hits every 0.25 s (a drum loop's worth of onsets and tails).
Stereo hits(double seconds)
{
    Stereo s(static_cast<std::size_t>(seconds * kFs));
    Noise n;
    const std::size_t period = static_cast<std::size_t>(0.25 * kFs);
    for (std::size_t i = 0; i < s.size(); ++i)
    {
        const float t = static_cast<float>(i % period) / static_cast<float>(kFs);
        const float env = std::exp(-t / 0.08f);
        s.l[i] = s.r[i] = 0.3f * env * n.next(1.0f);
    }
    return s;
}
} // namespace

TEST_CASE("fx.transient: neutral is unity; ATTACK lifts the onsets; SUSTAIN cuts the tails", "[fx][transient]")
{
    const auto in = hits(1.0);
    const std::size_t period = static_cast<std::size_t>(0.25 * kFs);
    auto neutral = make<fx::TransientShaper>({0.5f, 0.5f, 0.69f, 0.5f, 0.0f, 1.0f});
    const auto a = run(*neutral, in);
    for (std::size_t i = 0; i < in.size(); ++i)
        REQUIRE(a.l[i] == Catch::Approx(in.l[i]).margin(1e-5));

    auto punch = make<fx::TransientShaper>({1.0f, 0.5f, 0.69f, 0.5f, 0.0f, 1.0f});
    const auto b = run(*punch, in);
    auto cut = make<fx::TransientShaper>({0.5f, 0.0f, 0.69f, 0.5f, 0.0f, 1.0f});
    const auto c = run(*cut, in);
    const std::size_t onset = static_cast<std::size_t>(0.004 * kFs), tailFrom = static_cast<std::size_t>(0.06 * kFs),
                      tailLen = static_cast<std::size_t>(0.12 * kFs);
    double gainOnset = 0.0, gainTail = 0.0;
    for (int h = 1; h < 4; ++h) // the hits after the first (the followers settled)
    {
        const std::size_t at = static_cast<std::size_t>(h) * period;
        gainOnset += db(rms(b.l, at, onset) / rms(in.l, at, onset)) / 3.0;
        gainTail += db(rms(c.l, at + tailFrom, tailLen) / rms(in.l, at + tailFrom, tailLen)) / 3.0;
    }
    CHECK(gainOnset > 4.0);
    CHECK(gainTail < -6.0);
}

// ------------------------------------------------------------------------------------------------ FREQ SHIFTER

namespace
{
float shiftV(int i) // the SHIFT knob's step i (−100 … 100)
{
    return static_cast<float>(i + 100) / 200.0f;
}
} // namespace

TEST_CASE("fx.freqshift: the laws", "[fx][freqshift]")
{
    using fx::FreqShifter;
    CHECK(FreqShifter::shiftHz(shiftV(0)) == 0.0f);
    CHECK(FreqShifter::shiftHz(shiftV(50)) == Catch::Approx(250.0f));
    CHECK(FreqShifter::shiftHz(shiftV(-100)) == Catch::Approx(-2000.0f));
    CHECK(FreqShifter::delayMs(0.0f) == Catch::Approx(2.0f));
    CHECK(FreqShifter::delayMs(1.0f) == Catch::Approx(250.0f));
}

TEST_CASE("fx.freqshift: a sine moves by SHIFT hertz, one sideband, in the knob's direction", "[fx][freqshift]")
{
    const auto in = sine(1000.0, 0.5, 0.5f);
    const std::size_t from = static_cast<std::size_t>(0.2 * kFs), len = static_cast<std::size_t>(0.25 * kFs);
    for (int dir : {1, -1})
    {
        INFO("direction " << dir);
        auto e = make<fx::FreqShifter>({shiftV(50 * dir), 0.0f, 0.37f, 0.0f, 0.0f, 1.0f});
        const auto out = run(*e, in);
        const double want = level(out.l, 1000.0 + 250.0 * dir, from, len);
        const double image = level(out.l, 1000.0 - 250.0 * dir, from, len);
        const double carrier = level(out.l, 1000.0, from, len);
        CHECK(db(want / 0.5) == Catch::Approx(0.0).margin(0.5));
        CHECK(db(image / want) < -30.0);
        CHECK(db(carrier / want) < -30.0);
        CHECK(db(level(out.r, 1000.0 + 250.0 * dir, from, len) / want) == Catch::Approx(0.0).margin(0.1));
    }
    // RING 100 %: both sidebands, equal; SPREAD 100 %: the right side moves down
    auto ring = make<fx::FreqShifter>({shiftV(50), 0.0f, 0.37f, 0.0f, 1.0f, 1.0f});
    const auto r = run(*ring, in);
    CHECK(db(level(r.l, 1250.0, from, len) / level(r.l, 750.0, from, len)) == Catch::Approx(0.0).margin(0.5));
    CHECK(db(level(r.l, 1000.0, from, len) / level(r.l, 1250.0, from, len)) < -30.0);
    auto spread = make<fx::FreqShifter>({shiftV(50), 0.0f, 0.37f, 1.0f, 0.0f, 1.0f});
    const auto s = run(*spread, in);
    CHECK(db(level(s.l, 1250.0, from, len) / level(s.l, 750.0, from, len)) > 30.0);
    CHECK(db(level(s.r, 750.0, from, len) / level(s.r, 1250.0, from, len)) > 30.0);
}

TEST_CASE("fx.freqshift: FEEDBACK at the top stays bounded, a DELAY sweep glides", "[fx][freqshift]")
{
    auto e = make<fx::FreqShifter>({shiftV(20), 1.0f, 0.2f, 0.5f, 0.3f, 1.0f});
    Stereo in(static_cast<std::size_t>(3.0 * kFs));
    Noise n;
    for (std::size_t i = 0; i < in.size() / 3; ++i)
    {
        in.l[i] = n.next(0.9f);
        in.r[i] = n.next(0.9f);
    }
    // sweep DELAY while it runs (a block at a time)
    const base::os::ScopedDenormalsOff ftz;
    const auto ctx = fxtest::context(kFs);
    float worst = 0.0f;
    for (std::size_t i = 0; i < in.size(); i += N)
    {
        e->setParam(2, static_cast<float>(i % 48000) / 48000.0f);
        e->process(in.l.data() + i, in.r.data() + i, ctx);
        for (std::size_t k = i; k < i + N; ++k)
        {
            REQUIRE(std::isfinite(in.l[k]));
            worst = std::max(worst, std::max(std::fabs(in.l[k]), std::fabs(in.r[k])));
        }
    }
    CHECK(worst < 4.0f);
}

// --------------------------------------------------------------------------------------------------- RESONATOR

namespace
{
float noteV(int midi)
{
    return static_cast<float>(midi - fx::Resonator::kMinNote) / static_cast<float>(fx::Resonator::kMaxNote - fx::Resonator::kMinNote);
}
float chordV(int c)
{
    return static_cast<float>(c) / 7.0f;
}
// The strongest frequency in [lo, hi] (0.25 Hz steps).
double peakHz(const std::vector<float>& x, double lo, double hi, std::size_t from, std::size_t len)
{
    double best = lo, bestL = -1.0;
    for (double f = lo; f <= hi; f += 0.25)
        if (const double l = level(x, f, from, len); l > bestL)
        {
            bestL = l;
            best = f;
        }
    return best;
}
} // namespace

TEST_CASE("fx.resonator: the laws", "[fx][resonator]")
{
    using fx::Resonator;
    CHECK(Resonator::note(noteV(24)) == 24);
    CHECK(Resonator::note(noteV(96)) == 96);
    CHECK(Resonator::chord(chordV(7)) == 7);
    CHECK(std::string(Resonator::chordName(3)) == "MAJOR");
    CHECK(Resonator::decaySec(0.0f) == Catch::Approx(0.05f));
    CHECK(Resonator::decaySec(1.0f) == Catch::Approx(10.0f));
    CHECK(Resonator::brightHz(0.0f) == Catch::Approx(500.0f));
    CHECK(Resonator::brightHz(1.0f) == Catch::Approx(16000.0f));
}

TEST_CASE("fx.resonator: an impulse rings at the chord's pitches, in tune with the damping on", "[fx][resonator]")
{
    for (float bright : {1.0f, 0.5f, 0.2f})
    {
        INFO("bright " << bright);
        // A3 OCTAVES (220, 440, 880, 1760 Hz), long decay, no spread
        auto e = make<fx::Resonator>({noteV(57), chordV(1), 0.9f, bright, 0.0f, 1.0f});
        Stereo in(static_cast<std::size_t>(1.2 * kFs));
        in.l[0] = in.r[0] = 1.0f;
        const auto out = run(*e, in);
        const std::size_t from = static_cast<std::size_t>(0.1 * kFs), len = static_cast<std::size_t>(1.0 * kFs);
        CHECK(peakHz(out.l, 210.0, 230.0, from, len) == Catch::Approx(220.0).margin(0.5));
        CHECK(peakHz(out.r, 210.0, 230.0, from, len) == Catch::Approx(220.0).margin(0.5));
        // A5 (880 Hz, the lowest string: the others' partials are above it), where the damping's delay matters most;
        // at BRIGHT 20 % the loop loses a quarter per period there (no ring left to measure)
        if (bright < 0.4f)
            continue;
        auto hi = make<fx::Resonator>({noteV(81), chordV(1), 0.9f, bright, 0.0f, 1.0f});
        const auto y = run(*hi, in);
        const std::size_t early = static_cast<std::size_t>(0.005 * kFs), span = static_cast<std::size_t>(0.1 * kFs);
        CHECK(peakHz(y.l, 860.0, 900.0, early, span) == Catch::Approx(880.0).margin(1.0));
    }
    // MINOR on C4: the minor third (311 Hz) rings, the major third (330 Hz) does not
    auto minor = make<fx::Resonator>({noteV(60), chordV(4), 0.8f, 0.8f, 0.0f, 1.0f});
    Stereo in(static_cast<std::size_t>(1.0 * kFs));
    in.l[0] = in.r[0] = 1.0f;
    const auto out = run(*minor, in);
    const std::size_t from = static_cast<std::size_t>(0.1 * kFs), len = static_cast<std::size_t>(0.8 * kFs);
    CHECK(db(level(out.l, 311.13, from, len) / level(out.l, 329.63, from, len)) > 20.0);
}

TEST_CASE("fx.resonator: decays to about −60 dB in DECAY; noise at the longest decay stays bounded", "[fx][resonator]")
{
    // C2, UNISON, DECAY 0.71 s, full brightness
    auto e = make<fx::Resonator>({noteV(36), chordV(0), 0.5f, 1.0f, 0.0f, 1.0f});
    const double t60 = static_cast<double>(fx::Resonator::decaySec(0.5f));
    Stereo in(static_cast<std::size_t>(1.0 * kFs)); // ≥ DECAY + the window
    in.l[0] = in.r[0] = 1.0f;
    const auto out = run(*e, in);
    const std::size_t win = static_cast<std::size_t>(0.05 * kFs);
    const double drop = db(rms(out.l, static_cast<std::size_t>(t60 * kFs), win) / rms(out.l, win, win));
    CHECK(drop < -50.0);
    CHECK(drop > -75.0);

    auto drone = make<fx::Resonator>({noteV(31), chordV(1), 1.0f, 0.3f, 1.0f, 1.0f});
    Stereo noise(static_cast<std::size_t>(4.0 * kFs));
    Noise n;
    for (std::size_t i = 0; i < noise.size(); ++i)
    {
        noise.l[i] = n.next(1.0f);
        noise.r[i] = n.next(1.0f);
    }
    const auto y = run(*drone, noise);
    CHECK(finite(y));
    CHECK(peak(y.l) <= 1.0f);
    CHECK(peak(y.r) <= 1.0f);
}

TEST_CASE("fx.resonator: a NOTE change glides to the new pitch", "[fx][resonator]")
{
    auto e = make<fx::Resonator>({noteV(48), chordV(1), 0.5f, 1.0f, 0.0f, 1.0f});
    const double p0 = e->period(0, 0);
    CHECK(p0 == Catch::Approx(kFs / 130.8128).epsilon(1e-6));
    e->setParam(0, noteV(60));
    Stereo in(N);
    const auto ctx = fxtest::context(kFs);
    e->process(in.l.data(), in.r.data(), ctx);
    const double p1 = e->period(0, 0);
    CHECK(p1 < p0);
    CHECK(p1 > p0 / 2.0); // not there at once
    for (int b = 0; b < 100; ++b)
        e->process(in.l.data(), in.r.data(), ctx);
    CHECK(e->period(0, 0) == Catch::Approx(p0 / 2.0).epsilon(1e-6));
}
