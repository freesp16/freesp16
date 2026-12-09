// RENDER AUDIO through the router: the "render" view's host renders the current pattern (MIX) and a stem on offline
// engines in the frame hook and writes the WAV files into RenderedAudio; render.* preferences are router values;
// refusals report why; TO TRACK puts the files on the free tracks, the samples load, one undo step.
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/SampleHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "deck/base/threads/ThreadMap.h"
#include "domain/Render.h"
#include "edit/CommandBus.h"

#include "gui/screens/render/RenderHost.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

TEST_CASE("Frame area: RENDER AUDIO writes the batch's files")
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / "frame-render";
    fs::remove_all(dir);
    fs::create_directories(dir);
    app::Document::Config dc;
    dc.dataDir = dir;
    dc.autosave = false;
    app::Document doc(dc);
    (void) doc.start(0);
    auto p = model::newProject();
    p->scenes[0].patterns[0].length = 16;
    doc.bus().replaceProject(std::move(p));
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    app::UiRouter router;
    app::registerFrameArea(router, context);

    const auto* view = static_cast<const gui::screens::RenderView*>(router.view("render"));
    REQUIRE(view != nullptr);
    REQUIRE(view->host != nullptr);
    auto& host = *view->host;
    auto& values = router.values();
    REQUIRE(values.spec("render.bitDepth") != nullptr);
    CHECK(values.get("render.bitDepth", 0) == 1.0f); // 24-bit
    values.set("render.bitDepth", 0, 0.0f);         // 16-bit

    gui::screens::RenderRequest req;
    CHECK_FALSE(host.start(req));
    CHECK_FALSE(host.status().error.empty());
    req.mix = true;
    req.destination = 1;
    CHECK_FALSE(host.start(req)); // no external location
    req.destination = 0;
    req.arrangement = true;
    CHECK_FALSE(host.start(req)); // the arrangement is empty
    req.arrangement = false;
    req.tracks = 1u << 2; // + track 3
    REQUIRE(host.start(req));
    CHECK(host.status().busy);
    CHECK(host.status().count == 2);
    CHECK_FALSE(host.start(req)); // busy
    for (int frame = 0; frame < 10000 && host.status().busy; ++frame)
        router.frame(frame);
    const auto& s = host.status();
    CHECK_FALSE(s.busy);
    CHECK_FALSE(s.failed);
    CHECK(s.written == 2);
    CHECK(s.finished == 1);
    CHECK(s.bars == 1.0);
    CHECK(s.bpm == Catch::Approx(120.0));
    REQUIRE(fs::exists(dir / "RenderedAudio" / "Untitled_01_01_1.wav"));
    REQUIRE(fs::exists(dir / "RenderedAudio" / "Untitled_01_01_T03_1.wav"));
    CHECK(fs::file_size(dir / "RenderedAudio" / "Untitled_01_01_1.wav") == 44 + 88200 * 4); // 16-bit stereo, 1 bar
    CHECK(s.lastFile.find("T03") != std::string::npos);

    // Cancel stops the batch.
    REQUIRE(host.start(req));
    host.cancel();
    router.frame(0);
    CHECK_FALSE(host.status().busy);
    CHECK(host.status().cancelled);
    CHECK(host.status().finished == 2);
}

