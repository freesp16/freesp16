// The THEME skins on whole frames (gui/theme/Skin.h, resources/design/app-tokens.json): UTILITY › DISPLAY › THEME
// offers SP-16 CLASSIC beside DARK and LIGHT, previews it while the encoder turns and keeps it when pushed; the pads, a
// TRACK MENU and a popup are drawn with the skin's tokens and its geometry. The checks read the frame's commands (which
// colour, where).
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/utility/SettingsList.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <string>

namespace
{
using Kind = hal::ControlEvent::Kind;
using gui::DrawCmd;
using gui::theme::Skin;
namespace L = gui::layout;

void send(snapshot::ShellFixture& fx, Kind kind, hal::Control c, int value = 0)
{
    hal::ControlEvent e;
    e.kind = kind;
    e.control = c;
    e.value = static_cast<std::int16_t>(value);
    fx.shell->dispatch(e, fx.now);
    fx.settle();
}
void press(snapshot::ShellFixture& fx, hal::Control c)
{
    send(fx, Kind::Press, c);
    send(fx, Kind::Release, c);
}

bool same(const gui::RectF& a, const gui::RectF& b)
{
    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}
bool hasFill(const gui::DrawList& dl, gui::RectF r, std::uint32_t argb)
{
    const auto c = dl.commands();
    return std::any_of(c.begin(), c.end(), [&](const DrawCmd& d)
                       { return d.op == DrawCmd::Op::Fill && d.argb == argb && same(d.rect, r); });
}
bool hasFillColour(const gui::DrawList& dl, std::uint32_t argb)
{
    const auto c = dl.commands();
    return std::any_of(c.begin(), c.end(),
                       [&](const DrawCmd& d) { return d.op == DrawCmd::Op::Fill && d.argb == argb; });
}
const DrawCmd* textCmd(const gui::DrawList& dl, std::string_view text)
{
    for (const auto& d : dl.commands())
        if (d.op == DrawCmd::Op::Text && dl.textOf(d) == text)
            return &d;
    return nullptr;
}
// The pad tiles of the SP-16 Classic grid (track 1 bottom left).
constexpr gui::RectF classicPad(int track)
{
    return {29.0f + 282 * static_cast<float>((track - 1) % 4), 173.0f + 112 * static_cast<float>(3 - (track - 1) / 4),
            272, 102};
}
} // namespace

TEST_CASE("snapshot.theme: THEME offers SP-16 CLASSIC, previews it and keeps it when pushed", "[snapshot][theme]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx; // nothing saved: DARK, the setting's default
    REQUIRE(fx.shell->open("utility.display"));
    fx.settle();
    snapshot::TableSource values;
    const auto labels = gui::screens::utility::rowLabels("utility.display", values, nullptr);
    REQUIRE_FALSE(labels.empty());
    REQUIRE(labels.front() == "THEME"); // the first row: the list's focus on entry
    REQUIRE(fx.shell->state().skin == Skin::Dark);
    CHECK(textCmd(fx.dl, "DARK") != nullptr);

    press(fx, hal::Control::SelectorPush);           // edit THEME
    send(fx, Kind::Turn, hal::Control::Selector, 2); // DARK → LIGHT → SP-16 CLASSIC, live
    CHECK(fx.shell->state().skin == Skin::Classic);
    press(fx, hal::Control::SelectorPush); // commit
    CHECK(fx.values.get("ui.theme", 0) == 2);
    REQUIRE(fx.shell->state().skin == Skin::Classic);
    const auto& dl = fx.settle();
    CHECK(textCmd(dl, "SP-16 CLASSIC") != nullptr); // the row shows the choice
    REQUIRE_FALSE(dl.commands().empty());
    CHECK(dl.commands()[0].argb == gui::tokens::classic.bg);
    CHECK(hasFill(dl, L::statusRow, gui::tokens::classic.surface1));

    // BACK cancels a preview: the saved choice stays.
    press(fx, hal::Control::SelectorPush);
    send(fx, Kind::Turn, hal::Control::Selector, -1); // LIGHT, live
    CHECK(fx.shell->state().skin == Skin::Light);
    press(fx, hal::Control::Back);
    CHECK(fx.values.get("ui.theme", 0) == 2);
    CHECK(fx.shell->state().skin == Skin::Classic);

    press(fx, hal::Control::SelectorPush);
    send(fx, Kind::Turn, hal::Control::Selector, -2); // back to DARK
    press(fx, hal::Control::SelectorPush);
    CHECK(fx.values.get("ui.theme", 0) == 0);
    CHECK(fx.shell->state().skin == Skin::Dark);
    CHECK(fx.settle().commands()[0].argb == gui::tokens::dark.bg);
}

TEST_CASE("snapshot.theme: a saved SP-16 CLASSIC is drawn from the start", "[snapshot][theme]")
{
    snapshot::ShellFixture fx;
    fx.values.set("ui.theme", 0, 2);
    // A shell made over these values (the app's start): the saved choice, not the default.
    gui::ShellConfig cfg;
    cfg.screens = &fx.screens;
    cfg.bodies = &fx.bodies;
    cfg.popups = &fx.popups;
    cfg.values = &fx.values;
    cfg.measure = &snapshot::measure;
    gui::Shell shell(std::move(cfg));
    CHECK(shell.state().skin == Skin::Classic);
}

