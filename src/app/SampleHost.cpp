#include "app/SampleHost.h"

#include "app/EngineHost.h"
#include "core/Limits.h"
#include "deck/base/Log.h"
#include "domain/SliceEdits.h"
#include "engine/bridge/EngineBridge.h"

#include <algorithm>

namespace app
{
namespace lib = services::library;

SampleHost::SampleHost(const base::threads::ThreadMap& threads, std::filesystem::path library,
                       std::function<std::filesystem::path()> bundle)
    : library_(std::move(library)), bundle_(std::move(bundle)),
      sliceSettings_(static_cast<std::size_t>(core::kScenes * core::kTracks)),
      slicesSent_(static_cast<std::size_t>(core::kScenes * core::kTracks)),
      slicesValid_(static_cast<std::size_t>(core::kScenes * core::kTracks), false)
{
    workers_ = std::make_unique<lib::Workers>(threads);
    pool_ = std::make_unique<lib::SamplePool>(*workers_);
    lib::SampleRoots roots;
    roots.library = library_;
    tracks_ = std::make_unique<lib::TrackSamples>(*pool_, roots);
    pool_->onReplaced = [t = tracks_.get()](const dsp::SampleBuffer* o, const dsp::SampleBuffer* n)
    { t->replace(o, n); };
    browser_ = std::make_unique<lib::SampleLibrary>(*workers_);
    if (! library_.empty())
        if (auto r = browser_->setRoot(library_); ! r)
            DECK_LOG_WARN("samples", "library %s: %s", library_.string().c_str(), r.error().message.c_str());
    preview_ = std::make_unique<lib::PreviewService>(*pool_, *workers_, core::kEngineRate);
}

SampleHost::~SampleHost()
{
    detach();
    preview_.reset(); // its own buffers, before the pool
    tracks_.reset(); // the slots' references back to the pool, then the pool frees what nobody holds
    pool_.reset();
    workers_.reset();
}

void SampleHost::attach(EngineHost& engine)
{
    engine_ = &engine;
    tracks_->onInstalled = [this](core::SceneIndex s, core::TrackIndex t, const dsp::SampleBuffer* buffer)
    {
        if (engine_ != nullptr && ! engine_->bridge().installSample(s.value(), t.value(), buffer))
            DECK_LOG_WARN("samples", "scene %d track %d: the engine's queue is full, the sample waits for a re-sync",
                         s.value() + 1, t.value() + 1);
        installSlices(s.value(), t.value()); // the table follows the new frame count
    };
    preview_->onPlay = [this](const dsp::SampleBuffer* b, std::int64_t from) {
        return engine_ != nullptr && engine_->bridge().installPreview(b, from);
    };
    engine.sync().setSampleHook(
        [this](const model::Project& p, int scene, int track)
        {
            auto roots = tracks_->roots();
            roots.bundle = bundle_ ? bundle_() : std::filesystem::path {};
            tracks_->setRoots(std::move(roots));
            tracks_->sync(p, core::SceneIndex(scene), core::TrackIndex(track), core::kEngineRate,
                          [](core::SceneIndex s, core::TrackIndex t, base::Result<lib::SampleHandle> r,
                             const lib::LoadInfo&)
                          {
                              if (! r)
                                  DECK_LOG_WARN("samples", "scene %d track %d: %s", s.value() + 1, t.value() + 1,
                                               r.error().message.c_str());
                          });
            const auto at = static_cast<std::size_t>((scene & (core::kScenes - 1)) * core::kTracks +
                                                     (track & (core::kTracks - 1)));
            sliceSettings_[at] = p.scenes[static_cast<std::size_t>(scene & (core::kScenes - 1))]
                                     .tracks[static_cast<std::size_t>(track & (core::kTracks - 1))]
                                     .slices;
            installSlices(scene, track);
        });
}

void SampleHost::installSlices(int scene, int track)
{
    if (engine_ == nullptr)
        return;
    scene &= core::kScenes - 1;
    track &= core::kTracks - 1;
    const auto at = static_cast<std::size_t>(scene * core::kTracks + track);
    const auto* buffer = tracks_->current(core::SceneIndex(scene), core::TrackIndex(track));
    const auto table = domain::slice::buildTable(sliceSettings_[at], buffer != nullptr ? buffer->frames : 0);
    if (slicesValid_[at] && slicesSent_[at].slices == table.slices && slicesSent_[at].window == table.window &&
        slicesSent_[at].frames == table.frames && slicesSent_[at].points == table.points)
        return;
    if (! engine_->bridge().install(engine::bridge::InstallKind::SliceMap, scene, track,
                                    std::make_unique<model::slice::SliceTable>(table)))
    {
        slicesValid_[at] = false; // the next sync posts it again
        return;
    }
    slicesSent_[at] = table;
    slicesValid_[at] = true;
}

void SampleHost::detach()
{
    std::fill(slicesValid_.begin(), slicesValid_.end(), false); // another engine starts without tables
    if (engine_ != nullptr)
        engine_->sync().setSampleHook({});
    if (tracks_)
        tracks_->onInstalled = {};
    if (preview_)
    {
        preview_->stop();
        preview_->onPlay = {};
    }
    engine_ = nullptr;
}

bool SampleHost::setVolumes(std::vector<lib::Location> volumes, const model::Project* project)
{
    if (! browser_->setRemovable(std::move(volumes)))
        return false;
    auto roots = browser_->roots();
    roots.bundle = tracks_->roots().bundle;
    tracks_->setRoots(std::move(roots));
    std::string names;
    for (const auto& l : browser_->locations())
        names += (names.empty() ? "" : ", ") + l.alias + " = " + l.root.string();
    DECK_LOG_INFO("samples", "locations: %s", names.c_str());
    if (project != nullptr)
        tracks_->retryFailed(*project, core::kEngineRate);
    return true;
}

void SampleHost::frame()
{
    workers_->pump();
    preview_->tick();
    pool_->collect();
}

void SampleHost::syncSlots(const model::Project& project)
{
    auto roots = tracks_->roots();
    roots.bundle = bundle_ ? bundle_() : std::filesystem::path {};
    tracks_->setRoots(std::move(roots));
    const auto logError = [](core::SceneIndex s, core::TrackIndex t, base::Result<lib::SampleHandle> r,
                             const lib::LoadInfo&)
    {
        if (! r)
            DECK_LOG_WARN("samples", "scene %d track %d: %s", s.value() + 1, t.value() + 1,
                          r.error().message.c_str());
    };
    tracks_->syncAll(project, core::kEngineRate, logError);
    tracks_->retryFailed(project, core::kEngineRate, logError); // a slot that failed holds its path: sync skips it
}
} // namespace app
