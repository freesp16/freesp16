#include "app/SurfaceHost.h"

#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "base/Log.h"
#include "gui/core/Shell.h"
#include "gui/screens/effects/FxView.h"
#include "hal/Input.h"
#include "hal/Platform.h"

#include <cmath>
#include <string_view>

namespace app
{
namespace
{
using surface::Destination;

// The capture masks (plan §12.2): which controls a screen's body takes for itself.
struct ScreenCapture
{
    std::string_view screen;
    std::uint32_t mask;
};
constexpr ScreenCapture kCaptures[] = {
    {"sampling.edit", surface::kCapturePads | surface::kCaptureRec}, // pads audition / mark, REC records
    {"sampling.live", surface::kCaptureRec},
    {"track.sequence", surface::kCaptureSteps | surface::kCaptureBars}, // its step editor and BAR selection
    {"sceneManager", surface::kSharePads},                             // the track tab follows the pads
};

constexpr double kSettingsEveryMs = 250.0;
constexpr double kLampFrameMs = 1000.0 / 60.0; // lamp frames limited to 60 Hz (the panel link's budget)
} // namespace

// The surface's view of the GUI shell.
class SurfaceHost::Port final : public surface::ShellPort
{
public:
    Port(gui::Shell& shell, const domain::Performer& perf, hal::Platform* platform)
        : shell_(shell), perf_(perf), platform_(platform)
    {
    }

    void forward(const hal::ControlEvent& e, double nowMs) override { shell_.dispatch(e, nowMs); }
    int selectedTrack() const override { return (shell_.state().selectedTrack - 1) & (base::kTracks - 1); }
    void selectTrack(int track0) override { shell_.selectTrack((track0 & (base::kTracks - 1)) + 1); }
    int shownBar() const override { return shell_.state().shownBar; }
    void showBar(int bar0) override { shell_.state().shownBar = bar0; }
    int stepEntry() const override { return shell_.state().stepEntry; }
    void trackHit(int track0, double nowMs) override
    {
        shell_.state().tracks[static_cast<std::size_t>(track0 & (base::kTracks - 1))].lastHitMs = nowMs;
    }
    bool showing(Destination d) const override
    {
        const auto id = shell_.current().id;
        if (d == Destination::SetScale)
            return id == "track.playback.setScale" || id == "track.setScaleMidi";
        return id == target(d);
    }
    void open(Destination d) override
    {
        // The breadcrumb's parent first, so BACK returns there (UI-403).
        const std::string_view parent = d == Destination::SceneManager ? std::string_view {}
                                        : d == Destination::LiveSampling || (d == Destination::SetScale && noteTrack())
                                            ? std::string_view("track.menu")
                                            : std::string_view("track.playback");
        if (! parent.empty() && shell_.current().id != parent)
            shell_.open(parent);
        shell_.open(target(d));
    }
    void back() override { shell_.back(); }
    std::uint32_t captures() const override
    {
        const auto id = shell_.current().id;
        for (const auto& c : kCaptures)
            if (c.screen == id)
                return c.mask;
        return surface::kCaptureNone;
    }
    long long knobSteps(int knob0) const override
    {
        if (knob0 < 0 || knob0 >= base::kKnobs)
            return 0;
        const auto* spec = shell_.strip().model().columns[static_cast<std::size_t>(knob0)].spec;
        if (spec == nullptr || ! (spec->coarseStep > 0) || spec->kind == gui::ColumnSpec::Kind::Enum ||
            spec->kind == gui::ColumnSpec::Kind::Bool)
            return 0;
        return std::llround(static_cast<double>(spec->maxValue - spec->minValue) / static_cast<double>(spec->coarseStep));
    }
    void safeEject() override
    {
        if (platform_ == nullptr || ! platform_->caps().safeEject)
            return;
        auto& storage = platform_->storage();
        storage.syncAll();
        int ejected = 0;
        for (const auto& v : storage.volumes())
            if (v.removable)
            {
                if (auto r = storage.eject(v.id); r)
                    ++ejected;
                else
                    APP_LOG_WARN("surface", "eject %s: %s", v.id.c_str(), r.error().message.c_str());
            }
        shell_.showToast(ejected > 0 ? "USB STOP: the media can be removed" : "USB STOP: nothing to remove");
    }

private:
    bool noteTrack() const noexcept { return perf_.track(perf_.currentScene(), selectedTrack()).noteTrack; }
    std::string_view target(Destination d) const noexcept
    {
        switch (d)
        {
        case Destination::SceneManager: return "sceneManager";
        case Destination::SetScale: return noteTrack() ? "track.setScaleMidi" : "track.playback.setScale";
        case Destination::SetSlice: return "track.playback.setSlice";
        case Destination::LiveSampling: return "sampling.live";
        }
        return {};
    }

