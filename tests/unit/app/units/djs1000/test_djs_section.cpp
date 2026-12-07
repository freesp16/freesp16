// The DJS-1000's DJ section in the app (app/DjsSection): its keys reach the settings, the screens and its lamps; the
// SP-16's controls pass on to the surface.
#include "app/units/djs1000/DjsSection.h"
#include "app/GuiHost.h"
#include "app/SettingsValues.h"

#include "deck/boards/djs1000/Board.h"
#include "edit/CommandBus.h"
#include "model/Project.h"
#include "gui/core/Shell.h"
#include "surface/LampRules.h"
#include "surface/ShellPort.h"

#include <catch_amalgamated.hpp>

namespace Control = djs1000::Control;
using Kind = hal::ControlEvent::Kind;

namespace
{
struct FakePort final : surface::ShellPort
{
    bool sampling = false;
    int opens = 0;
    void forward(const hal::ControlEvent&, double) override {}
    int selectedTrack() const override { return 0; }
    void selectTrack(int) override {}
    core::BarSelection selection;
    core::BarSelection& barSelection() override { return selection; }
    bool showing(surface::Destination d) const override { return d == surface::Destination::LiveSampling && sampling; }
    void open(surface::Destination d) override
    {
        ++opens;
        sampling = d == surface::Destination::LiveSampling;
    }
    void back() override {}
};

struct Rig
{
    edit::CommandBus bus;
    app::SettingsValues settings;
    app::GuiHost gui {bus, nullptr, "", {}, context()};
    FakePort port;
    app::DjsSection djs {gui.shell(), port, nullptr, &settings};

    app::AppContext context()
    {
        app::AppContext c;
        c.settings = &settings;
        return c;
    }
    bool ev(Kind k, hal::Control c, int v = 0)
    {
        hal::ControlEvent e;
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(v);
        return djs.control(e);
    }
    surface::LampMode lamp(hal::Control c) const
    {
        surface::LampFrame f;
        djs.lamps(f);
        return f[c].mode;
    }
};
} // namespace

TEST_CASE("DJS section: SYNC follows a clock for the session, MASTER sends the clock")
{
    Rig r;
    CHECK(r.lamp(Control::Sync) == surface::LampMode::Off);
    CHECK(r.ev(Kind::Press, Control::Sync));
    CHECK(r.settings.get("midi.syncSource", 0) == 1.0f); // MIDI CLOCK by default
    CHECK(r.settings.inSession("midi.syncSource"));
    CHECK(r.lamp(Control::Sync) == surface::LampMode::On);
    CHECK(r.ev(Kind::Release, Control::Sync));
    r.ev(Kind::Press, Control::Sync);
    CHECK(r.settings.get("midi.syncSource", 0) == 0.0f);
    CHECK(r.lamp(Control::Sync) == surface::LampMode::Off);
    // The source UTILITY last chose comes back.
    r.settings.set("midi.syncSource", 0, 2); // PRO DJ LINK
    r.ev(Kind::Press, Control::Sync);
    CHECK(r.settings.get("midi.syncSource", 0) == 0.0f);
    r.ev(Kind::Press, Control::Sync);
    CHECK(r.settings.get("midi.syncSource", 0) == 2.0f);

    const float clock = r.settings.get("midi.out.clock", 0);
    r.ev(Kind::Press, Control::Master);
    CHECK(r.settings.get("midi.out.clock", 0) == (clock >= 0.5f ? 0.0f : 1.0f));
    CHECK(r.lamp(Control::Master) == (clock >= 0.5f ? surface::LampMode::Off : surface::LampMode::On));
    r.ev(Kind::Press, Control::Master);
    CHECK(r.settings.get("midi.out.clock", 0) == clock);
}

TEST_CASE("DJS section: LIVE SAMPLING, TEMPO RESET, FX; the SP-16's controls pass")
{
    Rig r;
    r.ev(Kind::Press, Control::LiveSampling);
    CHECK(r.port.sampling);
    CHECK(r.lamp(Control::LiveSampling) == surface::LampMode::On);
    r.ev(Kind::Press, Control::LiveSampling); // already there: stays
    CHECK(r.port.opens == 1);

    CHECK(r.lamp(Control::TempoReset) == surface::LampMode::Off);
    r.ev(Kind::Press, Control::TempoReset);
    CHECK(r.djs.tempo().reset());
    CHECK(r.lamp(Control::TempoReset) == surface::LampMode::On);
    r.ev(Kind::Press, Control::TempoRange);
    CHECK(r.djs.tempo().rangePercent() == 10);
    CHECK(r.ev(Kind::Value, Control::TempoFader, 1023)); // no engine: nothing posted, still taken

    // FX with no MASTER effect: its page; FX ON then too.
    r.ev(Kind::Press, Control::FxSelect);
    CHECK(r.gui.shell().current().id == "mixer.busFx");
    CHECK(r.lamp(Control::FxOn) == surface::LampMode::Off);
    CHECK(r.ev(Kind::Value, Control::FxLevel, 512));

    CHECK(r.ev(Kind::Press, Control::PadModeHotSlice)); // unassigned, taken
    CHECK(r.ev(Kind::Value, Control::PhonesLevel, 800)); // the platform's
    CHECK_FALSE(r.ev(Kind::Press, Control::Play));
    CHECK_FALSE(r.ev(Kind::Press, Control::Pad1));
}
