// Transient Shaper — see TransientShaper.h.
#include "fx/effects/TransientShaper.h"

#include "dsp/kernels/delay_kernels.h"
#include "dsp/kernels/vec_math.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"

#include <cmath>

namespace fx
{
namespace
{
constexpr int kN = core::kBlockFrames;
static_assert(kN % 4 == 0);
using F = base::simd::F32x4;
using dsp::delay::rintIdx;

float coefOf(double ms, double fs) noexcept // one-pole smoothing coefficient: 63 % after `ms`
{
    return static_cast<float>(1.0 - std::exp(-1000.0 / (ms * fs)));
}
} // namespace

// ---------------------------------------------------------------------------------------------------- laws

int TransientShaper::amountPct(float v) noexcept
{
    return rintIdx(-100, 101, v);
}
float TransientShaper::timeMs(float v) noexcept
{
    return static_cast<float>(std::pow(50.0, static_cast<double>(rintIdx(0, 101, v)) / 100.0));
}
float TransientShaper::outputDb(float v) noexcept
{
    return 0.5f * static_cast<float>(rintIdx(-24, 25, v));
}
int TransientShaper::percent(float v) noexcept
{
    return rintIdx(0, 101, v);
}

// ---------------------------------------------------------------------------------------------------- set-up

void TransientShaper::prepare(double sampleRate, int)
{
    fs_ = sampleRate;
    reset();
}

void TransientShaper::clearState() noexcept
{
    for (float& e : env_)
        e = kFloor;
    lastGainDb_ = 0.0f;
}

void TransientShaper::reset() noexcept
{
    for (auto& v : lastV_)
        v = -1.0f;
    targets(true);
    clearState();
}

void TransientShaper::setParam(int index, float value01) noexcept
{
    if (index >= 0 && index < core::kKnobs)
        v_[index] = value01;
}

void TransientShaper::setOption(int which, int value) noexcept
{
    if (which == kClearState && value != 0)
        clearState();
}

float TransientShaper::telemetry(int which) const noexcept
{
    return which == kTelGain ? lastGainDb_ / 24.0f : 0.0f;
}

void TransientShaper::targets(bool snap) noexcept
{
    if (v_[0] != lastV_[0])
    {
        lastV_[0] = v_[0];
        attack_ = static_cast<float>(amountPct(v_[0])) / 100.0f * kAttackScale;
    }
    if (v_[1] != lastV_[1])
    {
        lastV_[1] = v_[1];
        sustain_ = static_cast<float>(amountPct(v_[1])) / 100.0f * kSustainScale;
    }
    if (v_[2] != lastV_[2])
    {
        lastV_[2] = v_[2];
        const double t = static_cast<double>(timeMs(v_[2]));
        const float fast = coefOf(static_cast<double>(kFastMs), fs_);
        const float rel = coefOf(static_cast<double>(kReleaseTimes) * t, fs_);
        atk_[0] = fast; // A
        rel_[0] = rel;
        atk_[1] = coefOf(t, fs_); // B
        rel_[1] = rel;
        atk_[2] = fast; // C
        rel_[2] = coefOf(static_cast<double>(kSustainTimes) * t, fs_);
        atk_[3] = fast; // (lane 3 follows A: unused)
        rel_[3] = rel;
    }
    if (v_[3] != lastV_[3])
    {
        lastV_[3] = v_[3];
        outTgt_ = static_cast<float>(std::pow(10.0, static_cast<double>(outputDb(v_[3])) / 20.0));
    }
    if (v_[4] != lastV_[4])
    {
        lastV_[4] = v_[4];
        clip_ = static_cast<float>(percent(v_[4])) / 100.0f;
    }
    if (snap)
        out_ = outTgt_;
}

// ---------------------------------------------------------------------------------------------------- audio

void TransientShaper::process(float* left, float* right, const ProcessContext&) noexcept
{
    namespace s = base::simd;
    namespace vm = dsp::vmath;
    targets(false);

    // the four followers, one vector per sample; their logs kept for the gain law
    const F atk = F::load(atk_), rel = F::load(rel_);
    F e = F::load(env_);
    for (int i = 0; i < kN; ++i)
    {
        const float a = std::fabs(left[i]), b = std::fabs(right[i]);
        const F x = F::splat(a > b ? a : b);
        const F k = s::select(s::greaterThan(x, e), atk, rel);
        e = s::max(e + (x - e) * k, F::splat(kFloor));
        vm::log2(e).store(logs_[i]);
    }
    e.store(env_);

    // the gain, four samples per vector: log2 g = attack·(A − B) + sustain·(C − A), clamped, then × OUTPUT and CLIP
    const float inv = 1.0f / static_cast<float>(kN);
    const float o0 = out_, dOut = (outTgt_ - out_) * inv;
    out_ = outTgt_;
    const F att = F::splat(attack_), sus = F::splat(sustain_), lo = F::splat(kMinLog2), hi = F::splat(kMaxLog2);
    const F step = F::set(0.0f, 1.0f, 2.0f, 3.0f), clip = F::splat(clip_);
    F g2 = F::zero();
    for (int i = 0; i < kN; i += 4)
    {
        F la = F::load(logs_[i]), lb = F::load(logs_[i + 1]), lc = F::load(logs_[i + 2]), ld = F::load(logs_[i + 3]);
        s::transpose4(la, lb, lc, ld); // la = A of the four samples, lb = B, lc = C
        g2 = s::clamp(att * (la - lb) + sus * (lc - la), lo, hi);
        const F g = vm::exp2(g2) * (F::splat(o0 + static_cast<float>(i) * dOut) + step * dOut);
        F l = F::load(left + i) * g, r = F::load(right + i) * g;
        if (clip_ > 0.0f)
        {
            l = l + clip * (vm::softClip(l) - l);
            r = r + clip * (vm::softClip(r) - r);
        }
        l.store(left + i);
        r.store(right + i);
    }
    lastGainDb_ = g2.lane(3) * 6.0205999f;
}
} // namespace fx

// Registration: every slot kind; the input never faded, no wet high-pass, MIX = the shell's crossfade (parallel
// shaping at less than 100 %).
const fx::EffectDescriptor fx::effects::kTransientShaperEffect{
    .id = "transient",
    .name = "TRANSIENT SHAPER",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.transient.attack", "fx.transient.sustain", "fx.transient.time", "fx.transient.output",
               "fx.transient.clip", "fx.transient.mix"},
    .options = {},
    .visual = "none",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::CrossfadeK5),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::TransientShaper>,
    .featureFlag = {}};