TEST_CASE("Frame area: RENDER AUDIO TO TRACK")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "frame-render-to-track";
    fs::remove_all(lib);
    fs::create_directories(lib);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    app::EngineHost engine;
    samples.attach(engine);
    edit::CommandBus bus;
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    auto p = model::newProject();
    p->scenes[0].patterns[0].length = 16;
    p->samples.push_back(model::SampleRef {"sha256:x", "$Lib/x.wav", "x", {}});
    p->scenes[0].tracks[0].playback.sample = "sha256:x"; // track 1 is taken: the file goes to track 2
    bus.replaceProject(std::move(p));
    const auto original = bus.project();

    app::AppContext context;
    context.bus = &bus;
    context.samples = &samples;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& host = *static_cast<const gui::screens::RenderView*>(router.view("render"))->host;

    gui::screens::RenderRequest req;
    req.mix = true;
    req.destination = 2;
    REQUIRE(host.start(req));
    for (int frame = 0; frame < 10000 && host.status().busy; ++frame)
        router.frame(frame);
    REQUIRE_FALSE(host.status().failed);
    CHECK(host.status().written == 1);
    const auto& t2 = bus.project().scenes[0].tracks[1];
    REQUIRE_FALSE(t2.playback.sample.empty());
    const auto* ref = bus.project().sample(t2.playback.sample);
    REQUIRE(ref != nullptr);
    CHECK(ref->path == "$Lib/RenderedAudio/Untitled_01_01_1.wav");
    CHECK(ref->id.rfind("sha256:", 0) == 0);
    bool loaded = false;
    for (int i = 0; i < 2000 && ! loaded; ++i)
    {
        samples.workers().drain();
        samples.frame();
        loaded = samples.tracks().current(core::SceneIndex {0}, core::TrackIndex {1}) != nullptr;
    }
    CHECK(loaded);
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    // Every SAMPLE track taken: refused before rendering.
    auto full = std::make_unique<model::Project>(bus.project());
    for (auto& t : full->scenes[0].tracks)
        t.playback.sample = "sha256:x";
    bus.replaceProject(std::move(full));
    CHECK_FALSE(host.start(req));
    CHECK(host.status().error == "Not enough empty tracks");
    bus.setApplyHook({});
    samples.detach();
}

TEST_CASE("Frame area: RENDER AUDIO hears a slice track (the sample and its slice map reach the offline engine)")
{
    // The unit's path: a library WAV the track names, 20 slices (the default grid holds 16), the steps' slice locks
    // as the recorder writes them; the slot holds its buffer (loaded the live way, the workers and the frame pump),
    // and the mix renders loudly — a step's slice lock without the track's slice map is silent.
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / "frame-render-slices";
    fs::remove_all(dir);
    fs::create_directories(dir);
    domain::render::Rendered loud;
    loud.left.assign(44100, 0.5f);
    loud.right = loud.left;
    double peak = 0;
    const auto wav = domain::render::encodeWav(loud, 16, false, peak);
    {
        std::ofstream f(dir / "loop.wav", std::ios::binary);
        f.write(reinterpret_cast<const char*>(wav.data()), static_cast<std::streamsize>(wav.size()));
        REQUIRE(f.good());
    }

    app::Document::Config dc;
    dc.dataDir = dir;
    dc.autosave = false;
    app::Document doc(dc);
    (void) doc.start(0);
    auto p = model::newProject();
    p->settings.tempo = 120.0;
    p->samples.push_back(model::SampleRef {"sha256:loop", "$Lib/loop.wav", "loop", {}});
    auto& tr = p->scenes[0].tracks[0];
    tr.playback.sample = "sha256:loop";
    tr.slices.gridCount = 20;
    auto& pat = p->scenes[0].patterns[0];
    pat.length = 16;
    for (int s = 0; s < 16; s += 4)
    {
        pat.cells[0][static_cast<std::size_t>(s)].trig = model::Trig::Full;
        pat.setLock({static_cast<std::uint8_t>(s), 0, model::LockSlot::Slice, 18.0});
    }
    doc.bus().replaceProject(std::move(p));

    app::SampleHost samples(base::threads::ThreadMap {}, dir, [] { return fs::path {}; });
    bool loaded = false;
    for (int i = 0; i < 2000 && ! loaded; ++i)
    {
        samples.tracks().sync(doc.bus().project(), core::SceneIndex {0}, core::TrackIndex {0}, core::kEngineRate, {});
        samples.workers().drain();
        samples.frame();
        loaded = samples.tracks().current(core::SceneIndex {0}, core::TrackIndex {0}) != nullptr;
    }
    REQUIRE(loaded);

    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    context.samples = &samples;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& host = *static_cast<const gui::screens::RenderView*>(router.view("render"))->host;
    gui::screens::RenderRequest req;
    req.mix = true;
    REQUIRE(host.start(req));
    for (int frame = 0; frame < 10000 && host.status().busy; ++frame)
        router.frame(frame);
    const auto& s = host.status();
    REQUIRE_FALSE(s.failed);
    CHECK(s.written == 1);
    INFO("the render's peak: " << s.peakDb << " dBFS");
    CHECK(s.peakDb > -30.0); // the slices sounded (a silent file reads −120)
}
