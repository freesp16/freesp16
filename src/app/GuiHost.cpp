#include "app/GuiHost.h"

#include "app/EngineHost.h"
#include "app/PowerHost.h"
#include "app/SurfaceHost.h"
#include "app/UiSync.h"
#include "app/views/Areas.h"
#include "deck/base/Log.h"
#include "deck/boards/sp16/Controls.h"
#include "deck/render/GlesRenderer.h"
#include "edit/CommandBus.h"
#include "gui/EmbeddedAtlas.h"
#include "gui/core/Touch.h"
#include "gui/popups/InputSourcesView.h"
#include "gui/screens/Screens.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <span>

namespace app
{
// The renderer's pixels: an offscreen canvas-sized buffer (persistent, so damage tracking holds), copied centred into
// the surface's back buffer at present: a full frame in full (the letterbox with it), a partial one only in its
// damaged rects, which are the surface's damage too (the unit converts and pans those only) — into the buffer the
// previous present filled; another one takes the frame in full.
class GuiHost::Presenter final : public gui::PixelPresenter
{
public:
    Presenter(int w, int h) : w_(w), h_(h), px_(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0u)
    {
        damage_.reserve(64); // the usual frame: no allocation in the GUI's present
    }
    int width() const noexcept override { return w_; }
    int height() const noexcept override { return h_; }
    std::uint32_t* pixels() noexcept override { return px_.data(); }
    int stridePixels() const noexcept override { return w_; }
    bool present() override { return blit(nullptr); }
    // Only `rects` (surface pixels) changed since the previous present: those go across, as the surface's damage.
    bool presentRects(std::span<const gui::IRect> rects) override { return blit(&rects); }
    std::string describe() const override { return "offscreen canvas → surface"; }
    void setSurface(hal::RenderSurface* s) noexcept { surface_ = s; }
    const std::vector<std::uint32_t>& canvas() const noexcept { return px_; }

private:
    static std::uint32_t* rowOf(hal::FrameBuffer& fb, int y) noexcept
    {
        return static_cast<std::uint32_t*>(static_cast<void*>(static_cast<std::uint8_t*>(fb.pixels) +
                                                              static_cast<std::ptrdiff_t>(y) * fb.strideBytes));
    }
    // `rects` null: the whole back buffer, the canvas centred and the letterbox in the canvas's background.
    bool blit(const std::span<const gui::IRect>* rects)
    {
        if (surface_ == nullptr)
            return false;
        auto* fb = surface_->backBuffer();
        if (fb == nullptr || fb->pixels == nullptr || fb->format != hal::PixelFormat::Xrgb8888)
            return false;
        const int W = fb->size.width, H = fb->size.height;
        const int ox = (W - w_) / 2, oy = (H - h_) / 2;
        // The back buffer may be another one than at the previous present (a surface with pages that change at every
        // present, as the KMS and Wayland ones do): that one shows an older frame, so this frame goes across in full,
        // the letterbox with it. The same buffer again holds the previous frame, as the offscreen canvas does.
        const bool sameBuffer = fb->pixels == drawnInto_;
        drawnInto_ = fb->pixels;
        if (rects != nullptr && sameBuffer)
        {
            // The canvas is where the last full present put it (the letterbox is its background still).
            damage_.clear();
            for (const auto& r : *rects)
            {
                const int x0 = std::clamp(r.x0, 0, w_), x1 = std::clamp(r.x1, 0, w_);
                const int y0 = std::clamp(r.y0, 0, h_), y1 = std::clamp(r.y1, 0, h_);
                for (int y = y0; y < y1; ++y)
                    std::memcpy(rowOf(*fb, y + oy) + ox + x0,
                                px_.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w_) + x0,
                                sizeof(std::uint32_t) * static_cast<std::size_t>(x1 - x0));
                if (x1 > x0 && y1 > y0)
                {
                    hal::Rect shown; // (not an aggregate: field by field)
                    shown.x = x0 + ox;
                    shown.y = y0 + oy;
                    shown.width = x1 - x0;
                    shown.height = y1 - y0;
                    damage_.push_back(shown);
                }
            }
            surface_->present(damage_);
            return true;
        }
        const std::uint32_t bg = px_.empty() ? 0u : px_[0]; // the canvas background fills the letterbox
        for (int y = 0; y < H; ++y)
        {
            auto* row = rowOf(*fb, y);
            const int sy = y - oy;
            if (sy < 0 || sy >= h_)
            {
                std::fill(row, row + W, bg);
                continue;
            }
            const int x0 = std::max(0, ox), x1 = std::min(W, ox + w_);
            std::fill(row, row + x0, bg);
            if (x1 > x0)
                std::memcpy(row + x0, px_.data() + static_cast<std::size_t>(sy) * static_cast<std::size_t>(w_) + (x0 - ox),
                            sizeof(std::uint32_t) * static_cast<std::size_t>(x1 - x0));
            std::fill(row + std::max(x1, x0), row + W, bg);
        }
        surface_->present({});
        return true;
    }
    int w_, h_;
    std::vector<std::uint32_t> px_;
    hal::RenderSurface* surface_ = nullptr;
    std::vector<hal::Rect> damage_; // this frame's rects as the surface takes them
    const void* drawnInto_ = nullptr; // the back buffer the previous present filled
};

