// The THEME choice (UTILITY › DISPLAY › THEME, UID-051) as the shell keeps it: which palette the frame is drawn in.
// The preference stores the option's index, so a skin's value is its place in THEME's list
// (gui/screens/utility/SettingsColumns.cpp kTheme); the first two are the spec's DARK and LIGHT.
#pragma once

#include <cmath>
#include <cstdint>

namespace gui::theme
{
enum class Skin : std::uint8_t
{
    Dark,
    Light,
};

// The skin of a saved THEME value; an unknown value is DARK.
inline Skin skinFromPreference(float value) noexcept
{
    switch (static_cast<int>(std::lround(value)))
    {
    case 1:
        return Skin::Light;
    default:
        return Skin::Dark;
    }
}
} // namespace gui::theme
