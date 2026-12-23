#include "app/theme.hpp"

#include <QApplication>
#include <QPalette>
#include <QStyle>
#include <QStyleHints>

#include <algorithm>
#include <utility>

#include "app/icons.hpp"

namespace openspeak::app {
namespace {

auto current = Theme::Native;

struct Colors {
    QColor window, base, line, edge, text, quiet, accent, onAccent;
    QColor selected;  ///< Behind the own channel and what is chosen; weaker under the mouse.
    QColor warning;   ///< Behind what is turned off.
    QColor own;       ///< Of our own name in the chat.
};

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

QColor between(const QColor& a, const QColor& b) {
    return {(a.red() + b.red() * 2) / 3, (a.green() + b.green() * 2) / 3, (a.blue() + b.blue() * 2) / 3};
}

QPalette paletteOf(const Colors& c) {
    QPalette palette{c.base, c.window};  // Works out the shades of borders.
    palette.setColor(QPalette::Base, c.base);
    palette.setColor(QPalette::AlternateBase, c.selected);
    palette.setColor(QPalette::Mid, c.line);
    for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText, QPalette::HighlightedText})
        palette.setColor(role, c.text);
    palette.setColor(QPalette::PlaceholderText, c.quiet);
    palette.setColor(QPalette::Accent, c.accent);
    palette.setColor(QPalette::Link, c.accent);
    palette.setColor(QPalette::LinkVisited, c.accent);
    palette.setColor(QPalette::Highlight, between(c.accent, c.base));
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
QPushButton#submit { padding: 7px 14px; border-radius: 6px; }
QPushButton#submit:disabled { color: @quiet; background: transparent; border-color: transparent; }
QPushButton[off="true"] { color: @warn; background: @tint; border-color: @warn; }
QPushButton[quiet="true"] { background: transparent; border-color: transparent; padding: 9px 6px; }
QPushButton[quiet="true"]:hover { background: @chosen; }
QPushButton[quiet="true"]:focus { border-color: @accent; }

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
          {"@hover", between(c.base, c.selected)}, {"@warn", warningColor()}, {"@tint", c.warning}})
        sheet.replace(QLatin1StringView{name}, color.name());
    sheet.replace(QLatin1StringView{"@check"}, c.onAccent.lightness() < 128 ? QStringLiteral("dark") : QStringLiteral("light"));
    return sheet;
}

}  // namespace

Theme currentTheme() { return current; }

QColor ownColor() {
    return current == Theme::Native ? QApplication::palette().color(QPalette::Accent) : colorsOf(current).own;
}

bool applyTheme(Theme theme, const QFont& system, int textPercent) {
    static const auto nativeStyle = QApplication::style()->name();
    const bool native = theme == Theme::Native, changed = theme != current;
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
    const auto colors = colorsOf(theme);
    // Also when only the font changes: what a style sheet covers keeps its font until there is a new one.
    qApp->setStyleSheet({});
    if (changed) {
        // Also colors the title bar. Before the palette, which it would replace.
        QGuiApplication::styleHints()->setColorScheme(native                      ? Qt::ColorScheme::Unknown
                                                      : theme == Theme::TealLight ? Qt::ColorScheme::Light
                                                                                  : Qt::ColorScheme::Dark);
        // The styles of Windows do not take colors from a palette everywhere.
        QApplication::setStyle(native ? nativeStyle : QStringLiteral("Fusion"));
        QApplication::setPalette(native ? QPalette{} : paletteOf(colors));
    }
    if (!native)
        qApp->setStyleSheet(sheetOf(colors));
    QApplication::setFont(font);
    // Only with a class does Qt tell every widget, and not just the windows. This also covers lists,
    // for which Windows has a font of its own.
    QApplication::setFont(font, "QWidget");
    return changed;
}

}  // namespace openspeak::app