    gui::Shell& shell_;
    const domain::Performer& perf_;
    hal::Platform* platform_;
};

SurfaceHost::SurfaceHost(gui::Shell& shell, edit::CommandBus& bus, EngineHost* engine, SettingsValues* settings,
                         hal::Platform* platform)
    : shell_(shell), engine_(engine), settings_(settings), platform_(platform),
      perf_(bus, engine != nullptr ? &engine->bridge() : nullptr), recorder_(bus), port_(std::make_unique<Port>(shell, perf_, platform)),
      router_(perf_, *port_)
{
    deckTempo_.post = [this](double bpm)
    {
        return engine_ && engine_->bridge().setParam(params::ParamId::ProjectTempo, base::Scope::project(),
                                                     static_cast<float>(bpm));
    };
    router_.log = [](const std::string& line) { APP_LOG_DEBUG("surface", "%s", line.c_str()); };
    // The ANALOG FILTER section: ACTIVE toggles afs.active, DRIVE and HP CUTOFF set their afs.* values (0–1023; LP
    // CUTOFF / RESONANCE act on the analog board only).
    router_.analogFilter = [this](const hal::ControlEvent& e)
    {
        auto& values = shell_.values();
        using Kind = hal::ControlEvent::Kind;
        if (e.control == hal::Control::AfsActive)
        {
            if (e.kind == Kind::Press && values.spec("afs.active") != nullptr)
                values.set("afs.active", 0, values.get("afs.active", 0) >= 0.5f ? 0.0f : 1.0f);
            return;
        }
        if (e.kind != Kind::Value)
            return;
        const std::string_view key = e.control == hal::Control::AfsDrive      ? "afs.drive"
                                     : e.control == hal::Control::AfsHpCutoff ? "afs.hpCutoff"
                                                                              : std::string_view {};
        if (! key.empty() && values.spec(key) != nullptr)
            values.set(key, 0, static_cast<float>(e.value));
    };
}

SurfaceHost::~SurfaceHost() = default;

void SurfaceHost::control(const hal::ControlEvent& e, double nowMs)
{
    if (! deckControl(e))
        router_.handle(e, nowMs);
    changed_ = true;
}

bool SurfaceHost::deckControl(const hal::ControlEvent& e)
{
    using C = hal::Control;
    using K = hal::ControlEvent::Kind;
    using namespace gui::screens;
    const bool press = e.kind == K::Press;
    switch (e.control)
    {
    case C::TempoFader:
        if (e.kind == K::Value)
            deckTempo_.move(e.value);
        break;
    case C::TempoRange:
        if (press)
            deckTempo_.nextRange();
        break;
    case C::TempoReset:
        if (press)
            deckTempo_.toggleReset();
        break;
    case C::Sync:
        if (press && settings_)
        {
            const int source = static_cast<int>(settings_->get("midi.syncSource", 0));
            if (source != 0)
                lastSyncSource_ = source;
            settings_->setLiveSyncSource(source == 0 ? lastSyncSource_ : 0);
        }
        break;
    case C::Master:
        if (press && settings_)
            settings_->set("midi.out.clock", 0, settings_->get("midi.out.clock", 0) < 0.5f ? 1 : 0);
        break;
    case C::LiveSampling:
        if (press && ! port_->showing(Destination::LiveSampling))
            port_->open(Destination::LiveSampling);
        break;
    case C::FxSelect:
    case C::FxOn:
    case C::FxLevel:
    {
        const auto& master = fxSlotOf(shell_.viewAs<FxSlotsView>("fx.slots"), FxSlot::Master);
        if (press && (e.control == C::FxSelect || (e.control == C::FxOn && fxIsNone(master.effect))))
        {
            shell_.command({"mixer.busPage", 1});
            shell_.open("mixer.busFx");
        }
        else if (press && e.control == C::FxOn)
            shell_.command({"fx.toggleBypass", static_cast<int>(FxSlot::Master), shell_.state().scene - 1, 0});
        else if (e.kind == K::Value && e.control == C::FxLevel && ! fxIsNone(master.effect))
        {
            const auto key = master.columns.back();
            if (key.ends_with(".mix"))
                if (const auto* spec = shell_.values().spec(key))
                {
                    const float t = std::clamp(static_cast<float>(e.value) / 1023.0f, 0.0f, 1.0f);
                    shell_.values().set(key, shell_.state().trackScope(),
                                        spec->minValue + t * (spec->maxValue - spec->minValue));
                }
        }
        break;
    }
    case C::PadModeHotSlice:
        break;
    default:
        return false;
    }
    return true;
}

void SurfaceHost::readSettings()
{
    if (settings_ == nullptr)
        return;
    const auto get = [this](std::string_view key) { return static_cast<int>(std::lround(settings_->get(key, 0))); };
    surface::SurfaceOptions o = router_.options();
    o.feel.velocityOn = get("pads.velocity") != 0;
    o.feel.curve = static_cast<domain::VelocityCurve>(std::clamp(get("pads.velocityCurve"), 0,
                                                                 static_cast<int>(domain::VelocityCurve::Fixed)));
    o.modeHoldMs = get("pads.modeSelectResponse") != 0 ? 1000.0 : 0.0; // OVER 1sec
    o.preCountBars = get("transport.preCount");
    o.stripApplyTo = std::clamp(get("ribbon.applyTo"), 0, 2);
    o.brightness = static_cast<surface::LampBrightness>(std::clamp(get("lamps.brightness"), 0, 3));
    o.mutedPadLevel = surface::mutedPadLevel(get("lamps.mutedBrightness")); // MUTE LED BRIGHTNESS
    router_.setOptions(o);
    if (engine_ != nullptr)
        engine_->triggers().setFeel(o.feel); // the fast path's pad curve
}

bool SurfaceHost::frame(double nowMs, const engine::UiFeed* feed)
{
    if (nowMs - settingsReadMs_ >= kSettingsEveryMs)
    {
        settingsReadMs_ = nowMs;
        readSettings();
    }
    if (const bool direct = engine_ != nullptr && engine_->padsDirect(); direct != router_.directPads())
        router_.setDirectPads(direct);
    if (feed != nullptr)
    {
        if (platform_ && platform_->board().id == "djs1000")
            deckTempo_.frame(static_cast<double>(feed->bpm), feed->blocks,
                             settings_ && settings_->get("midi.syncSource", 0) != 0, perf_.nudging() != 0);
        perf_.observe(feed->playing, feed->scene, feed->pattern, feed->blocks);
        perf_.observeQueued(feed->pendingScene, feed->pendingPattern);
    }
    if (engine_ != nullptr)
    {
        engine::EngineEvent ev;
        while (engine_->engine().events().pop(ev))
            if (! recorder_.onEvent(ev, perf_.currentScene(), perf_.currentPattern()) && engineEvent)
                engineEvent(ev);
    }
    recorder_.update(perf_.recArmed(), perf_.transport() != domain::TransportState::Stopped);
    router_.frame(nowMs);
    // The status row: REC armed, the pads' MUTE / SOLO badge.
    auto& st = shell_.state();
    st.recArmed = perf_.recArmed();
    st.padMuteView = router_.pads().muteHeld()                     ? gui::UiState::PadMuteView::Solo
                     : router_.pads().mode() == domain::PadMode::Mute ? gui::UiState::PadMuteView::Mute
                                                                      : gui::UiState::PadMuteView::None;
    paintLamps(nowMs, feed);
    const bool changed = changed_;
    changed_ = false;
    return changed;
}

void SurfaceHost::paintLamps(double nowMs, const engine::UiFeed* feed)
{
    auto* panel = platform_ != nullptr ? platform_->panel() : nullptr;
    if (panel == nullptr || ! panel->caps().lamps || nowMs - lampsMs_ < kLampFrameMs)
        return;
    lampsMs_ = nowMs;
    surface::LampFeed lf;
    if (feed != nullptr && feed->playing && feed->ppq >= 0.0)
    {
        // The step being heard of the current pattern (from its pass start, less the output latency): the step a
        // pad hit is recorded on.
        const long long length = std::max(1, perf_.patternLength(perf_.currentScene(), perf_.currentPattern()));
        const auto step = static_cast<long long>(std::floor((feed->heardPpq - feed->patternStartPpq) * 4.0));
        lf.playing = true;
        lf.playStep = static_cast<int>((step % length + length) % length);
        lf.beatPhase = feed->heardPpq - std::floor(feed->heardPpq);
        const double intoStep = feed->heardPpq * 4.0 - std::floor(feed->heardPpq * 4.0); // 0…1
        lf.stepSinceMs = nowMs - intoStep * 15000.0 / std::max(1.0, static_cast<double>(feed->bpm));
    }
    if (feed != nullptr)
        lf.afsOver = feed->afsOver >= engine::afs::kOverThreshold;
    lf.afsActive = shell_.values().spec("afs.active") != nullptr && shell_.values().get("afs.active", 0) >= 0.5f;
    surface::LampFrame f;
    router_.lamps(f, lf, nowMs);
    if (platform_->board().id == "djs1000")
    {
        using namespace gui::screens;
        const auto lit = [](bool on) { return on ? surface::LampMode::On : surface::LampMode::Off; };
        const auto* fx = shell_.viewAs<FxSlotsView>("fx.slots");
        const auto& master = fxSlotOf(fx, FxSlot::Master);
        f[hal::Control::FxOn].mode =
            lit(fx && fxActive(FxSlot::Master, fx->mode) && ! fxIsNone(master.effect) && ! master.bypass);
        f[hal::Control::TempoReset].mode = lit(deckTempo_.reset());
        f[hal::Control::LiveSampling].mode = lit(port_->showing(Destination::LiveSampling));
        f[hal::Control::Sync].mode = lit(settings_ && settings_->get("midi.syncSource", 0) != 0);
        f[hal::Control::Master].mode = lit(settings_ && settings_->get("midi.out.clock", 0) >= 0.5f);
    }
    surface::apply(f, nowMs, router_.options().brightness, *panel);
}
} // namespace app