TEST_CASE("snapshot.theme: SP-16 CLASSIC draws the pads on the stock layout with saturated track strips",
          "[snapshot][theme]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().skin = Skin::Classic;
    fx.shell->selectTrack(1);
    REQUIRE(fx.shell->open("trackSetting")); // TRACK SETTING's pads
    const auto& dl = fx.settle();
    const auto& p = gui::tokens::classic;
    // The header's PROJECT/BACK key and the pads in the stock display's places, square-ish (radius 2).
    const auto cmds = dl.commands();
    const auto pad = classicPad(1);
    CHECK(std::any_of(cmds.begin(), cmds.end(), [&](const DrawCmd& d)
                      { return d.op == DrawCmd::Op::Fill && same(d.rect, {29, 58, 113, 78}) && d.radius == 2; }));
    CHECK(std::any_of(cmds.begin(), cmds.end(), [&](const DrawCmd& d)
                      { return d.op == DrawCmd::Op::Fill && same(d.rect, pad) && d.radius == 2; }));
    // Track 1's number strip in the saturated red; track 2's colour strip in its orange.
    CHECK(hasFill(dl, {pad.x + 12, pad.y + 14, 30, 28}, 0xFFF04A3Au));
    CHECK(hasFillColour(dl, 0xFFF2672Bu));
    // The stock cursor on the selected pad: a text-1 frame inside it (top edge 3 lpx).
    CHECK(hasFill(dl, {pad.x + 1, pad.y + 1, pad.w - 2, 3}, p.text1));
    CHECK_FALSE(hasFill(dl, L::trackTile(1), p.surface2)); // not the token grid
}

TEST_CASE("snapshot.theme: SP-16 CLASSIC's header keys answer touch where they are drawn", "[snapshot][theme]")
{
    // Canvas (1150, 100): the Classic header's UTILITY key (the fourth menu key, 806 + 3 × 114 … + 104), the token
    // header's ARRANGER key (1048 … 1152).
    const auto tap = [](snapshot::ShellFixture& fx, float x, float y)
    {
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        e.value = gui::touch::kDown;
        fx.shell->dispatch(e, fx.now);
        e.value = gui::touch::kUp;
        fx.shell->dispatch(e, fx.now);
        fx.settle();
        return std::string(fx.shell->current().id);
    };
    {
        snapshot::ShellFixture fx;
        fx.shell->state().skin = Skin::Classic;
        REQUIRE(fx.shell->current().id == "home");
        CHECK(tap(fx, 1150, 100) == "utility");
    }
    snapshot::ShellFixture fx; // DARK: the token header
    REQUIRE(fx.shell->current().id == "home");
    CHECK(tap(fx, 1150, 100) == "arranger");
}

TEST_CASE("snapshot.theme: SP-16 CLASSIC draws the TRACK MENU and a popup with its square faces", "[snapshot][theme]")
{
    const auto& p = gui::tokens::classic;
    {
        snapshot::ShellFixture fx;
        fx.shell->state().skin = Skin::Classic;
        REQUIRE(fx.shell->open("track.menu"));
        const auto& dl = fx.settle();
        const gui::RectF frame{16, 152, 1248, 456};
        const auto cmds = dl.commands();
        CHECK(std::any_of(
            cmds.begin(), cmds.end(), [&](const DrawCmd& d)
            { return d.op == DrawCmd::Op::Fill && same(d.rect, frame) && d.argb == p.bg && d.radius == 2; }));
        CHECK(std::any_of(cmds.begin(), cmds.end(), [&](const DrawCmd& d)
                          { return d.op == DrawCmd::Op::Stroke && same(d.rect, frame) && d.argb == 0xFFF04A3Au; }));
    }
    snapshot::ShellFixture fx;
    fx.shell->state().skin = Skin::Classic;
    REQUIRE(fx.shell->open("bpmQuantize"));
    const auto& dl = fx.settle();
    CHECK(hasFill(dl, L::canvas, p.overlay));
    CHECK(hasFill(dl, L::modalPanel, p.surface1)); // the panel: a key face, no drop shadow
    CHECK(hasFill(dl, {L::modalPanel.x, L::modalPanel.y, L::modalPanel.w, L::modalTitleH}, p.accentWeak)); // title band
    // BPM/QUANTIZE centres its title over the band in the band's own colour (no darker patch).
    CHECK(hasFill(dl, {L::modalPanel.x + 12, L::modalPanel.y + 8, 360, 40}, p.accentWeak));
    const auto cmds = dl.commands();
    CHECK(std::none_of(
        cmds.begin(), cmds.end(), [&](const DrawCmd& d)
        { return d.op == DrawCmd::Op::Fill && d.argb == gui::theme::withOpacity(gui::tokens::elevation2Shadow, 1); }));
}
