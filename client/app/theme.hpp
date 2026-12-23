#pragma once

#include <QColor>
#include <QFont>

namespace openspeak::app {

/// The look of all windows. Stored as a number: new ones go to the end.
enum class Theme {
    System,  ///< The colors of the system, light or dark.
    Black,
    NightBlue,
    TealDark,
    TealLight,
};

/// Takes effect at once, also in open windows. The themes differ in their colors only. `system` is
/// the font Qt started with, and `textPercent` what the user wants of its size. Returns whether the
/// theme is another one now.
bool applyTheme(Theme theme, const QFont& system, int textPercent = 100);
/// To be called when the system may have other colors now, which only matters to Theme::System.
void followSystem();
/// Of our own name among those of others.
QColor ownColor();

}  // namespace openspeak::app
