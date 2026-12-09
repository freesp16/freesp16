#include "app/Bootstrap.h"

#include "app/ControllerHost.h"
#include "app/DevConsole.h"
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/AudioHost.h"
#include "app/GuiHost.h"
#include "app/MidiHost.h"
#include "app/PluginHost.h"
#include "app/PowerHost.h"
#include "app/SampleHost.h"
#include "app/SampleVolumes.h"
#include "app/Settings.h"
#include "app/StripLive.h"
#include "app/ThermalWatch.h"
#include "app/UtilitySync.h"
#include "app/units/Unit.h"
#include "deck/base/Log.h"
#include "deck/base/simd/F32x4.h"
#include "deck/boards/sp16/Controls.h"
#include "deck/bootmenu/StandbyHandoff.h"
#include "deck/os/Cpu.h"
#include "deck/os/Os.h"
#include "deck/os/Process.h"
#include "deck/os/Signals.h"
#include "deck/os/Thread.h"
#include "deck/os/Time.h"
#include "deck/runtime/Loop.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <utility>

namespace app
{
using deck::bootmenu::StandbyHandoff;
using deck::runtime::Loop;
using deck::runtime::LoopOptions;

namespace
{
// test_tone=<Hz>: a sine on MAIN L/R at −18 dBFS instead of the engine (a quick output check).
class ToneClient final : public deck::audioio::Client
{
public:
    explicit ToneClient(double hz) noexcept : hz_(hz) {}
    void prepare(double rate, int) override
    {
        const double r = rate > 0.0 ? rate : 44100.0;
        step_ = 2.0 * 3.14159265358979 * hz_ / r;
        fadeStep_ = static_cast<float>(1.0 / (0.02 * r)); // a 20 ms fade-in
        phase_ = 0.0;
        gain_ = 0.0f;
    }
    void process(const deck::audioio::Block& b) noexcept override
    {
        for (int l = 0; l < b.numOut; ++l)
            if (float* o = b.out[l])
                std::fill(o, o + b.frames, 0.0f);
        for (int i = 0; i < b.frames; ++i)
        {
            gain_ = std::min(gain_ + fadeStep_, 1.0f);
            const float v = kLevel * gain_ * static_cast<float>(std::sin(phase_ + step_ * i));
            for (int l = 0; l < std::min(b.numOut, 2); ++l)
                if (float* o = b.out[l])
                    o[i] = v;
        }
        phase_ = std::fmod(phase_ + step_ * b.frames, 2.0 * 3.14159265358979);
    }

private:
    static constexpr float kLevel = 0.125f; // −18 dBFS on MAIN, as deck's hal::TestTone
    double hz_, step_ = 0.0, phase_ = 0.0;
    float fadeStep_ = 0.0f, gain_ = 0.0f;
};

base::LogLevel levelFrom(const std::string& name)
{
    if (name == "debug")
        return base::LogLevel::Debug;
    if (name == "warn")
        return base::LogLevel::Warn;
    if (name == "error")
        return base::LogLevel::Error;
    return base::LogLevel::Info;
}

void listAudio(hal::Platform& platform)
{
    for (const auto& d : platform.audio().list())
    {
        std::printf("%-32s %s\n", d.id.c_str(), d.name.c_str());
        for (const auto& l : d.layouts)
            std::printf("    %8.0f Hz  in %2d  out %2d\n", l.rate, l.inputChannels, l.outputChannels);
    }
}

std::string describeMidi(hal::Platform& platform)
{
    std::string out;
    for (const auto& p : platform.midi().list())
        out += p.id + "  " + p.name + (p.input ? "  in" : "") + (p.output ? "  out" : "") + "\n";
    return out.empty() ? std::string("no MIDI ports\n") : out;
}

const char* defaultAudioDevice(const hal::Platform& platform)
{
    return platform.id() == "headless" ? "null" : "default";
}

// The glyph atlases: the "resources" setting, else resources/ next to the program or up to three levels above it (an
// installed tree, a build tree), else the working directory's.
std::string atlasDirectory(const hal::PlatformSettings& settings)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    if (const auto r = get(settings, "resources"); ! r.empty())
        return (fs::path(r) / "atlas").string();
    if (const auto exe = base::os::executablePath(); ! exe.empty())
    {
        auto dir = fs::path(exe).parent_path();
        for (int up = 0; up < 5 && ! dir.empty(); ++up, dir = dir.parent_path())
        {
            for (const char* sub : {"resources/atlas", "share/freesp16/resources/atlas"})
                if (fs::is_directory(dir / sub, ec))
                    return (dir / sub).string();
            if (dir == dir.parent_path())
                break;
        }
    }
    return "resources/atlas";
}
} // namespace

