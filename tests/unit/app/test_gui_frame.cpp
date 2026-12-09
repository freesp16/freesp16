// The GUI's frames in the application (app/GuiHost) on the unit's soft path: the canvas is rasterised and copied into
// the surface's back buffer by its damage only (a full copy for the first frame, and in the letterbox), and the
// surface is handed that damage as it is — into the back buffer the present before filled; another one (a surface
// with several pages) takes the whole frame. A fake surface keeps what it was shown: after every frame it holds
// exactly the canvas (app::GuiHost::writeScreenshot), centred, with the canvas background around it.
#include "GuiRig.h"

#include "app/GuiHost.h"

#include "deck/boards/sp16/Controls.h"
#include "edit/CommandBus.h"
#include "gui/core/Touch.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace
{
using Kind = hal::TouchEvent::Kind;
constexpr int kW = 800, kH = 480; // the unit's canvas (the 0.625 atlas)

using app_test::Surface;

// A MIDI track's SEQUENCE with notes, on a surface of the given size.
struct Rig
{
    edit::CommandBus bus;
    app::GuiHost gui;
    Surface surface;
    double now = 1000.0;
    std::filesystem::path shot; // where the canvas is read back

    Rig(int w = kW, int h = kH, int serial = 0, int pages = 1)
        : bus(projectWithNotes()), gui(bus, nullptr, std::string(APP_SOURCE_DIR) + "/resources/atlas"),
          surface(w, h, pages),
          shot(std::filesystem::temp_directory_path() / ("freesp16_gui_frame_" + std::to_string(serial) + ".ppm"))
    {
        gui.shell().state().selectedTrack = 3;
        REQUIRE(gui.shell().open("track.sequence"));
        REQUIRE(frame()); // the screen's first frame
    }
    static std::unique_ptr<model::Project> projectWithNotes()
    {
        auto p = model::newProject();
        p->scenes[0].tracks[2].type = model::TrackType::Midi;
        p->scenes[0].patterns[0].notes = {{2, 60, 100, 0, 120}, {2, 64, 90, 240, 60}, {2, 67, 110, 600, 240},
                                         {2, 72, 100, 1200, 480}};
        return p;
    }
    ~Rig() { std::error_code ignored; std::filesystem::remove(shot, ignored); }
    bool frame()
    {
        now += 16;
        return gui.frame(surface, now);
    }
    // The screen's transition, until the shell has nothing more to draw (or long past it).
    void settle(int frames = 120)
    {
        for (int i = 0; i < frames; ++i)
            (void) frame();
    }
    // A touch at canvas coordinates (lpx), as the panel reports them.
    void touch(float x, float y, Kind kind)
    {
        hal::TouchEvent t;
        t.kind = kind;
        t.x = static_cast<int>(x / gui::touch::kToCanvas);
        t.y = static_cast<int>(y / gui::touch::kToCanvas);
        t.timeNs = static_cast<std::int64_t>(now * 1e6);
        gui.touch(t, now);
    }
    // The canvas of the last frame, as GuiHost::writeScreenshot gives it.
    std::vector<std::uint32_t> canvas() const
    {
        REQUIRE(gui.writeScreenshot(shot.string()));
        std::ifstream f(shot, std::ios::binary);
        int w = 0, h = 0, max = 0;
        std::string magic;
        f >> magic >> w >> h >> max;
        REQUIRE(magic == "P6");
        REQUIRE(w == kW);
        REQUIRE(h == kH);
        f.get(); // the one byte of whitespace after the header
        std::vector<std::uint32_t> px(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
        for (auto& c : px)
        {
            const unsigned char rgb[3] = {static_cast<unsigned char>(f.get()), static_cast<unsigned char>(f.get()),
                                          static_cast<unsigned char>(f.get())};
            c = (static_cast<std::uint32_t>(rgb[0]) << 16) | (static_cast<std::uint32_t>(rgb[1]) << 8) | rgb[2];
        }
        REQUIRE(f.good());
        return px;
    }
    // The page the last present showed holds the canvas, centred, the rest in the canvas's top-left colour.
    void checkSurface(std::string_view what) const
    {
        const auto c = canvas();
        INFO(what);
        REQUIRE(c.size() == static_cast<std::size_t>(kW) * static_cast<std::size_t>(kH));
        const std::uint32_t rgb = 0x00ffffffu; // the canvas is copied as it is: its alpha byte is not the surface's
        const std::uint32_t bg = c[0] & rgb;
        const int ox = (surface.size_.width - kW) / 2, oy = (surface.size_.height - kH) / 2;
        const std::uint32_t* shown = surface.pixels(surface.shownPage);
        long differing = 0;
        for (int y = 0; y < surface.size_.height; ++y)
            for (int x = 0; x < surface.size_.width; ++x)
            {
                const int sx = x - ox, sy = y - oy;
                const bool inside = sx >= 0 && sx < kW && sy >= 0 && sy < kH;
                const auto i = static_cast<std::size_t>(sy) * static_cast<std::size_t>(kW) +
                              static_cast<std::size_t>(sx);
                const std::uint32_t want = inside ? c[i] & rgb : bg;
                differing += (shown[static_cast<std::size_t>(y) * static_cast<std::size_t>(surface.size_.width) +
                                       static_cast<std::size_t>(x)] &
                              rgb) != want;
            }
        INFO(what << ": " << differing << " pixels of the surface differ from the canvas");
        CHECK(differing == 0);
    }
    // The last present handed the surface rects, all of them inside the canvas (moved to where it lies on the
    // surface), a part of it. Returns their area in pixels.
    long checkPartial(std::string_view what) const
    {
        INFO(what);
        REQUIRE(! surface.damage.empty()); // an empty list would mean the whole surface
        const int ox = (surface.size_.width - kW) / 2, oy = (surface.size_.height - kH) / 2;
        long area = 0;
        for (const auto& r : surface.damage)
        {
            REQUIRE(r.width > 0);
            REQUIRE(r.height > 0);
            REQUIRE(r.x >= ox);
            REQUIRE(r.y >= oy);
            REQUIRE(r.x + r.width <= ox + kW);
            REQUIRE(r.y + r.height <= oy + kH);
            area += static_cast<long>(r.width) * static_cast<long>(r.height);
        }
        INFO(what << ": " << surface.damage.size() << " rects, " << area << " px");
        CHECK(area < static_cast<long>(kW) * kH); // a part of the canvas
        return area;
    }
};
} // namespace

TEST_CASE("gui frame: the first frame goes across in full, the roll's pan and zoom by their damage only",
          "[app][gui][damage]")
{
    Rig r(kW, kH, 1);
    REQUIRE(r.surface.presents == 1); // the screen opened: one frame, in full
    CHECK(r.surface.fulls == 1);
    r.checkSurface("the screen's first frame");
    r.settle(); // the screen's transition: whole frames while the whole screen moves
    r.checkSurface("the screen has settled");
    CHECK(r.surface.fulls > 1);
    const long presents = r.surface.presents;

    // The pan, in the steps a finger sends. The press and the release draw nothing; every drag frame copies and
    // presents a part of the canvas only: the roll (the grid, the keys, the ruler).
    r.touch(400, 304, Kind::Down);
    (void) r.frame();
    r.checkSurface("the pan's press");
    long most = 0;
    for (int i = 1; i <= 12; ++i)
    {
        r.touch(400, 304.0f - 16.0f * static_cast<float>(i), Kind::Move);
        REQUIRE(r.frame());
        r.checkSurface("the pan's drag");
        most = std::max(most, r.checkPartial("the pan's drag"));
    }
    r.touch(400, 112, Kind::Up);
    (void) r.frame();
    r.checkSurface("the pan's release");
    CHECK(r.surface.presents == presents + 12);
    CHECK(most * 2 < static_cast<long>(kW) * kH); // under half the canvas a frame

    // The zoom on the keys: the same, in and out.
    const long presents2 = r.surface.presents;
    long zoomed = 0;
    r.touch(60, 304, Kind::Down);
    (void) r.frame();
    for (int i = 1; i <= 8; ++i)
    {
        r.touch(60, 304.0f - 24.0f * static_cast<float>(i), Kind::Move);
        REQUIRE(r.frame());
        if (r.surface.presents != presents2 + zoomed)
        {
            r.checkSurface("zooms in");
            (void) r.checkPartial("zooms in");
            ++zoomed;
        }
    }
    r.touch(60, 112, Kind::Up);
    (void) r.frame();
    r.checkSurface("the zoom's release");
    CHECK(zoomed >= 6); // the zoom followed the finger

    // Nothing happens: no frame is built, the surface is not presented to.
    r.settle(40);
    r.checkSurface("idle");
    const long shown = r.surface.presents;
    r.now += 100;
    CHECK_FALSE(r.gui.frame(r.surface, r.now));
    CHECK(r.surface.presents == shown);
    r.checkSurface("an idle frame");

    // After the idle frames the damage is still measured against what the surface holds.
    r.touch(400, 304, Kind::Down);
    (void) r.frame();
    r.touch(400, 288, Kind::Move);
    REQUIRE(r.frame());
    r.checkSurface("the pan after the idle frames");
    (void) r.checkPartial("the pan after the idle frames");
    r.touch(400, 288, Kind::Up);
    (void) r.frame();
    r.checkSurface("the release after the idle frames");
    CHECK(r.surface.presents == shown + 1);
}

TEST_CASE("gui frame: on a larger surface the damage lands where the canvas lies, the letterbox stays",
          "[app][gui][damage]")
{
    Rig r(1024, 600, 2);
    REQUIRE(r.surface.presents == 1);
    CHECK(r.surface.fulls == 1);
    r.checkSurface("the screen's first frame, centred with its letterbox");
    r.settle();
    r.checkSurface("the screen has settled");
    r.touch(400, 304, Kind::Down);
    REQUIRE(r.frame());
    r.touch(400, 272, Kind::Move);
    REQUIRE(r.frame());
    r.checkSurface("the pan's drag");
    (void) r.checkPartial("the pan's drag");
    // The last full frame filled the letterbox with the canvas background: the partial ones left it alone.
    CHECK(r.surface.fulls > 1);
    const auto c = r.canvas();
    const std::uint32_t bg = c[0] & 0x00ffffffu;
    const auto at = [&r](int x, int y) {
        return r.surface.pixels()[static_cast<std::size_t>(y) * static_cast<std::size_t>(r.surface.size_.width) +
                                  static_cast<std::size_t>(x)] &
               0x00ffffffu;
    };
    CHECK(at(0, 0) == bg);
    CHECK(at(1023, 599) == bg);
    CHECK(at(1023, 300) == bg);
    CHECK(at(512, 599) == bg);
}

TEST_CASE("gui frame: a frame with nothing changed is not shown, the selector's note is", "[app][gui][damage]")
{
    Rig r(kW, kH, 3);
    r.settle();
    r.checkSurface("the screen has settled");
    const long presents = r.surface.presents;
    r.now += 16;
    CHECK_FALSE(r.gui.frame(r.surface, r.now)); // nothing is dirty: no frame at all
    CHECK(r.surface.presents == presents);
    // The selector walks the notes: the selection ring moves.
    hal::ControlEvent e;
    e.control = sp16::Control::Selector;
    e.kind = hal::ControlEvent::Kind::Turn;
    e.value = 1;
    r.gui.control(e, r.now);
    REQUIRE(r.frame());
    r.checkSurface("the selector's turn");
    (void) r.checkPartial("the selector's turn");
    CHECK(r.surface.presents == presents + 1);
}

TEST_CASE("gui frame: a surface whose back buffer changes at every present gets every frame in full",
          "[app][gui][damage]")
{
    // Two pages, as the KMS surface has them: the next frame is drawn into the other page, which still shows the
    // frame from before the previous one. A partial frame there would mix two frames: each one goes across in full.
    Rig r(kW, kH, 4, 2);
    REQUIRE(r.surface.presents == 1);
    CHECK(r.surface.fulls == 1);
    r.checkSurface("the screen's first frame");
    r.settle();
    r.checkSurface("the screen has settled");
    CHECK(r.surface.fulls == r.surface.presents);
    const long presents = r.surface.presents;
    r.touch(400, 304, Kind::Down);
    (void) r.frame();
    r.touch(400, 288, Kind::Move);
    REQUIRE(r.frame()); // the pan: a part of the canvas changed
    r.checkSurface("the pan's drag, in the other page");
    CHECK(r.surface.presents == presents + 1);
    CHECK(r.surface.fulls == r.surface.presents);
    CHECK(r.surface.damage.empty());
    r.touch(400, 272, Kind::Move);
    REQUIRE(r.frame());
    r.checkSurface("the pan's drag, back in the first page");
    CHECK(r.surface.fulls == r.surface.presents);
    CHECK(r.surface.shown == 0); // nothing was ever presented by its damage
}

TEST_CASE("gui frame: only the back buffer of the present before is drawn into by its damage", "[app][gui][damage]")
{
    // The buffers come as they are free, as the Wayland surface hands them out: the same one again shows the
    // previous frame (a partial frame lands right on it), another one a frame from before that (it takes the whole
    // frame, the letterbox with it).
    Rig r(kW, kH, 5);
    r.settle();
    r.checkSurface("the screen has settled");
    r.surface.pages.emplace_back(static_cast<std::size_t>(kW) * static_cast<std::size_t>(kH), 0u);
    r.surface.order = {0, 1, 1, 0};
    long presents = r.surface.presents;
    long fulls = r.surface.fulls;
    r.touch(400, 304, Kind::Down);
    (void) r.frame();
    // The buffer of the present before: by its damage.
    r.touch(400, 288, Kind::Move);
    REQUIRE(r.frame());
    r.checkSurface("the pan, in the buffer shown last");
    CHECK(r.surface.presents == ++presents);
    CHECK(r.surface.fulls == fulls);
    CHECK_FALSE(r.surface.damage.empty());
    // Another buffer: in full.
    r.touch(400, 272, Kind::Move);
    REQUIRE(r.frame());
    r.checkSurface("the pan, in a buffer not shown for long");
    CHECK(r.surface.presents == ++presents);
    CHECK(r.surface.fulls == ++fulls);
    CHECK(r.surface.damage.empty());
    // The same buffer again as the present before: by its damage again.
    r.touch(400, 256, Kind::Move);
    REQUIRE(r.frame());
    r.checkSurface("the pan, in the buffer of the present before");
    CHECK(r.surface.presents == ++presents);
    CHECK(r.surface.fulls == fulls);
    CHECK_FALSE(r.surface.damage.empty());
    // And back into the first one, which shows the first pan frame: in full.
    r.touch(400, 240, Kind::Move);
    REQUIRE(r.frame());
    r.checkSurface("the pan, back in the first buffer");
    CHECK(r.surface.presents == ++presents);
    CHECK(r.surface.fulls == ++fulls);
    CHECK(r.surface.damage.empty());
}
