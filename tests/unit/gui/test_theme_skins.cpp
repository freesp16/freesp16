// The THEME skins (gui/theme/Skin.h, Theme.h): the saved value → skin → palette mapping.
#include "gui/theme/Theme.h"

#include <catch_amalgamated.hpp>

using gui::theme::Skin;
namespace tk = gui::tokens;

TEST_CASE("theme.skins: a saved THEME value names its skin and palette; an unknown one is DARK", "[ui][theme]")
{
    using gui::theme::palette;
    using gui::theme::skinFromPreference;
    CHECK(skinFromPreference(0) == Skin::Dark);
    CHECK(skinFromPreference(1) == Skin::Light);
    CHECK(skinFromPreference(0.6f) == Skin::Light); // the nearest option
    CHECK(skinFromPreference(9) == Skin::Dark);
    CHECK(skinFromPreference(-1) == Skin::Dark);
    CHECK(&palette(Skin::Dark) == &tk::dark);
    CHECK(&palette(Skin::Light) == &tk::light);
    CHECK(&palette(true) == &tk::dark); // the spec's dark / light choice is unchanged
    CHECK(&palette(false) == &tk::light);
}