GuiHost::GuiHost(edit::CommandBus& bus, EngineHost* engine, std::string atlasDir, std::filesystem::path settingsFile,
                 AppContext context)
    : bus_(bus), engine_(engine), atlasDir_(std::move(atlasDir)), settings_(std::move(settingsFile)),
      context_(context), values_(bus, &pattern_)
{
    context_.bus = &bus;
    context_.engine = engine;
    if (context_.settings == nullptr) // the application's (shared with its subsystems), else the GUI's own
        context_.settings = &settings_;
    context_.settings->attachProject(&bus);
    values_.setFallback(&router_.values()); // the areas' keys (UiRouter::addValues), then the UTILITY settings
    router_.setValuesFallback(context_.settings);
    gui::screens::registerAll(screens_, bodies_);
    gui::screens::registerPopups(popups_);
    gui::ShellConfig cfg;
    cfg.popups = &popups_;
    cfg.screens = &screens_;
    cfg.bodies = &bodies_;
    cfg.values = &values_;
    cfg.measure = [this](gui::TextStyleId s, std::string_view t) {
        // Canvas lpx: the atlas measures surface pixels at its scale. Before the atlas exists: a rough width.
        return atlas_.loaded() ? atlas_.measure(s, t) / atlas_.scale() : 9.0f * static_cast<float>(t.size());
    };
    cfg.log = [](const std::string& line) { DECK_LOG_DEBUG("gui", "%s", line.c_str()); };
    cfg.commands = [this](const gui::UiCommand& c) {
        if (router_.command(c))
            return true;
        if (! router_.hasCommand(c.id))
            DECK_LOG_INFO("gui", "command %.*s (%d, %d, %d): not implemented yet", static_cast<int>(c.id.size()),
                         c.id.data(), c.a, c.b, c.c);
        return false;
    };
    cfg.views = [this](std::string_view name) { return router_.view(name); };
    shell_ = std::make_unique<gui::Shell>(std::move(cfg));
    context_.host = shell_.get();
    surface_ = std::make_unique<SurfaceHost>(*shell_, bus, engine, context_.settings, context_.platform);
    // The touch strip's mode is the physical UI's (its Performer); the screens that set it go through these.
    context_.stripMode = [this] { return surface_->performer().stripMode(); };
    context_.setStripMode = [this](int mode) { surface_->performer().setStripMode(mode); };
    registerAreas(router_, context_);
}

GuiHost::~GuiHost() = default;

bool GuiHost::admit(const hal::ControlEvent& e, double nowMs)
{
    if (context_.power == nullptr)
        return true;
    using K = hal::ControlEvent::Kind;
    if (e.kind == K::Touch)
    {
        if (e.value == gui::touch::kDown)
        {
            swallowTouch_ = ! context_.power->operation(nowMs);
            return ! swallowTouch_;
        }
        if (swallowTouch_) // the rest of the touch that woke the screen
        {
            if (e.value == gui::touch::kUp)
                swallowTouch_ = false;
            return false;
        }
        return true;
    }
    if (e.kind == K::Release)
    {
        if (e.control == swallowControl_)
        {
            swallowControl_ = hal::kNoControl;
            return false; // the release of the press that woke the screen
        }
        return true;
    }
    if (e.kind == K::Pressure)
        return e.control != swallowControl_;
    if (! context_.power->operation(nowMs))
    {
        if (e.kind == K::Press)
            swallowControl_ = e.control;
        return false; // the operation that ends the screen saver does nothing else (manual p.43)
    }
    return true;
}

void GuiHost::control(const hal::ControlEvent& e, double nowMs)
{
    if (! admit(e, nowMs))
        return;
    surface_->control(e, nowMs); // the physical UI decides what reaches the engine and the shell
}

void GuiHost::touch(const hal::TouchEvent& t, double nowMs)
{
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Touch;
    e.control = sp16::Control::Screen;
    e.value = t.kind == hal::TouchEvent::Kind::Down ? gui::touch::kDown
              : t.kind == hal::TouchEvent::Kind::Move ? gui::touch::kDrag
                                                      : gui::touch::kUp;
    e.x = static_cast<std::int16_t>(t.x);
    e.y = static_cast<std::int16_t>(t.y);
    e.timeNs = t.timeNs;
    e.source = hal::kSourceVirtual;
    if (! admit(e, nowMs))
        return;
    shell_->dispatch(e, nowMs);
}

