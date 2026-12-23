#pragma once

#include <QColor>
#include <QFont>

namespace openspeak::app {

/// The look of all windows. Stored as a number: new ones go to the end.
enum class Theme {
    Native,  ///< Whatever the system and Qt choose.
    Black,
    NightBlue,
    TealDark,
    TealLight,
};

/// Takes effect at once, also in open windows. `system` is the font Qt started with, and
/// `textPercent` what the user wants of its size. Returns whether the theme is another one now.
bool applyTheme(Theme theme, const QFont& system, int textPercent = 100);
Theme currentTheme();
/// Of our own name among those of others.
QColor ownColor();
/// Whether the controls are those of the system. Otherwise widgets arrange themselves for the
/// style sheet, when QEvent::PaletteChange tells them.
inline bool nativeLook() { return currentTheme() == Theme::Native; }

}  // namespace openspeak::app