int run(hal::PlatformSettings settings)
{
    if (settings.contains("help"))
    {
        std::fputs(usage(), stdout);
        return 0;
    }
    // FREESP16_<KEY> variables (the boot menu's prefix for the app's id when it started us), under the command line.
    mergeAppEnvironment("freesp16", settings);
    if (const auto config = get(settings, "config"); ! config.empty())
        if (auto r = mergeConfigFile(config, settings); ! r)
        {
            std::fprintf(stderr, "freesp16: %s: %s\n", r.error().message.c_str(), config.c_str());
            return 2;
        }

    // Before any thread exists: termination signals become a pollable handle for the UI loop.
    base::os::TerminationRequests termination;
    auto& log = base::Log::instance();
    log.setLevel(levelFrom(get(settings, "log_level", "info")));
    static const char* crashContext = "start-up";
    base::os::installCrashReporter(2, &crashContext);

    auto created = hal::createPlatform({"freesp16", "freesp16"}, settings);
    if (! created)
    {
        DECK_LOG_ERROR("app", "%s (%s)", created.error().message.c_str(), created.error().detail.c_str());
        return 1;
    }
    auto& platform = *created.value();
    const auto paths = platform.storage().paths();
    if (! paths.logs.empty() && settings.contains("log_file"))
        log.openFile(get(settings, "log_file") == "1" ? paths.logs + "/freesp16.log" : get(settings, "log_file"));

    DECK_LOG_INFO("app", "freesp16 %s on %s: %s", APP_VERSION, base::os::osName(), platform.describe().c_str());
    DECK_LOG_INFO("app", "cpu: %s, %d cores, simd %s", base::os::cpuModel().c_str(), base::os::coreCount(),
                 base::simd::backendName());

    if (settings.contains("list_audio"))
    {
        listAudio(platform);
        return 0;
    }
    if (settings.contains("list_midi"))
    {
        std::fputs(describeMidi(platform).c_str(), stdout);
        return 0;
    }

    // System tuning, then every thread is spawned with the fitted map.
    auto& map = platform.threadMap();
    map = platform.tuning().threadMap();
    const auto tuning = platform.tuning().apply(map);
    for (std::string_view text = tuning.text; ! text.empty();)
    {
        const auto nl = text.find('\n');
        const auto line = text.substr(0, nl);
        DECK_LOG_INFO("tuning", "%.*s", static_cast<int>(line.size()), line.data());
        text = nl == std::string_view::npos ? std::string_view{} : text.substr(nl + 1);
    }
    DECK_LOG_DEBUG("tuning", "thread map: %s", map.describe().c_str());

    // The UTILITY settings (machine preferences; the project-stored ones through the bus), shared by the GUI and the
    // subsystems that follow them (read before the audio opens: AFS RETURN asks for inputs).
    const auto settingsFile = paths.data.empty() || get(settings, "document", "1") == "0"
                                  ? std::filesystem::path{}
                                  : std::filesystem::path(paths.data) / "System" / "settings.txt"; // document=0: none
    SettingsValues utility(settingsFile);

    // Audio.
    hal::AudioRequest request;
    request.id = get(settings, "audio_device", defaultAudioDevice(platform));
    request.rate = getNumber(settings, "audio_rate", 44100.0);
    request.periodFrames = static_cast<int>(getNumber(settings, "audio_period", 256));
    request.periods = static_cast<int>(getNumber(settings, "audio_periods", 3));
    // The unit (app/units: the SP-16 or the DJS-1000) the platform runs on.
    const Unit& unit = unitOf(platform.board());
    DECK_LOG_INFO("app", "unit: %.*s", static_cast<int>(unit.name().size()), unit.name().data());
    // Inputs: on a unit all of its codecs' (LINE IN, the SP-16's filter return); on a desktop (a microphone) only when
    // asked for.
    const bool boardInputs = unit.boardInputs(platform.board());
    // On a computer the analog filter's return (UTILITY AFS RETURN with AFS SEND, both set) needs them too.
    const bool loopInputs = utility.get("audio.in.afsReturn", 0) > 0.5f && utility.get("audio.out.afsSend", 0) > 0.5f;
    request.inputChannels = static_cast<int>(getNumber(settings, "audio_inputs", boardInputs || loopInputs ? -1 : 0));
    request.outputChannels = static_cast<int>(getNumber(settings, "audio_outputs", -1));
    // The audio client: the engine, or a sine on MAIN for a quick output check (test_tone=<Hz>).
    const double toneHz = getNumber(settings, "test_tone", 0.0);
    ToneClient tone(toneHz);
    // The audio devices (app/AudioHost on deck::audioio): the master the request names, the external interface.
    auto audioHost = std::make_unique<AudioHost>(platform.audio(), utility);
    hal::AudioDevice* audio = nullptr; // the master device while it runs
    // The samples (declared before the engine: the pool outlives the engine's references). $Bundle follows the
    // document, which exists only further down.
    std::unique_ptr<Document> document;
    SampleHost samples(map, std::filesystem::path(paths.data), // $Lib = the data root (Samples/, Recordings/, …)
                       [&document] { return document ? document->bundle() : std::filesystem::path{}; });
    // The CLAP libraries (app/PluginHost) outlive the engine: its queues may still hold plug-ins to release.
    plugin::clap::DsoRegistry clapLibraries;
    // A master off 44.1 kHz (a 48 kHz-only card, a JACK server at 48/96 kHz) gets the fixed-ratio converter in front of
    // the engine (plan §8.6), which runs at 44.1 kHz as everywhere. Without a device the engine still runs the model
    // (the GUI's state), only not the sound.
    bool audioOpen = true;
    if (auto opened = audioHost->open(request); ! opened)
    {
        audioOpen = false;
        DECK_LOG_ERROR("audio", "%s: %s (%s) — running without sound", request.id.c_str(),
                      opened.error().message.c_str(), opened.error().detail.c_str());
    }
    // The units (the SP-16 platform) hold only the effects in use and let silent effects sleep.
    EngineHost::Options engineOptions;
    engineOptions.lean = platform.id() == "sp16";
    auto engine = std::make_unique<EngineHost>(engineOptions);
    // The engine's fork-join helper renders part of the tracks on the core the map gives it (the unit's core 3).
    // dsp_threads=0|1; by default 1 where the map pins the dsp role to a core of its own.
    if (getNumber(settings, "dsp_threads", map[base::threads::Role::Dsp].cores != 0 ? 1.0 : 0.0) >= 1.0 &&
        engine->startHelper(map))
        DECK_LOG_INFO("audio", "dsp helper: on");
    samples.attach(*engine);
    // BROWSE's INTERNAL and USB sample folders (the unit's stock disk, sticks), before the resumed project loads its
    // samples; the frame below follows plugged / pulled volumes.
    samples.setVolumes(sampleLocations(platform.storage().volumes(), paths.data), nullptr);
    double volumesAtMs = 0;

    if (auto* panel = platform.panel())
        if (auto r = engine->attachPanel(*panel); ! r) // the pads' fast path to the engine (plan §7.3)
            DECK_LOG_WARN("input", "panel: %s", r.error().message.c_str());

    // The document: the last project (resume), autosave, the save at shutdown. Every applied change reaches the engine
    // (EngineSync), the opened project first. Without a document (document=0): a new project in a bare command bus.
    std::unique_ptr<edit::CommandBus> scratchBus;
    const auto engineHook = [&](edit::CommandBus& bus)
    {
        bus.setApplyHook([sync = &engine->sync()](const edit::ChangeSet& c, const model::Project& p)
                         { sync->apply(c, p); });
    };
    if (get(settings, "document", "1") != "0" && ! paths.data.empty())
    {
        Document::Config dc;
        dc.dataDir = paths.data;
        dc.resume = get(settings, "resume", "1") != "0";
        dc.autosave = get(settings, "autosave", "1") != "0";
        dc.autosaveIdleMs = getNumber(settings, "autosave_interval", 60.0) * 1000.0;
        dc.threads = &map;
        document = std::make_unique<Document>(std::move(dc));
        engineHook(document->bus());
        const auto nowMs = static_cast<double>(base::os::monotonicNs()) / 1e6;
        for (const auto& line : document->start(nowMs))
            DECK_LOG_INFO("doc", "%s", line.c_str());
    }
    else
        scratchBus = std::make_unique<edit::CommandBus>();
    auto& bus = document ? document->bus() : *scratchBus;
    if (! document)
        engineHook(bus);
    if (engine->sync().stats().scenes == 0) // start() opened nothing through the bus: install the project as it is
        engine->sync().installProject(bus.project());

    if (audioOpen)
    {
        deck::audioio::Client& client = toneHz > 0 ? static_cast<deck::audioio::Client&>(tone) : *engine;
        if (auto started = audioHost->start(client))
        {
            audio = audioHost->masterDevice();
            const auto& format = audio->format();
            DECK_LOG_INFO("audio", "%s: %.0f Hz, %d frames x %d, in %d out %d", audio->info().name.c_str(), format.rate,
                         format.periodFrames, format.periods, format.inputChannels, format.outputChannels);
            // The frames from a rendered frame to the speaker: the playhead and a pad hit's recorded step use it.
            engine->setOutputLatency(static_cast<int>(audio->stats().outputLatencyFrames));
            // The capture's own staleness for a live take's grid alignment (the deck codec keeps up to two device
            // periods of capture history before the read): the ring cut lands on the marker, not ~11 ms before it.
            if (const std::int64_t inLat = audio->stats().inputLatencyFrames; inLat > 0)
                engine->bridge().control(engine::bridge::ControlId::SamplingLatency, static_cast<float>(inLat));
        }
        else
            DECK_LOG_ERROR("audio", "%s: %s (%s)", request.id.c_str(), started.error().message.c_str(),
                          started.error().detail.c_str());
    }

    crashContext = "running";
    LoopOptions loopOptions;
    loopOptions.runSeconds = getNumber(settings, "run_seconds", 0.0);
    loopOptions.backend = get(settings, "render") == "gles2" ? hal::RenderBackend::Gles2 : hal::RenderBackend::Soft;
    Loop loop(platform, loopOptions, &termination);

    utility.attachProject(&bus);
    UtilitySync utilitySync(engine->bridge(), utility, &bus); // the strip's USER sets, metronome volume, …
    // The external audio interface follows the project's inputs (only with a master).
    AudioHost* extAudio = audio != nullptr ? audioHost.get() : nullptr;
    audioHost->setProject(&bus);
    // MIDI ports and PRO DJ LINK (midi=0: none).
    std::unique_ptr<MidiHost> midi;
    if (get(settings, "midi", "1") != "0")
        midi = std::make_unique<MidiHost>(platform.midi(), *engine, map, utility, &bus);
    // The MIDI controllers (ports whose ROLE is CONTROLLER drive the logical controls).
    ControllerHost controllers(midi.get(), utility);
    // KEYBOARD MAP: the user's key bindings live in the preferences.
    auto* keys = platform.keyBindings();
    if (keys != nullptr)
        keys->restore(utility.text("keyboard.map"));
    std::uint64_t keysSaved = keys != nullptr ? keys->revision() : 0;

    // PLUGIN tracks' CLAP plug-ins (plugins=0: none). The scan runs when the first PLUGIN track needs it.
    std::unique_ptr<PluginHost> plugins;
    if (get(settings, "plugins", "1") != "0")
    {
        PluginHost::Options o;
        o.scan.probeExe = base::os::executablePath(); // Main.cpp answers the probe flag
        o.scan.workDir = paths.temp;                  // the probes' result files: the platform's temp, not /tmp
        // <shared>/Plugins first (named after no app: on the unit the stick's root under the boot menu, else
        // /root/data; the desktop's data folder), then the CLAP paths. User presets: <shared>/Presets/Plugins (the
        // same standard, created when the first one is saved).
        if (const auto& root = paths.shared.empty() ? paths.data : paths.shared; ! root.empty())
        {
            const auto folder = std::filesystem::path(root) / "Plugins";
            std::error_code ec;
            std::filesystem::create_directories(folder, ec);
            o.installFolder = folder.string();
            o.searchPaths.insert(o.searchPaths.begin(), o.installFolder);
            o.presetsFolder = (std::filesystem::path(root) / "Presets" / "Plugins").string();
        }
        if (! settingsFile.empty())
            o.scan.cacheFile = (settingsFile.parent_path() / "plugin-scan.cache").string();
        if (document) // the states the session writes, beside the document's autosave and resume state
            o.sessionFolder = (document->systemDir() / "plugin-session").string();
        plugins = std::make_unique<PluginHost>(
            clapLibraries, engine->bridge(), engine->engine().sampleRate(), bus,
            [&document] { return document ? document->bundle() : std::filesystem::path{}; }, std::move(o));
        if (document) // a user SAVE writes the live plug-in states first, then the bundle gets the ones it names
            plugins->attach(*document);
    }

    // The GUI (gui=0: none, the loop's plain frame).
    StripLive strip; // the strip's live contact, for TOUCH STRIP SETTING
    // The standby (the POWER key, AUTO STANDBY): saved and checked, then the boot menu switches the unit off.
    StandbyHandoff standby(base::os::environment(StandbyHandoff::kVariable).value_or(""));
    // SCREEN SAVER / AUTO STANDBY / LCD BRIGHTNESS (declared before the GUI, which calls it).
    PowerHost power(&platform, &utility, static_cast<double>(base::os::monotonicNs()) / 1e6);
    power.setStandbyHook([&standby] { standby.request(); });
    power.setSources({
        [&midi] { return midi && midi->wanted().pdjl; },
        [&platform, &extAudio]
        {
            for (const auto& v : platform.storage().volumes())
                if (v.removable)
                    return true;
            if (extAudio)
                for (const auto& c : extAudio->choices())
                    if (c.connected)
                        return true;
            return false;
        },
        {}, // USB MASS STORAGE MODE: not on these platforms yet
    });
    std::unique_ptr<GuiHost> gui;
    if (get(settings, "gui", "1") != "0")
    {
        AppContext context;
        context.samples = &samples;
        context.document = document.get();
        context.platform = &platform;
        context.settings = &utility;
        context.midi = midi.get();
        context.audio = extAudio;
        context.controllers = &controllers;
        context.keys = keys;
        context.strip = &strip;
        context.power = &power;
        context.plugins = plugins.get();
        // The effects' user presets beside the plug-ins' (domain/FxPresets; created when the first one is saved).
        if (const auto& root = paths.shared.empty() ? paths.data : paths.shared; ! root.empty())
            context.fxPresetsFolder = (std::filesystem::path(root) / "Presets" / "FX").string();
        context.analogLoop = audio ? audio->analogLoop() : nullptr;
        gui = std::make_unique<GuiHost>(bus, engine.get(), atlasDirectory(settings), settingsFile, context);
        const auto now = [] { return static_cast<double>(base::os::monotonicNs()) / 1e6; };
        if (extAudio)
            extAudio->setNotice([&gui](const std::string& text) { gui->shell().showToast(text); });
        loop.setTouchHook([&gui, now](const hal::TouchEvent& t) { gui->touch(t, now()); });
        loop.setDrawHook([&gui, now](hal::RenderSurface& s) { return gui->frame(s, now()); });
        gui->shell().setDspLoadSource(
            [&audio]
            {
                gui::Shell::DspLoad d;
                if (audio)
                {
                    d.load = audio->takeLoad();
                    d.xruns = audio->stats().xruns;
                }
                return d;
            });
    }

    // Every control event from the loop (panel, keyboard map, the board's strip). The unit's POWER key (a platform with
    // a standby) asks for the standby, which the frame hook runs. Elsewhere Control::Power goes to the GUI like any key
    // (nothing binds it).
    const bool powerKey = platform.caps().standby;
    bool standbyByKey = false; // the request came from the POWER key (not AUTO STANDBY)
    loop.setControlHook(
        [&gui, &strip, &standby, &standbyByKey, powerKey, &samples](const hal::ControlEvent& e)
        {
            if (powerKey && e.control == sp16::Control::Power && e.kind == hal::ControlEvent::Kind::Press)
            {
                DECK_LOG_INFO("app", "POWER key: saving, then standby");
                standbyByKey = true;
                standby.request();
                return;
            }
            // The browser's preview is not the transport: PLAY and STOP end it (it kept sounding over the
            // pattern — the "double playback" at the play press).
            if ((e.control == sp16::Control::Play || e.control == sp16::Control::Stop) &&
                e.kind == hal::ControlEvent::Kind::Press)
                samples.preview().stop();
            strip.observe(e);
            if (gui)
                gui->control(e, static_cast<double>(base::os::monotonicNs()) / 1e6);
        });
    if (auto* s = platform.strip())
        if (auto r = s->start(); ! r)
            DECK_LOG_WARN("input", "touch strip: %s", r.error().message.c_str());

    DevConsole console;
    console.add("quit", "quit the program",
                [&](std::string_view)
                {
                    loop.quit();
                    return std::string("bye\n");
                });
    console.add("audio", "the audio device and its counters",
                [&](std::string_view)
                {
                    if (! audio)
                        return std::string("no audio device\n");
                    const auto s = audio->stats();
                    char text[256];
                    std::snprintf(text, sizeof text, "%s: %.0f Hz, %d x %d, periods %llu, xruns %llu, load %.1f %%%s\n",
                                  audio->info().id.c_str(), audio->format().rate, audio->format().periodFrames,
                                  audio->format().periods, static_cast<unsigned long long>(s.periods),
                                  static_cast<unsigned long long>(s.xruns), static_cast<double>(s.load) * 100.0,
                                  audio->lost() ? " (lost)" : "");
                    return std::string(text);
                });
    console.add("devices", "list the audio devices",
                [&](std::string_view)
                {
                    std::string out;
                    for (const auto& d : platform.audio().list())
                        out += d.id + "  " + d.name + "\n";
                    return out;
                });
    console.add("midi", "the MIDI ports",
                [&](std::string_view)
                {
                    auto report = midi ? midi->describe() : describeMidi(platform);
                    const auto feed = engine->feed();
                    char sync[80];
                    std::snprintf(sync, sizeof sync, "External sync: %.2f bpm, %s\n", static_cast<double>(feed.syncBpm),
                                  feed.syncLost ? "lost" : "available");
                    return report + sync;
                });
    console.add("doc", "the open project",
                [&](std::string_view) { return document ? document->describe() : std::string("no document\n"); });
    console.add("save", "save the project",
                [&](std::string_view)
                {
                    if (! document)
                        return std::string("no document\n");
                    const auto r = document->save();
                    return r ? "saved " + document->bundle().string() + "\n" : r.error().message + "\n";
                });
    console.add("engine", "the engine's sync counters",
                [&](std::string_view)
                {
                    const auto st = engine->sync().stats();
                    const auto f = engine->feed();
                    char text[256];
                    std::snprintf(
                        text, sizeof text,
                        "blocks %llu, %s, %.2f bpm, scene %d pattern %d; sent params %llu scenes %llu patterns %llu "
                        "failed %llu\n",
                        static_cast<unsigned long long>(f.blocks), f.playing ? "playing" : "stopped",
                        static_cast<double>(f.bpm), f.scene + 1, f.pattern + 1,
                        static_cast<unsigned long long>(st.params), static_cast<unsigned long long>(st.scenes),
                        static_cast<unsigned long long>(st.patterns), static_cast<unsigned long long>(st.failed));
                    return std::string(text);
                });
    console.add("play", "start the transport",
                [&](std::string_view)
                {
                    return engine->bridge().transport(engine::TransportCmd::Play) ? std::string("ok\n")
                                                                                  : std::string("engine queue full\n");
                });
    console.add("link-phase", "the transport position and the received Pro DJ Link grid",
                [&](std::string_view)
                {
                    const auto feed = engine->feed();
                    const auto grid = engine->engine().midi().hub().grid();
                    if (! grid.valid || feed.renderHeardNs == 0)
                        return std::string("Link phase unavailable\n");
                    char line[160];
                    std::snprintf(line, sizeof line, "Link phase: %d %.6f %.6f\n", feed.playing ? 1 : 0, feed.ppq,
                                  grid.beatInBar - 1 +
                                      static_cast<double>(feed.renderHeardNs - grid.beatNs) * grid.bpm / 6.0e10);
                    return std::string(line);
                });
    console.add("shot", "shot <file.ppm>: write the last GUI frame",
                [&](std::string_view file)
                {
                    if (! gui)
                        return std::string("no GUI\n");
                    return gui->writeScreenshot(std::string(file)) ? std::string("ok\n") : std::string("failed\n");
                });
    console.add("threads", "the thread map in use", [&](std::string_view) { return map.describe() + "\n"; });
    console.add("log", "log <debug|info|warn|error>: set the log level",
                [&](std::string_view level)
                {
                    log.setLevel(levelFrom(std::string(level)));
                    return std::string("ok\n");
                });
    const bool consoleOn = get(settings, "console") == "1";
    if (consoleOn)
        if (auto r = console.start(map); ! r)
            DECK_LOG_WARN("console", "%s", r.error().message.c_str());
    // Everything a standby writes, each write checked: the plug-in states into the project, the unsaved changes and
    // the resume state (Document::prepareStandby), the preferences.
    const auto saveForStandby = [&]() -> base::Result<void>
    {
        if (document)
            document->waitForSave(); // a SAVE in flight first (its result, then the standby's own writes)
        if (plugins)
            plugins->save(true);
        if (document)
            if (auto r = document->prepareStandby(); ! r)
                return r;
        if (! utility.save())
            return base::Result<void>::failure("Could not write the preferences", settingsFile.string());
        return {};
    };
    // A standby the POWER key asked for, refused because a write failed (a stick the kernel made read-only after a
    // FAT error, a full or failing stick): the screen asks whether to switch off anyway, without those writes. Nothing
    // more could be written, and the boot menu still releases and unmounts the stick before the power goes; without
    // it, pulling the plug was the only way out, which damages the stick further.
    bool standbyWithoutWrites = false; // SWITCH OFF chosen: the next request skips the writes
    bool idleInhibited = false; // the screensaver is held off while the transport runs (plan §13.2 Power)
    ThermalWatch thermal;
    loop.setFrameHook(
        [&]
        {
            if (const bool playing = engine->feed().playing; playing != idleInhibited)
            {
                idleInhibited = playing;
                platform.power().inhibitIdle(playing);
            }
            if (consoleOn)
                console.poll();
            if (document)
                document->frame(static_cast<double>(base::os::monotonicNs()) / 1e6, false);
            const double nowMs = static_cast<double>(base::os::monotonicNs()) / 1e6;
            if (auto hot = thermal.poll(nowMs, [&platform] { return platform.sensors().socTemperatureC(); }); hot && gui)
                gui->shell().showToast(*hot);
            // A standby: saved and checked, then quit for the boot menu; refused, the unit stays on and says why.
            if (standby.takeRequest())
            {
                const bool byKey = std::exchange(standbyByKey, false);
                const bool force = std::exchange(standbyWithoutWrites, false);
                if (const auto r = standby.prepare(force ? StandbyHandoff::Persist {} : saveForStandby); r)
                {
                    if (force)
                        DECK_LOG_WARN("app", "standby without saving: chosen after a failed write");
                    loop.quit();
                }
                else
                {
                    DECK_LOG_WARN("app", "standby cancelled: %s (%s)", r.error().message.c_str(),
                                 r.error().detail.c_str());
                    if (gui && byKey && ! force && standby.offered())
                    {
                        gui::MessageRequest m;
                        m.icon = gui::glyph::Kind::Caution;
                        m.title = "POWER";
                        m.lines = {"Could not save before switching off:", r.error().message,
                                   "Switch off anyway? Unsaved changes will be lost."};
                        m.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"SWITCH OFF", gui::ButtonStyle::Destructive}};
                        m.defaultButton = 0; // the safe one
                        m.onResult = [&standby, &standbyWithoutWrites](int button)
                        {
                            if (button != 1)
                                return;
                            standbyWithoutWrites = true;
                            standby.request();
                        };
                        gui->shell().showMessage(std::move(m));
                    }
                    else if (gui)
                        gui->shell().showToast(r.error().message);
                    power.woke(nowMs); // AUTO STANDBY's four hours start again
                }
            }
            // Controller ports first: their taps follow into this frame's MIDI settings.
            controllers.frame(
                [&gui, &strip, nowMs](const hal::ControlEvent& e)
                {
                    strip.observe(e);
                    if (gui)
                        gui->control(e, nowMs);
                });
            if (keys != nullptr && keys->revision() != keysSaved)
            {
                keysSaved = keys->revision();
                utility.setText("keyboard.map", keys->save());
            }
            if (midi)
                midi->frame(nowMs);
            if (extAudio)
                extAudio->frame(nowMs);
            utilitySync.frame();
            if (plugins)
            {
                const auto f = engine->feed();
                plugins->frame(static_cast<std::uint32_t>(static_cast<std::uint64_t>(nowMs)), f.scene, f.pendingScene);
            }
            if (! gui)
                engine->collect(); // the GUI's frame collects otherwise
            if (nowMs - volumesAtMs >= 2000.0)
            {
                volumesAtMs = nowMs;
                samples.setVolumes(sampleLocations(platform.storage().volumes(), paths.data), &bus.project());
            }
            samples.frame();
        });

    const auto result = loop.run();
    // The boot menu switches the unit off only on the receipt and exit status 76 (a signal since then: a plain quit).
    const bool powerOff = standby.ready() && result.signal == 0;
    if (powerOff)
        platform.power().muteOutputs(true); // silent before anything stops: no click when the power goes
    if (const auto shot = get(settings, "screenshot"); gui && ! shot.empty())
    {
        if (gui->writeScreenshot(shot))
            DECK_LOG_INFO("gui", "screenshot %s", shot.c_str());
        else
            DECK_LOG_WARN("gui", "screenshot %s: no frame or not writable", shot.c_str());
    }
    console.stop();
    crashContext = "shut-down";
    if (document)
        document->waitForSave(); // a SAVE in flight first (the GUI is still there for its completion)
    if (plugins)
        plugins->save(true); // the changed plug-in states (knob turns still queued too), recorded before the autosave
    if (document)
    {
        document->shutdown(); // unsaved changes are autosaved (after a standby's checked writes: nothing is left)
        if (plugins)
            plugins->detach(*document); // the plug-in host goes before the document
    }

    if (auto* s = platform.strip())
        s->stop();
    if (idleInhibited)
        platform.power().inhibitIdle(false);
    if (auto* panel = platform.panel())
        panel->stop();
    if (audio)
    {
        const auto s = audio->stats();
        audioHost->stop();
        DECK_LOG_INFO("audio", "stopped after %llu periods, %llu xruns", static_cast<unsigned long long>(s.periods),
                     static_cast<unsigned long long>(s.xruns));
    }
    audio = nullptr;
    audioHost.reset(); // the master is stopped and closed, then the interface, before the engine it called goes
    plugins.reset();  // nothing renders them now
    gui.reset();
    midi.reset(); // the port threads end before the engine's MIDI hub goes
    samples.detach();
    if (document)
        document->bus().setApplyHook({});
    else
        scratchBus->setApplyHook({});
    engine.reset();
    const char* why = result.signal != 0    ? "signal"
                      : result.windowClosed ? "window closed"
                      : powerOff            ? "standby"
                                            : "done";
    DECK_LOG_INFO("app", "quit (%s) after %llu frames", why, static_cast<unsigned long long>(result.frames));
    platform.tuning().restore();
    log.drainRealtime();
    log.sync();
    return powerOff ? StandbyHandoff::kExitCode : 0;
}
} // namespace app
