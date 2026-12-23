#include "app/theme.hpp"

#include <QApplication>
#include <QPalette>
#include <QStyle>
#include <QStyleHints>
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
#include <QAccessibilityHints>
#endif

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

#include "app/icons.hpp"

namespace openspeak::app {
namespace {

struct Colors {
    QColor window, base, line, edge, text, quiet, accent, onAccent;
    QColor selected;  ///< Behind the own channel and what is chosen; weaker under the mouse.
    QColor warning;   ///< Behind what is turned off.
    QColor own;       ///< Of our own name in the chat.
};

/// `part` of the way from `a` to `b`.
QColor mix(const QColor& a, const QColor& b, double part) {
    const auto at = [part](int from, int to) { return static_cast<int>(std::lround(from + (to - from) * part)); };
    return {at(a.red(), b.red()), at(a.green(), b.green()), at(a.blue(), b.blue())};
}

/// How well one can be read on the other, from 1 to 21, as the rules for web pages count it.
double contrast(const QColor& a, const QColor& b) {
    const auto light = [](const QColor& color) {
        const auto part = [](double value) { return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4); };
        return 0.2126 * part(color.redF()) + 0.7152 * part(color.greenF()) + 0.0722 * part(color.blueF());
    };
    const double x = light(a), y = light(b);
    return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
}

/// From the palette of the application, which has to be that of the system at this moment.
Colors systemColors() {
    const auto palette = QApplication::palette();
    const auto window = palette.color(QPalette::Window), base = palette.color(QPalette::Base);
    const auto text = palette.color(QPalette::WindowText);
    // People choose it freely, but it is also the color of text here.
    auto accent = palette.color(QPalette::Accent);
    for (int step = 0; step < 10 && std::min(contrast(accent, base), contrast(accent, window)) < 4.5; ++step)
        accent = mix(accent, text, 0.15);
    const auto onAccent = contrast(Qt::white, accent) >= contrast(Qt::black, accent) ? QColor{Qt::white} : QColor{Qt::black};
    Colors colors{window, base, mix(window, text, 0.16), mix(window, text, 0.5), text, mix(window, text, 0.68),
                  accent, onAccent, mix(base, accent, 0.16), mix(base, QColor{0xe5, 0x48, 0x4d}, 0.14), accent};
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    if (QGuiApplication::styleHints()->accessibility()->contrastPreference() == Qt::ContrastPreference::HighContrast)
        colors.line = colors.edge = colors.quiet = text;
#endif
    return colors;
}

Colors colorsOf(Theme theme) {
    switch (theme) {
    case Theme::Black:
        return {0x131315, 0x1d1d1f, 0x36363a, 0x818188, 0xededee, 0xa5a5ab, 0xe2e2e6, 0x131314, 0x313135, 0x35201e,
                0xa8c7fa};  // The accent is almost the color of all other text.
    case Theme::NightBlue:
        return {0x0d1424, 0x141d31, 0x2a3754, 0x6b7da3, 0xe6ebf5, 0xa0aec8, 0x7fb0ff, 0x0a1a35, 0x1f2d4d, 0x38222d,
                0x7fb0ff};
    case Theme::TealLight:
        return {0xf4f6f6, 0xffffff, 0xd3dada, 0x7a8889, 0x182122, 0x536163, 0x17646d, 0xffffff, 0xdcebec, 0xfbe9e7,
                0x17646d};
    default:
        return {0x15191a, 0x1e2425, 0x384142, 0x74807f, 0xe8eded, 0xa6b2b2, 0x6cc5cf, 0x0c2326, 0x26393b, 0x3b2523,
                0x6cc5cf};
    }
}

QPalette paletteOf(const Colors& c) {
    QPalette palette{c.base, c.window};  // Works out the shades of borders.
    palette.setColor(QPalette::Base, c.base);
    palette.setColor(QPalette::AlternateBase, c.selected);
    palette.setColor(QPalette::Mid, c.line);
    palette.setColor(QPalette::Midlight, mix(c.window, c.text, 0.08));  // Behind channels.
    for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText, QPalette::HighlightedText})
        palette.setColor(role, c.text);
    palette.setColor(QPalette::PlaceholderText, c.quiet);
    palette.setColor(QPalette::Accent, c.accent);
    palette.setColor(QPalette::Link, c.accent);
    palette.setColor(QPalette::LinkVisited, c.accent);
    palette.setColor(QPalette::Highlight, mix(c.accent, c.base, 0.67));
    for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText, QPalette::HighlightedText})
        palette.setColor(QPalette::Disabled, role, c.quiet);
    return palette;
}

