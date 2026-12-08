// Multi-threaded SP-16 full-load soak & concurrency stress test.
//
// Simultaneously exercises the real-time audio engine, parallel ForkJoin DSP worker, EngineBridge control/object-swap
// churn, MIDI/pad flood, and 60 Hz UI telemetry polling across both desktop (AllTypes) and SP-16 lean (OnDemand FX +
// fxSleep) configurations:
//   - All 16 tracks active: 8 Sample voices + 4 Master Tempo stretched voices + 2 Thru tracks + 2 MIDI tracks
//   - Insert FX1/FX2 type swaps & knob modulation, Send FX, Master FX, XY FX sweeps, XFader, Master Limiter
//   - Concurrent EngineBridge param/FX/switch/ChainPlan/SampleBuffer swaps + RetireQueue collect()
//   - Concurrent MPSC live pad notes, MIDI clock/note/CC in & out, PRO DJ LINK BeatGrid publish
//   - Concurrent 60 Hz UiFeed (SeqLock), EventQueue drain, and CaptureRing input tap reads
//   - Strict invariants: zero RT allocations (APP_RT_CHECKS), zero NaN/Inf/blowups, zero TSan races, bounded RSS
//
// Usage:
//   tests_stress_soak [--seconds <N>] [--mode both|alltypes|ondemand]
#include "core/Limits.h"
#include "deck/base/rt/RealtimeContract.h"
#include "deck/os/Time.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxSlotState.h"
#include "engine/fx/XyFx.h"
#include "engine/mix/Xfader.h"
#include "engine/parallel/ForkJoin.h"
#include "engine/seq/ChainPlan.h"
#include "model/InputCodes.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace
{
using engine::AudioIO;
using engine::Engine;
using engine::bridge::ControlId;
using engine::bridge::EngineBridge;
using engine::bridge::FxMsg;
using engine::bridge::FxOp;
using engine::bridge::InstallKind;
using engine::bridge::SwitchMsg;
using engine::bridge::SwitchOp;
using params::ParamId;

constexpr int kMaxPeriod = 256;
constexpr int kSampleTracks = 8;
constexpr int kStretchTracks = 4;
constexpr int kThruTracks = 2;

core::Scope trackScope(int scene, int track) noexcept
{
    return core::Scope::ofTrack(core::SceneIndex {scene}, core::TrackIndex {track});
}

// Reads current resident memory in KiB from /proc/self/status (0 when unavailable).
std::uint64_t currentRssKib()
{
    std::ifstream in("/proc/self/status");
    std::string line;
    while (std::getline(in, line))
    {
        if (line.rfind("VmRSS:", 0) == 0)
        {
            const char* p = line.c_str() + 6;
            while (*p == ' ' || *p == '\t')
                ++p;
            return static_cast<std::uint64_t>(std::strtoull(p, nullptr, 10));
        }
    }
    return 0;
}

dsp::SampleBuffer* makeHarmonicBuffer(int variant)
{
    constexpr std::int64_t kFrames = 44100;
    auto* b = dsp::allocateSampleBuffer(kFrames, 2, core::kEngineRate);
    if (b == nullptr)
        return nullptr;
    b->contentId = static_cast<std::uint64_t>(0x50160000ULL + static_cast<std::uint64_t>(variant));
    const float baseFreq = 110.0f * (1.0f + 0.17f * static_cast<float>(variant));
    float* l = dsp::writableChannel(b, 0);
    float* r = dsp::writableChannel(b, 1);
    constexpr float kTwoPi = 6.2831853071795864769f;
    for (std::int64_t i = 0; i < kFrames; ++i)
    {
        const float ph = static_cast<float>(i) / static_cast<float>(core::kEngineRate);
        const float a = kTwoPi * baseFreq * ph;
        l[i] = 0.22f * std::sin(a) + 0.08f * std::sin(3.0f * a);
        r[i] = 0.22f * std::cos(a) + 0.06f * std::sin(2.0f * a);
    }
    return b;
}

struct PhaseStats
{
    std::uint64_t blocks = 0;
    std::uint64_t periods = 0;
    std::uint64_t nonFinite = 0;
    std::uint64_t overPeak = 0;
    std::uint64_t padNotes = 0;
    std::uint64_t midiInSent = 0;
    std::uint64_t midiOutRecv = 0;
    std::uint64_t uiPolls = 0;
    std::uint64_t eventsDrained = 0;
    std::uint64_t tapReads = 0;
    std::uint64_t collected = 0;
    std::uint64_t forks = 0;
    std::uint64_t sleeps = 0;
    std::uint64_t applied = 0;
    float maxPeak = 0.0f;
    std::uint64_t rssStartKib = 0;
    std::uint64_t rssEndKib = 0;
};

bool runPhase(const char* modeName, ::fx::Instances fxInstances, bool fxSleep, double durationSec)
{
    std::vector<dsp::SampleBuffer*> samplePool;
    samplePool.reserve(4);
    for (int i = 0; i < 4; ++i)
    {
        auto* buf = makeHarmonicBuffer(i);
        if (buf == nullptr)
        {
            std::fprintf(stderr, "FAIL [%s]: allocateSampleBuffer failed\n", modeName);
            for (auto* s : samplePool)
                dsp::freeSampleBuffer(s);
            return false;
        }
        samplePool.push_back(buf);
    }

    PhaseStats stats {};
    bool ok = true;

    {
        auto engine = std::make_unique<Engine>();
        engine::EngineConfig cfg;
        cfg.sampleRate = core::kEngineRate;
        cfg.fxInstances = fxInstances;
        cfg.fxSleep = fxSleep;
        engine->prepare(cfg);

        // Enable MIDI output port 0 and input tap so concurrent MIDI out & CaptureRing paths stay active.
        engine->midi().hub().setOutputMask(1u);
        engine->acquireInputTap();

        EngineBridge bridge(*engine);
        engine::parallel::ForkJoin fj;
        std::thread helper([&] {
            base::rt::ScopedRealtimeThread rt;
            fj.workerLoop();
        });
        while (! fj.hasWorker())
            std::this_thread::yield();
        engine->setForkJoin(&fj);

        const int insertTypes = engine->fx().slot(0).typeCount();
        const int sendTypes = engine->fx().slot(engine::fxbank::kSendSlot).typeCount();
        const int masterTypes = engine->fx().slot(engine::fxbank::kMasterSlot).typeCount();

        // Configure all 16 tracks across two scenes so scene switches stay live and musically dense.
        for (int s = 0; s < 2; ++s)
        {
            for (int t = 0; t < core::kTracks; ++t)
            {
                const auto sc = trackScope(s, t);
                if (t < kSampleTracks + kStretchTracks)
                {
                    bridge.setParam(ParamId::TrackType, sc, static_cast<float>(model::TrackType::Sample));
                    bridge.installSample(s, t, samplePool[static_cast<std::size_t>((t + s) % 4)]);
                    bridge.setParam(ParamId::PlaybackLoop, sc, 1.0f);
                    bridge.setParam(ParamId::PlaybackPitch, sc, static_cast<float>((t % 5) - 2));
                    const int stretchMode = t >= kSampleTracks ? 2 : 1; // 1 = RESAMPLE, 2 = MASTER TEMPO
                    bridge.setParam(ParamId::PlaybackStretch, sc, static_cast<float>(stretchMode));
                    engine->stretchBank().setSampleTempo(s, t, 120.0f);
                }
                else if (t < kSampleTracks + kStretchTracks + kThruTracks)
                {
                    bridge.setParam(ParamId::TrackType, sc, static_cast<float>(model::TrackType::Thru));
                    bridge.setParam(ParamId::TrackInput, sc, static_cast<float>(model::input::kCodeLine));
                }
                else
                {
                    bridge.setParam(ParamId::TrackType, sc, static_cast<float>(model::TrackType::Midi));
                }
                bridge.setParam(ParamId::TrackVolume, sc, 72.0f);
                bridge.setParam(ParamId::TrackPan, sc, static_cast<float>((t % 2 == 0) ? -24 : 24));
                bridge.setParam(ParamId::SendAmount, sc, 36.0f);
                bridge.setParam(ParamId::LfoDepth, sc, 24.0f);

                if (insertTypes > 0)
                {
                    const auto slot1 = static_cast<std::uint8_t>(engine::fxbank::insertSlot(t, 0));
                    const auto slot2 = static_cast<std::uint8_t>(engine::fxbank::insertSlot(t, 1));
                    const auto type1 = static_cast<std::int8_t>(t % insertTypes);
                    const auto type2 = static_cast<std::int8_t>((t + 3) % insertTypes);
                    bridge.post(FxMsg {FxOp::Type, static_cast<std::uint8_t>(s), slot1, type1, 0, 0.0f});
                    if (t % 2 == 0)
                        bridge.post(FxMsg {FxOp::Type, static_cast<std::uint8_t>(s), slot2, type2, 0, 0.0f});
                }
            }
            if (sendTypes > 0)
            {
                bridge.post(FxMsg {FxOp::Type, static_cast<std::uint8_t>(s),
                                   static_cast<std::uint8_t>(engine::fxbank::kSendSlot),
                                   static_cast<std::int8_t>(s % sendTypes), 0, 0.0f});
            }
            if (masterTypes > 0)
            {
                bridge.post(FxMsg {FxOp::Type, static_cast<std::uint8_t>(s),
                                   static_cast<std::uint8_t>(engine::fxbank::kMasterSlot),
                                   static_cast<std::int8_t>(s % masterTypes), 0, 0.0f});
            }
        }

        bridge.setParam(ParamId::ProjectTempo, core::Scope::project(), 126.0f);
        bridge.control(ControlId::MasterLimiter, 0.0f, true);
        bridge.control(ControlId::MidiUnitOutPorts, 1.0f);
        bridge.control(ControlId::Xfade, 1.0f, false, static_cast<int>(engine::mix::XfField::Enable));
        bridge.control(ControlId::Xfade, 1.0f, false, static_cast<int>(engine::mix::XfField::Engage));
        bridge.control(ControlId::Xfade, 30.0f, false, static_cast<int>(engine::mix::XfField::HpA));
        bridge.control(ControlId::Xfade, 40.0f, false, static_cast<int>(engine::mix::XfField::HpB));
        bridge.control(ControlId::Xy, 0.0f, false, static_cast<int>(engine::fxbank::XyField::Effect));
        bridge.control(ControlId::Xy, 1.0f, false, static_cast<int>(engine::fxbank::XyField::Touch));
        bridge.transport(engine::TransportCmd::Play);

        // Post initial live notes so all sample/stretch voices start right away.
        for (int t = 0; t < kSampleTracks + kStretchTracks; ++t)
        {
            engine::notes::LiveNote n;
            n.pad = static_cast<std::int8_t>(t);
            n.track = static_cast<std::uint8_t>(t);
            n.velocity = 110;
            bridge.postNote(n);
        }

        std::atomic<bool> warmDone {false};
        std::atomic<bool> stop {false};
        std::atomic<std::uint64_t> audioBlocks {0};
        std::atomic<std::uint64_t> audioPeriods {0};
        std::atomic<std::uint64_t> badSamples {0};
        std::atomic<std::uint64_t> peakFaults {0};
        std::atomic<float> peakSeen {0.0f};

        // Thread 1: Real-time audio thread (single consumer of EngineBridge::msgs_, single producer of EventQueue).
        // Wrapped in ScopedRealtimeThread -> APP_RT_CHECKS enforced on every single process() call.
        std::thread audioThread([&] {
            std::vector<float> inL(kMaxPeriod, 0.0f);
            std::vector<float> inR(kMaxPeriod, 0.0f);
            std::vector<std::vector<float>> outBufs(Engine::kOutputs, std::vector<float>(kMaxPeriod, 0.0f));
            std::array<const float*, 2> inPtr {inL.data(), inR.data()};
            std::array<float*, Engine::kOutputs> outPtr {};
            for (int c = 0; c < Engine::kOutputs; ++c)
                outPtr[static_cast<std::size_t>(c)] = outBufs[static_cast<std::size_t>(c)].data();

            // Warm-up: drain initial setup, prime all voices, allow initial OnDemand FX instances to arrive.
            for (int b = 0; b < 96; ++b)
            {
                AudioIO io;
                io.in = inPtr.data();
                io.numIn = 2;
                io.out = outPtr.data();
                io.numOut = Engine::kOutputs;
                io.frames = engine::kBlockFrames;
                io.timeNs = base::os::monotonicNs();
                {
                    base::rt::ScopedRealtimeThread rt;
                    engine->process(io);
                }
            }
            warmDone.store(true, std::memory_order_release);

            std::uint64_t sampleIndex = 0;
            std::uint64_t periodIdx = 0;
            float localPeak = 0.0f;
            std::uint64_t localNonFinite = 0;
            std::uint64_t localOverPeak = 0;

            while (! stop.load(std::memory_order_acquire))
            {
                // Alternate 64-frame (SP-16 native) and 256-frame periods to exercise the period adapter too.
                const int period = ((periodIdx & 7u) == 0u) ? 256 : engine::kBlockFrames;
                for (int i = 0; i < period; ++i)
                {
                    const float t = static_cast<float>((sampleIndex + static_cast<std::uint64_t>(i)) & 4095u) * 0.015f;
                    inL[static_cast<std::size_t>(i)] = 0.15f * std::sin(t);
                    inR[static_cast<std::size_t>(i)] = 0.15f * std::cos(t);
                }

                AudioIO io;
                io.in = inPtr.data();
                io.numIn = 2;
                io.out = outPtr.data();
                io.numOut = Engine::kOutputs;
                io.frames = period;
                io.timeNs = base::os::monotonicNs();
                io.outputLatencyFrames = 128;

                {
                    base::rt::ScopedRealtimeThread rt;
                    engine->process(io);
                }

                for (int c = 0; c < Engine::kOutputs; ++c)
                {
                    const auto& buf = outBufs[static_cast<std::size_t>(c)];
                    for (int i = 0; i < period; ++i)
                    {
                        const float v = buf[static_cast<std::size_t>(i)];
                        if (! std::isfinite(v))
                        {
                            ++localNonFinite;
                        }
                        else
                        {
                            const float av = std::fabs(v);
                            if (av > localPeak)
                                localPeak = av;
                            if (av > 64.0f)
                                ++localOverPeak;
                        }
                    }
                }

                sampleIndex += static_cast<std::uint64_t>(period);
                ++periodIdx;
            }

            audioBlocks.store(engine->blocks(), std::memory_order_release);
            audioPeriods.store(periodIdx, std::memory_order_release);
            badSamples.store(localNonFinite, std::memory_order_release);
            peakFaults.store(localOverPeak, std::memory_order_release);
            peakSeen.store(localPeak, std::memory_order_release);
        });

        // Wait for audio thread warm-up while servicing OnDemand FX on the message thread.
        while (! warmDone.load(std::memory_order_acquire))
        {
            stats.collected += bridge.collect();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        stats.rssStartKib = currentRssKib();

        // Thread 4: Pad/MIDI flood producer + 60 Hz UI telemetry & CaptureRing consumer.
        std::atomic<std::uint64_t> padCount {0};
        std::atomic<std::uint64_t> midiInCount {0};
        std::atomic<std::uint64_t> midiOutCount {0};
        std::atomic<std::uint64_t> uiPollCount {0};
        std::atomic<std::uint64_t> eventCount {0};
        std::atomic<std::uint64_t> tapReadCount {0};
        std::thread ioUiThread([&] {
            std::uint64_t tick = 0;
            std::uint64_t localPads = 0;
            std::uint64_t localMidiIn = 0;
            std::uint64_t localMidiOut = 0;
            std::uint64_t localUi = 0;
            std::uint64_t localEvents = 0;
            std::uint64_t localTaps = 0;
            std::array<float, 64> tapL {};
            std::array<float, 64> tapR {};

            while (! stop.load(std::memory_order_acquire))
            {
                const std::int64_t nowNs = base::os::monotonicNs();

                // Flood MPSC live notes across sample & stretched tracks.
                engine::notes::LiveNote n;
                const int trk = static_cast<int>(tick % static_cast<std::uint64_t>(kSampleTracks + kStretchTracks));
                n.pad = static_cast<std::int8_t>(trk);
                n.track = static_cast<std::uint8_t>(trk);
                n.velocity = (tick & 1u) != 0u ? static_cast<std::uint8_t>(0)
                                               : static_cast<std::uint8_t>(64 + (tick % 63u));
                n.timeNs = nowNs;
                if (bridge.postNote(n))
                    ++localPads;

                // Push MIDI clock + CC + Note into MidiHub input port 0.
                engine::midi_rt::MidiInEvent clk {};
                clk.timeNs = nowNs;
                clk.port = 0;
                clk.size = 1;
                clk.bytes = {0xF8, 0, 0};
                if (engine->midi().hub().pushIn(0, clk))
                    ++localMidiIn;

                engine::midi_rt::MidiInEvent cc {};
                cc.timeNs = nowNs;
                cc.port = 0;
                cc.size = 3;
                cc.bytes = {static_cast<std::uint8_t>(0xB0u | (tick & 0x0Fu)), 7,
                            static_cast<std::uint8_t>(40u + (tick % 80u))};
                if (engine->midi().hub().pushIn(0, cc))
                    ++localMidiIn;

                // Publish PRO DJ LINK BeatGrid occasionally.
                if ((tick % 16u) == 0u)
                {
                    engine::midi_rt::BeatGrid g {};
                    g.valid = true;
                    g.beatNs = nowNs;
                    g.beatInBar = static_cast<int>((tick / 16u) % 4u) + 1;
                    g.bpm = 126.0;
                    engine->midi().hub().publishGrid(g);
                }

                // Drain MIDI output queue & read TimeAnchor SeqLock.
                engine::midi_rt::MidiOutEvent outEv {};
                while (engine->midi().hub().popOut(0, outEv))
                    ++localMidiOut;
                const auto anchor = engine->midi().hub().anchor();
                (void) anchor;

                // 60 Hz-style UI telemetry read (UiFeed SeqLock + EventQueue + CaptureRing).
                const auto feed = engine->uiFeed();
                (void) feed.blocks;
                ++localUi;

                engine::EngineEvent ev {};
                while (engine->events().pop(ev))
                    ++localEvents;

                const std::int64_t head = engine->inputTap().head();
                if (head >= 64)
                {
                    if (engine->inputTap().read(head - 64, 64, tapL.data(), tapR.data()))
                        ++localTaps;
                }

                ++tick;
                std::this_thread::sleep_for(std::chrono::milliseconds(4));
            }

            padCount.store(localPads, std::memory_order_release);
            midiInCount.store(localMidiIn, std::memory_order_release);
            midiOutCount.store(localMidiOut, std::memory_order_release);
            uiPollCount.store(localUi, std::memory_order_release);
            eventCount.store(localEvents, std::memory_order_release);
            tapReadCount.store(localTaps, std::memory_order_release);
        });

        // Main thread acts as the single-producer message/control thread (EngineBridge::post + collect).
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(static_cast<int>(std::max(100.0, durationSec * 1000.0)));
        std::uint64_t iter = 0;
        while (std::chrono::steady_clock::now() < deadline)
        {
            const int track = static_cast<int>(iter % static_cast<std::uint64_t>(core::kTracks));
            const int scene = static_cast<int>((iter / 128u) & 1u);
            const auto sc = trackScope(scene, track);

            const float phase01 = static_cast<float>(iter % 100u) * 0.01f;
            bridge.setParam(ParamId::TrackVolume, sc, 60.0f + 40.0f * phase01);
            bridge.setParam(ParamId::TrackPan, sc, -40.0f + 80.0f * phase01);
            bridge.setParam(ParamId::PlaybackPitch, sc, -3.0f + 6.0f * phase01);
            bridge.control(ControlId::Xfade, phase01, false, static_cast<int>(engine::mix::XfField::Pos));
            bridge.control(ControlId::Xy, phase01, false, static_cast<int>(engine::fxbank::XyField::X));
            bridge.control(ControlId::Xy, 1.0f - phase01, false, static_cast<int>(engine::fxbank::XyField::Y));

            if (insertTypes > 0 && (iter % 16u == 0u))
            {
                const auto slot = static_cast<std::uint8_t>(engine::fxbank::insertSlot(track, 0));
                const auto nextType = static_cast<std::int8_t>((iter / 16u) % static_cast<std::uint64_t>(insertTypes));
                bridge.post(FxMsg {FxOp::Type, static_cast<std::uint8_t>(scene), slot, nextType, 0, 0.0f});
                bridge.post(FxMsg {FxOp::Knob, static_cast<std::uint8_t>(scene), slot, nextType, 0, phase01});
            }

            // Live SampleBuffer swap (refcounted, audio thread never frees).
            if (iter % 24u == 0u && track < kSampleTracks + kStretchTracks)
            {
                const auto poolIdx = static_cast<std::size_t>((iter / 24u) % samplePool.size());
                bridge.installSample(scene, track, samplePool[poolIdx]);
            }

            // Heap object swap exercising RetireQueue >= 2-block grace.
            if (iter % 32u == 0u)
            {
                auto plan = std::make_unique<engine::seq::ChainPlan>();
                plan->length = 2;
                bridge.install(InstallKind::Chain, 0, 0, std::move(plan));
            }

            // Periodic scene switch request.
            if (iter % 64u == 0u)
            {
                SwitchMsg sw {};
                sw.op = SwitchOp::Request;
                sw.scene = static_cast<std::uint8_t>(scene);
                sw.pattern = static_cast<std::uint8_t>((iter / 64u) % 4u);
                bridge.post(sw);
            }

            stats.collected += bridge.collect();
            ++iter;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }

        stop.store(true, std::memory_order_release);
        ioUiThread.join();
        audioThread.join();

        stats.rssEndKib = currentRssKib();
        stats.blocks = audioBlocks.load(std::memory_order_acquire);
        stats.periods = audioPeriods.load(std::memory_order_acquire);
        stats.nonFinite = badSamples.load(std::memory_order_acquire);
        stats.overPeak = peakFaults.load(std::memory_order_acquire);
        stats.maxPeak = peakSeen.load(std::memory_order_acquire);
        stats.padNotes = padCount.load(std::memory_order_acquire);
        stats.midiInSent = midiInCount.load(std::memory_order_acquire);
        stats.midiOutRecv = midiOutCount.load(std::memory_order_acquire);
        stats.uiPolls = uiPollCount.load(std::memory_order_acquire);
        stats.eventsDrained = eventCount.load(std::memory_order_acquire);
        stats.tapReads = tapReadCount.load(std::memory_order_acquire);
        stats.forks = fj.forks();
        stats.sleeps = fj.sleeps();
        stats.applied = bridge.applied();

        // Clean shutdown order: detach ForkJoin, stop/join helper, release tap, destroy bridge before engine.
        engine->setForkJoin(nullptr);
        fj.stop();
        helper.join();
        engine->releaseInputTap();
        stats.collected += bridge.collect();
    }

    // Verify all sample references returned cleanly to zero before freeing pool buffers.
    for (std::size_t i = 0; i < samplePool.size(); ++i)
    {
        const std::uint32_t refs = samplePool[i]->refs.load(std::memory_order_acquire);
        if (refs != 0u)
        {
            std::fprintf(stderr, "FAIL [%s]: samplePool[%zu] leaked refs=%u\n", modeName, i, refs);
            ok = false;
        }
        dsp::freeSampleBuffer(samplePool[i]);
    }

    if (stats.blocks < 100u)
    {
        std::fprintf(stderr, "FAIL [%s]: too few blocks rendered (%llu)\n", modeName,
                     static_cast<unsigned long long>(stats.blocks));
        ok = false;
    }
    if (stats.forks == 0u)
    {
        std::fprintf(stderr, "FAIL [%s]: ForkJoin worker recorded 0 forks\n", modeName);
        ok = false;
    }
    if (stats.nonFinite != 0u)
    {
        std::fprintf(stderr, "FAIL [%s]: %llu non-finite (NaN/Inf) output samples detected\n", modeName,
                     static_cast<unsigned long long>(stats.nonFinite));
        ok = false;
    }
    if (stats.overPeak != 0u)
    {
        std::fprintf(stderr, "FAIL [%s]: %llu output samples exceeded 64.0 peak bound (max=%.3f)\n", modeName,
                     static_cast<unsigned long long>(stats.overPeak), static_cast<double>(stats.maxPeak));
        ok = false;
    }

    // Check bounded RSS growth after warm-up (generous limit for sanitizer shadow/quarantine overhead).
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    constexpr std::uint64_t kMaxRssGrowthKib = 131072u; // 128 MiB under ASan/TSan quarantine
#else
    constexpr std::uint64_t kMaxRssGrowthKib = 32768u;  // 32 MiB native
#endif
    const std::uint64_t rssDelta = stats.rssEndKib > stats.rssStartKib ? (stats.rssEndKib - stats.rssStartKib) : 0u;
    if (stats.rssStartKib > 0u && rssDelta > kMaxRssGrowthKib)
    {
        std::fprintf(stderr, "FAIL [%s]: RSS grew by %llu KiB (%llu -> %llu KiB, limit %llu KiB)\n", modeName,
                     static_cast<unsigned long long>(rssDelta), static_cast<unsigned long long>(stats.rssStartKib),
                     static_cast<unsigned long long>(stats.rssEndKib),
                     static_cast<unsigned long long>(kMaxRssGrowthKib));
        ok = false;
    }

    std::printf(
        "STRESS_SOAK mode=%s blocks=%llu periods=%llu forks=%llu sleeps=%llu applied=%llu collected=%llu "
        "pads=%llu midi_in=%llu midi_out=%llu ui=%llu events=%llu tap=%llu peak=%.4f rss_kib=%llu->%llu %s\n",
        modeName, static_cast<unsigned long long>(stats.blocks), static_cast<unsigned long long>(stats.periods),
        static_cast<unsigned long long>(stats.forks), static_cast<unsigned long long>(stats.sleeps),
        static_cast<unsigned long long>(stats.applied), static_cast<unsigned long long>(stats.collected),
        static_cast<unsigned long long>(stats.padNotes), static_cast<unsigned long long>(stats.midiInSent),
        static_cast<unsigned long long>(stats.midiOutRecv), static_cast<unsigned long long>(stats.uiPolls),
        static_cast<unsigned long long>(stats.eventsDrained), static_cast<unsigned long long>(stats.tapReads),
        static_cast<double>(stats.maxPeak), static_cast<unsigned long long>(stats.rssStartKib),
        static_cast<unsigned long long>(stats.rssEndKib), ok ? "PASS" : "FAIL");
    return ok;
}
} // namespace

int main(int argc, char** argv)
{
    double seconds = 1.0;
    std::string_view mode = "both";

    for (int i = 1; i < argc; ++i)
    {
        const std::string_view arg = argv[i];
        if (arg == "--seconds" && i + 1 < argc)
        {
            seconds = std::strtod(argv[++i], nullptr);
            if (! (seconds > 0.0))
                seconds = 1.0;
        }
        else if (arg == "--mode" && i + 1 < argc)
        {
            mode = argv[++i];
        }
        else if (arg == "-h" || arg == "--help")
        {
            std::printf("usage: %s [--seconds <N>] [--mode both|alltypes|ondemand]\n", argv[0]);
            return 0;
        }
        else
        {
            std::fprintf(stderr, "unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    bool ok = true;
    if (mode == "alltypes" || mode == "both")
        ok = runPhase("alltypes", ::fx::Instances::AllTypes, false, seconds) && ok;
    if (mode == "ondemand" || mode == "both")
        ok = runPhase("ondemand", ::fx::Instances::OnDemand, true, seconds) && ok;
    if (mode != "alltypes" && mode != "ondemand" && mode != "both")
    {
        std::fprintf(stderr, "invalid --mode '%.*s' (expected both|alltypes|ondemand)\n",
                     static_cast<int>(mode.size()), mode.data());
        return 2;
    }
    return ok ? 0 : 1;
}
