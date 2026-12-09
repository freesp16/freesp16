// The physical UI in the application: GuiHost::control → app::SurfaceHost → surface::InputRouter, with the real GUI
// shell and its screens. The chords open the real screens (with their breadcrumb parent), the capture masks hand the
// screens their keys, and the status row follows REC and the MUTE key.
#include "app/GuiHost.h"
#include "app/SurfaceHost.h"

#include "deck/boards/sp16/Controls.h"
#include "edit/CommandBus.h"
#include "gui/core/Shell.h"
#include "gui/core/TouchStripView.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <string_view>
#include <vector>

using hal::Control;
using Kind = hal::ControlEvent::Kind;

namespace
{
struct Rig
{
    edit::CommandBus bus;
    app::GuiHost gui {bus, nullptr, ""};
    double now = 1000.0;
    void ev(Kind k, Control c, int v = 100)
    {
        hal::ControlEvent e;
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(v);
        e.source = hal::kSourceKeyboard;
        gui.control(e, now);
        now += 10;
    }
    void tap(Control c)
    {
        ev(Kind::Press, c);
        ev(Kind::Release, c, 0);
    }
    void shiftTap(Control c)
    {
        ev(Kind::Press, sp16::Control::Shift);
        tap(c);
        ev(Kind::Release, sp16::Control::Shift, 0);
    }
    std::string_view screen() { return gui.shell().current().id; }
    bool frame() { return gui.surface().frame(now, nullptr); }
};
} // namespace

TEST_CASE("surface in the app: chords open the screens, BACK returns to their parent")
{
    Rig r;
    r.frame();
    CHECK(r.screen() == "home");
    r.shiftTap(sp16::Control::Scene);
    CHECK(r.screen() == "sceneManager");
    r.shiftTap(sp16::Control::Scene);
    CHECK(r.screen() == "home");
    r.shiftTap(sp16::Control::PadModeTrack);
    CHECK(r.screen() == "sampling.live");
    r.tap(sp16::Control::Back);
    CHECK(r.screen() == "track.menu");
    r.tap(sp16::Control::Home);
    r.tap(sp16::Control::PadModeScale);
    r.shiftTap(sp16::Control::PadModeScale);
    CHECK(r.screen() == "track.playback.setScale");
    r.tap(sp16::Control::Back);
    CHECK(r.screen() == "track.playback");
}

TEST_CASE("surface in the app: pads select and mute, REC and the MUTE key reach the status row")
{
    Rig r;
    r.tap(sp16::Control::Pad4);
    CHECK(r.gui.shell().state().selectedTrack == 4);
    r.tap(sp16::Control::PadModeMute);
    r.tap(sp16::Control::Pad2);
    CHECK(r.bus.project().scenes[0].tracks[1].mute);
    CHECK(r.frame()); // input since the last frame: GuiHost draws
    CHECK_FALSE(r.frame());
    CHECK(r.gui.shell().state().padMuteView == gui::UiState::PadMuteView::Mute);
    r.tap(sp16::Control::Rec);
    r.frame();
    CHECK(r.gui.shell().state().recArmed);
}

TEST_CASE("surface in the app: UTILITY's MUTE LED BRIGHTNESS lights a muted pad at its level")
{
    Rig r;
    r.tap(sp16::Control::PadModeMute);
    r.tap(sp16::Control::Pad2); // mute track 2
    r.frame();
    const auto pad2 = [&r] {
        surface::LampFrame f;
        r.gui.surface().router().lamps(f, {}, r.now);
        return f[sp16::Control::Pad2];
    };
    CHECK(r.gui.surface().router().options().mutedPadLevel == 0); // OFF by default: the muted pad is dark
    CHECK(pad2().mode == surface::LampMode::Off);
    auto& values = r.gui.shell().values();
    REQUIRE(values.spec("lamps.mutedBrightness") != nullptr);
    values.set("lamps.mutedBrightness", 0, 3); // MEDIUM
    r.now += 1000;                             // the settings are read every 250 ms
    r.frame();
    CHECK(r.gui.surface().router().options().mutedPadLevel == surface::mutedPadLevel(3));
    CHECK(pad2().mode == surface::LampMode::Level);
    CHECK(pad2().level == surface::mutedPadLevel(3));
    values.set("lamps.mutedBrightness", 0, 0);
    r.now += 1000;
    r.frame();
    CHECK(pad2().mode == surface::LampMode::Off);
}