/// Sizes of text stay out of it, as they are a setting of their own.
QString sheetOf(const Colors& c) {
    auto sheet = QStringLiteral(R"(
QPushButton, openspeak--app--SettingsDialog QToolButton {
    background: @base; border: 1px solid @edge; border-radius: 8px; padding: 8px 14px; font-weight: 600; }
QPushButton:hover, openspeak--app--SettingsDialog QToolButton:hover { background: @chosen; }
QPushButton:pressed { background: @line; }
QPushButton:focus { border-color: @accent; }
QPushButton:disabled { color: @quiet; border-color: @line; }
QPushButton:default, QPushButton#submit { color: @inverse; background: @accent; border-color: @accent; }
QPushButton:default:hover, QPushButton#submit:hover { border-color: @text; }
QPushButton:default:disabled { color: @quiet; background: transparent; border-color: @line; }
QPushButton#submit { padding: 7px 14px; border-radius: 6px; }
QPushButton#submit:disabled { color: @quiet; background: transparent; border-color: transparent; }
QPushButton[off="true"] { color: @warn; background: @tint; border-color: @warn; }
QPushButton[quiet="true"] { background: transparent; border-color: transparent; padding: 9px 6px; }
QPushButton[quiet="true"]:hover { background: @chosen; }
QPushButton[quiet="true"]:focus { border-color: @accent; }
/* A button and the arrow that opens its menu look like one. */
QPushButton#microphone, QPushButton#sound { padding: 8px 10px; }
QPushButton[joined="true"] { border-top-right-radius: 0; border-bottom-right-radius: 0; }
QPushButton[arrow="true"] { padding: 8px 3px; border-left: none; border-top-left-radius: 0; border-bottom-left-radius: 0; }
QPushButton[arrow="true"][quiet="true"] { padding: 9px 1px; }

QLineEdit, QComboBox, QAbstractSpinBox {
    background: @base; border: 1px solid @edge; border-radius: 8px; padding: 6px 10px; }
QLineEdit:focus, QComboBox:focus, QAbstractSpinBox:focus { border-color: @accent; }
QAbstractSpinBox QLineEdit { border: none; padding: 0; background: transparent; }
/* The entries as in every other list. Those of a menu hardly show which one is under the mouse. */
QComboBox { combobox-popup: 0; }
QComboBox::drop-down { border: none; width: 26px; }
QAbstractSpinBox::up-button, QAbstractSpinBox::down-button { border: none; background: transparent; width: 22px; }
QComboBox::down-arrow, QAbstractSpinBox::down-arrow { image: url(:/icons/chevron-down.svg); width: 12px; height: 12px; }
QAbstractSpinBox::up-arrow { image: url(:/icons/chevron-up.svg); width: 12px; height: 12px; }

QListView { background: @base; border: 1px solid @line; border-radius: 10px; padding: 4px; outline: none; }
QListView::item { padding: 9px 6px; border-radius: 6px; border-left: 3px solid transparent; }
QListView::item:hover { color: @text; background: @hover; }
QListView::item:selected { color: @text; background: @chosen; border-left-color: @accent; }
QComboBox QAbstractItemView { border-radius: 0; }
QTextBrowser { background: @base; border: none; border-top: 1px solid @line; }

QTreeView#tree { background: transparent; border: none; padding: 0 7px; outline: none; selection-background-color: transparent; }
QTreeView#tree::item { padding: 6px 2px; }
QTreeView#tree::item:selected { color: @text; background: transparent; }
QSplitter::handle { background: @line; }

openspeak--app--Chat { background: @base; }
openspeak--app--Chat QTabWidget::tab-bar { left: 12px; }
openspeak--app--Chat QToolButton { border: none; border-radius: 6px; padding: 7px; }
openspeak--app--Chat QToolButton:hover { background: @chosen; }
#compose { margin: 8px 16px 14px 16px; background: @window; border: 1px solid @edge; border-radius: 9px; }
#compose QPlainTextEdit { background: transparent; border: none; padding: 0; }
#connectTitle { font-weight: 600; }
#footer { border: none; border-top: 1px solid @line; }
#connectionStatus { background: @base; border: 1px solid @line; }

QCheckBox { spacing: 8px; }
QCheckBox::indicator { width: 16px; height: 16px; background: @base; border: 1px solid @edge; border-radius: 4px; }
QCheckBox::indicator:hover, QCheckBox::indicator:focus { border-color: @accent; }
QCheckBox::indicator:checked { background: @accent; border-color: @accent; image: url(:/icons/check-@check.svg); }
QCheckBox::indicator:checked:hover, QCheckBox::indicator:checked:focus { border-color: @text; }
QCheckBox::indicator:disabled { background: transparent; border-color: @line; }
QCheckBox::indicator:checked:disabled { image: url(:/icons/check.svg); }

QTabWidget::pane { border: none; }
/* Not only for the tabs: Qt measures them with the font of the whole bar. */
QTabBar { font-weight: 600; }
QTabBar::tab {
    color: @quiet; background: transparent; border: none; border-bottom: 2px solid transparent;
    padding: 11px 12px 9px 12px; }
QTabBar::tab:hover { color: @text; }
QTabBar::tab:selected { color: @text; border-bottom-color: @accent; }

QGroupBox { border: none; margin-top: 26px; padding: 0 0 6px 0; font-weight: 600; }
QGroupBox::title { subcontrol-origin: margin; left: 0; }

QMenu { background: @base; border: 1px solid @line; padding: 5px; }
QMenu::item { padding: 7px 24px 7px 28px; border-radius: 6px; }
QMenu::item:selected { color: @text; background: @chosen; }
QMenu::item:disabled { color: @quiet; }
QMenu::indicator { width: 14px; height: 14px; left: 7px; }
QMenu::indicator:checked { image: url(:/icons/check-@mark.svg); }
QMenu::indicator:checked:disabled { image: url(:/icons/check.svg); }
QMenu::separator { height: 1px; margin: 4px; background: @line; }

QSlider::groove:horizontal { height: 4px; border-radius: 2px; background: @line; }
QSlider::sub-page:horizontal { border-radius: 2px; background: @accent; }
QSlider::handle:horizontal { width: 16px; margin: -6px 0; border-radius: 8px; background: @accent; }

QScrollBar:vertical { width: 10px; background: transparent; }
QScrollBar:horizontal { height: 10px; background: transparent; }
QScrollBar::handle { border-radius: 4px; margin: 1px; background: @line; }
QScrollBar::handle:hover { background: @edge; }
QScrollBar::handle:vertical { min-height: 28px; }
QScrollBar::handle:horizontal { min-width: 28px; }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }
)");
    for (const auto& [name, color] :
         {std::pair{"@window", c.window}, {"@base", c.base}, {"@line", c.line}, {"@edge", c.edge}, {"@text", c.text},
          {"@quiet", c.quiet}, {"@accent", c.accent}, {"@inverse", c.onAccent}, {"@chosen", c.selected},
          {"@hover", mix(c.base, c.selected, 0.67)}, {"@warn", warningColor()}, {"@tint", c.warning}})
        sheet.replace(QLatin1StringView{name}, color.name());
    sheet.replace(QLatin1StringView{"@mark"}, c.text.lightness() < 128 ? QStringLiteral("dark") : QStringLiteral("light"));
    sheet.replace(QLatin1StringView{"@check"}, c.onAccent.lightness() < 128 ? QStringLiteral("dark") : QStringLiteral("light"));
    return sheet;
}