bool GuiHost::ensureRenderer(hal::RenderSurface& surface, std::string& error)
{
    if (renderer_ && surface.size() == surfaceSize_)
        return true;
    surfaceSize_ = surface.size();
    // The largest canvas scale with an offline atlas that fits the surface.
    const float scale = surfaceSize_.width >= 1280 && surfaceSize_.height >= 768 ? 1.0f : 0.625f;
    gui::registerEmbeddedAtlas(); // the unit's build: the 0.625 atlas inside the program
    if (! atlas_.loaded() || atlas_.scale() != scale)
        if (! atlas_.loadFrom(atlasDir_, scale, error))
            return false;
    canvasW_ = static_cast<int>(1280 * scale + 0.5f); // lint-ok: the canvas size
    canvasH_ = static_cast<int>(768 * scale + 0.5f);  // lint-ok: the canvas size
    if (surface.backend() == hal::RenderBackend::Gles2)
    {
        presenter_ = nullptr;
        renderer_ = gui::makeGlesRenderer(surface, atlas_, error);
        if (! renderer_)
            return false;
        DECK_LOG_INFO("gui", "%s", renderer_->describe().c_str());
        return true;
    }
    auto presenter = std::make_unique<Presenter>(canvasW_, canvasH_);
    presenter_ = presenter.get();
    renderer_ = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas_), std::move(presenter), &atlas_);
    if (! renderer_)
    {
        error = "no software renderer";
        return false;
    }
    // Damage tracking on (the device's soft path): a frame rasterises, copies and presents only what changed in it;
    // the first frame after it opens or the screen saver ends is drawn in full (frame() invalidates).
    DECK_LOG_INFO("gui", "canvas %d x %d (atlas %.3f) in a %d x %d surface", canvasW_, canvasH_,
                 static_cast<double>(scale), surfaceSize_.width, surfaceSize_.height);
    return true;
}

bool GuiHost::frame(hal::RenderSurface& surface, double nowMs)
{
    auto& state = shell_->state();
    engine::UiFeed feed {};
    const bool live = engine_ != nullptr;
    if (live)
    {
        engine_->collect();
        feed = engine_->feed();
        supplyFeeds(shell_->feeds(), feed);
    }
    fillUiState(state, bus_.project(), live ? &feed : nullptr,
                static_cast<const gui::popups::InputSourcesView*>(router_.view(gui::popups::kInputSourcesView)));
    pattern_ = state.pattern - 1;
    const bool input = surface_->frame(nowMs, live ? &feed : nullptr);
    router_.frame(nowMs);
    if (context_.power != nullptr)
        context_.power->frame(nowMs, live ? &feed : nullptr);
    // SCREEN SAVER: one dark frame, then nothing until an operation wakes the screen (redrawn in full).
    const bool blank = context_.power != nullptr && context_.power->dimmed();
    if (blank && blanked_)
        return false;
    const bool unblank = ! blank && blanked_;
    const bool moving = live && feed.playing;
    // A frame the shell has nothing new for is not built (the renderer would find nothing damaged in it either).
    if (! blank && ! unblank && ! shell_->dirty(nowMs) && ! moving && ! input && drawn_ > 0)
        return false;
    std::string error;
    if (! ensureRenderer(surface, error))
    {
        if (! atlasFailed_)
            DECK_LOG_ERROR("gui", "renderer: %s", error.c_str());
        atlasFailed_ = true;
        return false;
    }
    dl_.clear();
    if (blank)
        dl_.fill({0, 0, 1280, 768}, 0xFF000000u); // lint-ok: the canvas
    else
        shell_->frame(dl_, nowMs);
    if (unblank)
        renderer_->invalidate(); // the screen showed the saver's frame: the next is drawn in full
    blanked_ = blank;
    if (presenter_ != nullptr)
        presenter_->setSurface(&surface);
    gui::FrameTiming timing;
    renderer_->render(dl_, timing);
    ++drawn_;
    return true;
}

bool GuiHost::writeScreenshot(const std::string& path) const // rt-ok: message thread, on request
{
    if (! renderer_ || drawn_ == 0)
        return false;
    // Soft: the canvas; GLES2: the whole surface, read back from the GPU.
    std::vector<std::uint32_t> gpu;
    int w = canvasW_, h = canvasH_;
    const std::vector<std::uint32_t>* px = nullptr;
    if (presenter_ != nullptr)
        px = &presenter_->canvas();
    else
    {
        if (! renderer_->readPixels(gpu))
            return false;
        w = renderer_->width();
        h = renderer_->height();
        px = &gpu;
    }
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (f == nullptr)
        return false;
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    std::vector<unsigned char> row(static_cast<std::size_t>(w) * 3);
    bool ok = true;
    for (int y = 0; y < h && ok; ++y)
    {
        for (int x = 0; x < w; ++x)
        {
            const std::uint32_t c = (*px)[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)];
            row[static_cast<std::size_t>(x) * 3 + 0] = static_cast<unsigned char>(c >> 16);
            row[static_cast<std::size_t>(x) * 3 + 1] = static_cast<unsigned char>(c >> 8);
            row[static_cast<std::size_t>(x) * 3 + 2] = static_cast<unsigned char>(c);
        }
        ok = std::fwrite(row.data(), 1, row.size(), f) == row.size();
    }
    return std::fclose(f) == 0 && ok;
}
} // namespace app