TEST_CASE("surface in the app: SEQUENCE takes the step keys; HOME's step keys enter triggers")
{
    Rig r;
    r.tap(sp16::Control::Step3); // HOME: step entry on the selected track 1
    CHECK(r.bus.project().scenes[0].patterns[0].cells[0][2].trig == model::Trig::Full);
    r.gui.shell().open("track.sequence");
    CHECK(r.screen() == "track.sequence");
    r.tap(sp16::Control::Step3); // the screen's step editor, not the surface's
    CHECK(r.bus.project().scenes[0].patterns[0].cells[0][2].trig == model::Trig::Full);
}

TEST_CASE("surface in the app: the mute latch's MUTE + TRACK gesture shows MUTE LATCH in the status row")
{
    Rig r;
    using View = gui::UiState::PadMuteView;
    r.ev(Kind::Press, sp16::Control::PadModeMute);
    r.ev(Kind::Press, sp16::Control::PadModeTrack);
    r.frame();
    CHECK(r.gui.shell().state().padMuteView == View::Latch);
    r.tap(sp16::Control::Pad6);
    r.ev(Kind::Release, sp16::Control::PadModeTrack, 0);
    r.ev(Kind::Release, sp16::Control::PadModeMute, 0);
    r.frame();
    CHECK(r.bus.project().scenes[0].tracks[5].mute); // no engine: at once
    CHECK(r.gui.shell().state().padMuteView == View::None);
}

TEST_CASE("surface in the app: a pad under the held MUTE key mutes by default, solo with HOLD MUTE + PAD set")
{
    Rig r;
    using View = gui::UiState::PadMuteView;
    const auto& tracks = r.bus.project().scenes[0].tracks;
    const auto mode = [&r] { return r.gui.surface().router().pads().mode(); };
    CHECK_FALSE(r.gui.surface().router().options().holdMuteSolo); // HOLD MUTE + PAD: OFF by default
    r.tap(sp16::Control::PadModeSlice);
    REQUIRE(mode() == domain::PadMode::Slice);
    r.ev(Kind::Press, sp16::Control::PadModeMute);
    r.tap(sp16::Control::Pad4);
    r.tap(sp16::Control::Pad9);
    r.frame();
    CHECK(tracks[3].mute);
    CHECK(tracks[8].mute);
    CHECK_FALSE(tracks[3].solo);
    CHECK(r.gui.shell().state().padMuteView == View::Mute);
    r.ev(Kind::Release, sp16::Control::PadModeMute, 0);
    r.frame();
    CHECK(r.gui.shell().state().padMuteView == View::None);
    CHECK(mode() == domain::PadMode::Slice); // the mode the press found

    auto& values = r.gui.shell().values();
    REQUIRE(values.spec("pads.muteHold") != nullptr);
    values.set("pads.muteHold", 0, 1); // SOLO
    r.now += 1000;                     // the settings are read every 250 ms
    r.frame();
    CHECK(r.gui.surface().router().options().holdMuteSolo);
    r.ev(Kind::Press, sp16::Control::PadModeMute);
    r.tap(sp16::Control::Pad9);
    r.frame();
    CHECK(tracks[8].solo);
    CHECK(tracks[8].mute); // the mute set above is not touched: a solo gesture
    CHECK(r.gui.shell().state().padMuteView == View::Solo);
    r.tap(sp16::Control::Pad9); // again under the held key: the solo off
    CHECK_FALSE(tracks[8].solo);
    r.ev(Kind::Release, sp16::Control::PadModeMute, 0);
    r.frame();
    CHECK(r.gui.shell().state().padMuteView == View::None);
    CHECK(mode() == domain::PadMode::Slice);

    values.set("pads.muteHold", 0, 0);
    r.now += 1000;
    r.frame();
    CHECK_FALSE(r.gui.surface().router().options().holdMuteSolo);
}

