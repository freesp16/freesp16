// The THEME skins (gui/theme/Skin.h, Theme.h, resources/design/app-tokens.json): the saved value → skin → palette
// mapping, THEME's choices, the SP-16 Classic palette and track colours, and the Classic header's two glyphs.
#include "gui/render/DrawList.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/theme/Glyphs.h"
#include "gui/theme/Theme.h"

#include <catch_amalgamated.hpp>

#include <string_view>

using gui::theme::Skin;
namespace tk = gui::tokens;

TEST_CASE("theme.skins: a saved THEME value names its skin and palette; an unknown one is DARK", "[ui][theme]")
{
    using gui::theme::palette;
    using gui::theme::skinFromPreference;
    CHECK(skinFromPreference(0) == Skin::Dark);
    CHECK(skinFromPreference(1) == Skin::Light);
    CHECK(skinFromPreference(0.6f) == Skin::Light); // the nearest option
    CHECK(skinFromPreference(2) == Skin::Classic);
    CHECK(skinFromPreference(9) == Skin::Dark);
    CHECK(skinFromPreference(-1) == Skin::Dark);
    CHECK(&palette(Skin::Dark) == &tk::dark);
    CHECK(&palette(Skin::Light) == &tk::light);
    CHECK(&palette(Skin::Classic) == &tk::classic);
    CHECK(&palette(true) == &tk::dark); // the spec's dark / light choice is unchanged
    CHECK(&palette(false) == &tk::light);
    // The palettes' geometry: the spec's are the token look, SP-16 CLASSIC is the Classic geometry.
    CHECK_FALSE(tk::dark.classic);
    CHECK_FALSE(tk::light.classic);
    CHECK(tk::classic.classic);
    CHECK(tk::classic.bg == 0xFF080B0Du); // app-tokens.json color.classic
    CHECK(tk::classic.accent == 0xFF52B7FFu);
}

TEST_CASE("theme.skins: THEME offers DARK, LIGHT and SP-16 CLASSIC, DARK by default", "[ui][theme]")
{
    const auto* theme = gui::screens::utility::findSetting("ui.theme");
    REQUIRE(theme != nullptr);
    CHECK(theme->defaultValue == 0);
    CHECK(theme->column.minValue == 0);
    CHECK(theme->column.maxValue == 2);
    char buf[32];
    const auto label = [&](float v)
    {
        const int n = theme->column.formatValue(v, buf, sizeof buf);
        return std::string_view(buf, static_cast<std::size_t>(n > 0 ? n : 0));
    };
    CHECK(label(0) == "DARK");
    CHECK(label(1) == "LIGHT");
    CHECK(label(2) == "SP-16 CLASSIC");
    CHECK(gui::theme::skinFromPreference(theme->defaultValue) == Skin::Dark);
}

TEST_CASE("theme.skins: SP-16 CLASSIC has its own track strips; the spec's palettes keep the tokens", "[ui][theme]")
{
    using gui::theme::trackColour;
    for (int t = 1; t <= 16; ++t)
    {
        CHECK(trackColour(tk::dark, t) == trackColour(t));
        CHECK(trackColour(tk::light, t, true) == trackColour(t, true));
        CHECK(trackColour(tk::classic, t) != trackColour(t));
    }
    CHECK(trackColour(tk::classic, 1) == 0xFFF04A3Au);
    CHECK(trackColour(tk::classic, 2) == 0xFFF2672Bu);
    CHECK(trackColour(tk::classic, 16) == 0xFFF33E75u);
    CHECK(trackColour(tk::classic, 1, true) == 0xFF78251Du);                    // dim: half brightness
    CHECK(trackColour(gui::theme::faded(tk::classic, 0.5f), 1) >> 24 == 0x80u); // fades with the screen
}

TEST_CASE("theme.skins: the Classic header's note on a staff and gear stay in their keys", "[ui][theme]")
{
    for (const auto kind : {gui::glyph::Kind::Score, gui::glyph::Kind::Gear})
    {
        gui::DrawList dl;
        gui::glyph::draw(dl, kind, 100, 50, 34, 0xFFE1E8EDu);
        REQUIRE(dl.commands().size() > 8);
        for (const auto& c : dl.commands())
        {
            // The staff runs 4 lpx past the 34 lpx grid on either side; everything else stays inside it.
            CHECK(c.rect.x >= 100 - 4.5f);
            CHECK(c.rect.right() <= 134 + 4.5f);
            CHECK(c.rect.y >= 50);
            CHECK(c.rect.bottom() <= 84);
        }
    }
}