std::optional<Theme> current;
Colors shown;
/// Windows tells its windows about new colors while they are being set.
bool busy = false;

/// Leaves out the style sheet, which has to be gone before and come last.
void color() {
    if (*current == Theme::System)
        QApplication::setPalette(QPalette{});  // That of the system.
    shown = *current == Theme::System ? systemColors() : colorsOf(*current);
    QApplication::setPalette(paletteOf(shown));
}

}  // namespace

QColor ownColor() { return current ? shown.own : QApplication::palette().color(QPalette::Accent); }

bool applyTheme(Theme theme, const QFont& system, int textPercent) {
    const bool changed = theme != current;
    // The same letters in every look: size and shape only follow the setting for text size.
    auto font = system;
    const double size = textPercent / 100.0;
    if (font.pointSizeF() > 0)
        font.setPointSizeF(font.pointSizeF() * size);
    else
        font.setPixelSize(std::max(1, static_cast<int>(font.pixelSize() * size)));
    if (!changed && font == QApplication::font())
        return false;
    current = theme;
    busy = true;
    // Also when only the font changes: what a style sheet covers keeps its font until there is a new one.
    qApp->setStyleSheet({});
    if (changed) {
        // Also colors the title bar. Before the palette, which it would replace.
        QGuiApplication::styleHints()->setColorScheme(theme == Theme::System      ? Qt::ColorScheme::Unknown
                                                      : theme == Theme::TealLight ? Qt::ColorScheme::Light
                                                                                  : Qt::ColorScheme::Dark);
        // The styles of Windows do not take colors from a palette everywhere.
        QApplication::setStyle(QStringLiteral("Fusion"));
        color();
    }
    qApp->setStyleSheet(sheetOf(shown));
    QApplication::setFont(font);
    // Only with a class does Qt tell every widget, and not just the windows. This also covers lists,
    // for which Windows has a font of its own.
    QApplication::setFont(font, "QWidget");
    busy = false;
    return changed;
}

void followSystem() {
    if (busy || current != Theme::System)
        return;
    busy = true;
    qApp->setStyleSheet({});
    color();
    qApp->setStyleSheet(sheetOf(shown));
    busy = false;
}

}  // namespace openspeak::app