TEST_CASE("surface in the app: the touch strip's USER 2 mode is XY FX's STRIP, set from the screen and by the MODE key")
{
    Rig r;
    const auto& perf = r.gui.surface().performer();
    const auto mode = [&perf] { return perf.stripMode(); };
    auto& values = r.gui.shell().values();
    const auto owners = [&r] {
        const auto* v = static_cast<const gui::TouchStripView*>(r.gui.router().view(gui::kTouchStripView));
        REQUIRE(v != nullptr);
        return std::vector<std::string_view>(v->owners.begin(), v->owners.begin() + v->count);
    };
    REQUIRE(values.spec("xy.strip") != nullptr);
    CHECK(mode() == 0); // PITCH (RIB-001): the ribbon alone has the strip
    CHECK(values.get("xy.strip", 0) == 0.0f);
    CHECK(owners().empty());

    for (int k = 0; k < 3; ++k)
        r.tap(sp16::Control::StripMode);
    CHECK(mode() == 3); // PITCH → REPEAT → USER 1 → USER 2
    CHECK(values.get("xy.strip", 0) == 1.0f); // what the XY FX screen shows
    CHECK(owners() == std::vector<std::string_view> {"XY FX"});

    values.set("xy.strip", 0, 0.0f); // OFF: PITCH, the MODE key's next after USER 2
    CHECK(mode() == 0);
    CHECK(values.get("xy.strip", 0) == 0.0f);
    CHECK(owners().empty());
    values.set("xy.strip", 0, 1.0f); // XY: USER 2
    CHECK(mode() == 3);
    CHECK(owners() == std::vector<std::string_view> {"XY FX"});
    r.tap(sp16::Control::StripMode); // the key goes on from there: USER 2 → PITCH
    CHECK(mode() == 0);
    CHECK(values.get("xy.strip", 0) == 0.0f);
    CHECK(owners().empty());
}

TEST_CASE("surface in the app: SET SLICE — the pads are the editor's slices in every pad mode, a hit reports its pad")
{
    Rig r;
    const auto& pads = r.gui.surface().router().pads();
    const auto& st = r.gui.shell().state();
    CHECK(st.slicePad == -1); // no pad played a slice yet
    r.gui.shell().open("track.playback.setSlice"); // HOME › TRACK MENU › PLAYBACK › SET SLICE: the screen's own way in
    CHECK(r.screen() == "track.playback.setSlice");
    CHECK(pads.mode() == domain::PadMode::Play);       // the keys say PLAY …
    CHECK(pads.effective() == domain::PadMode::Slice); // … the pads are the selected track's slices
    r.tap(sp16::Control::Pad7);
    CHECK(st.slicePad == 6);
    CHECK(st.slicePadHits == 1);
    CHECK(st.selectedTrack == 1); // the pad selected no track
    CHECK(r.frame());             // input since the last frame: the screen draws, and selects its slice
    surface::LampFrame f;
    r.gui.surface().router().lamps(f, {}, r.now);
    CHECK(f[sp16::Control::Pad1].mode == surface::LampMode::Dim); // SLICE's look, PLAY's keys

    r.tap(sp16::Control::PadModeMute); // the keys keep their mode (MUTE latched) …
    REQUIRE(pads.mode() == domain::PadMode::Mute);
    r.tap(sp16::Control::Pad2);
    CHECK_FALSE(r.bus.project().scenes[0].tracks[1].mute); // … the pad is a slice all the same, nothing is muted
    CHECK(st.slicePad == 1);
    CHECK(st.slicePadHits == 2);
    CHECK(st.selectedTrack == 1);
    r.tap(sp16::Control::PadModeMute); // off: PLAY

    r.tap(sp16::Control::Back);
    CHECK(r.screen() == "track.playback");
    CHECK(pads.effective() == domain::PadMode::Play); // the pads are the keys' again
    r.tap(sp16::Control::Pad4);
    CHECK(st.selectedTrack == 4); // PLAY: pad n selects track n
    CHECK(st.slicePad == 1);      // and reports no slice
    CHECK(st.slicePadHits == 2);
}
