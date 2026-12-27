#include "app/share_dialog.hpp"

#include <algorithm>
#include <cmath>

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QListWidget>
#include <QLocale>
#include <QSettings>
#include <QPushButton>
#include <QVBoxLayout>

#include "app/icons.hpp"

namespace openspeak::app {

namespace {

/// The least that makes sense to choose, in kbit/s.
constexpr int kMinKbps = 500;

ScreenEngine::Quality qualityOf(int fps, int height, int kbps, int serverKbps) {
    ScreenEngine::Quality quality;
    quality.fps = fps;
    // In either orientation, see fromBgra().
    quality.maxHeight = height;
    quality.maxWidth = height * 16 / 9;
    quality.maxKbps = kbps >= serverKbps ? 0 : kbps;
    return quality;
}

}  // namespace

ShareDialog::ShareDialog(const QList<ScreenCapture::Source>& sources, int serverKbps, QWidget* parent,
                         const std::optional<ScreenCapture::Source>& current)
    : QDialog{parent}, sources_{sources}, serverKbps_{std::max(kMinKbps, serverKbps)} {
    setWindowTitle(current ? tr("Change what you share") : tr("Share screen"));
    resize(480, 560);

    list_ = new QListWidget;
    // Otherwise Qt arranges the entries before it knows how much room the style sheet gives them, and
    // each one covers part of the next.
    list_->ensurePolished();
    list_->setObjectName("sources");
    list_->setAccessibleName(tr("What to share"));
    list_->setIconSize({18, 18});
    list_->setTextElideMode(Qt::ElideMiddle);
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    const auto color = palette().color(QPalette::Text);
    for (const auto& source : sources_) {
        auto* item = new QListWidgetItem{source.name, list_};
        item->setToolTip(source.name.toHtmlEscaped());
        item->setIcon(icon(source.screen ? QStringLiteral("screen") : QStringLiteral("window"), color));
    }
    quality_ = new QComboBox;
    quality_->setObjectName("quality");
    quality_->addItem(tr("Text and pictures (15 per second)"), 15);
    quality_->addItem(tr("Videos (30 per second)"), 30);
    quality_->addItem(tr("Games (60 per second)"), 60);
    resolution_ = new QComboBox;
    resolution_->setObjectName("resolution");
    resolution_->addItem(tr("Up to 1080p"), 1080);
    resolution_->addItem(tr("Up to 1440p"), 1440);
    // Small text stays readable only in its own size: made smaller, its strokes run together.
    resolution_->addItem(tr("Original size (up to 4K)"), 2160);
    // What was chosen last time.
    const QSettings settings;
    quality_->setCurrentIndex(std::max(0, quality_->findData(settings.value("share/fps", 15).toInt())));
    resolution_->setCurrentIndex(std::max(0, resolution_->findData(settings.value("share/height", 2160).toInt())));
    sound_ = new QCheckBox{tr("Share sound")};
    sound_->setObjectName("shareSound");
    sound_->setToolTip(tr("Of a window, the sound of its program. Of a whole screen, everything your "
                          "computer plays except OpenSpeak."));
    sound_->setChecked(settings.value("share/sound", false).toBool());

    // In Mbit/s, which people know from their internet connection.
    const double serverMbps = serverKbps_ / 1000.0;
    bitrate_ = new QDoubleSpinBox;
    bitrate_->setObjectName("bitrate");
    bitrate_->setDecimals(1);
    bitrate_->setRange(kMinKbps / 1000.0, serverMbps);
    bitrate_->setSingleStep(0.5);
    bitrate_->setSuffix(tr(" Mbit/s"));
    bitrate_->setAccessibleName(tr("Bitrate"));
    bitrate_->setToolTip(tr("More gives a sharper picture, but needs a faster upload. Less leaves more of "
                            "your connection for games and voice."));
    // 0, or nothing remembered: as much as the server allows.
    const int remembered = settings.value("share/kbps", 0).toInt();
    bitrate_->setValue(remembered > 0 ? std::min(remembered, serverKbps_) / 1000.0 : serverMbps);
    auto* limit = new QLabel{tr("The server allows you at most %1 Mbit/s and enforces this limit; "
                                "you can only choose less.")
                                 .arg(QLocale{}.toString(serverMbps, 'f', 1))};
    limit->setObjectName("bitrateLimit");
    limit->setWordWrap(true);
    limit->setEnabled(false);

    auto* hint = new QLabel{sources_.isEmpty()
                                ? tr("Your desktop does not let programs show the screen. On Linux with Wayland, "
                                     "that takes PipeWire and the portal for your desktop (xdg-desktop-portal).")
                                : tr("Everybody in your channel can watch, including whoever joins it later. "
                                     "Sharing ends when you change the channel.")};
    hint->setWordWrap(true);
    auto* buttons = new QDialogButtonBox;
    auto* confirm = buttons->addButton(current ? tr("Change") : tr("Share"), QDialogButtonBox::AcceptRole);
    buttons->addButton(QDialogButtonBox::Cancel)->setText(tr("Cancel"));
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(list_, &QListWidget::itemDoubleClicked, this, &QDialog::accept);
    confirm->setEnabled(!sources_.isEmpty());
    list_->setCurrentRow(sources_.isEmpty() ? -1 : 0);
    for (int i = 0; current && i < sources_.size(); ++i)
        if (ScreenCapture::same(sources_[i], *current))
            list_->setCurrentRow(i);

    auto* form = new QFormLayout;
    form->addRow(tr("Optimize for"), quality_);
    form->addRow(tr("Sharpness"), resolution_);
    form->addRow(tr("Bitrate"), bitrate_);
    form->addRow(QString{}, limit);
    form->addRow(QString{}, sound_);
    connect(this, &QDialog::accepted, this, [this] {
        QSettings settings;
        settings.setValue("share/fps", quality_->currentData());
        settings.setValue("share/height", resolution_->currentData());
        settings.setValue("share/sound", sound_->isChecked());
        // At the limit, a server that later allows more gives more.
        settings.setValue("share/kbps", quality().maxKbps);
    });
    auto* layout = new QVBoxLayout{this};
    layout->addWidget(list_, 1);
    layout->addLayout(form);
    layout->addWidget(hint);
    layout->addWidget(buttons);
}

ScreenCapture::Source ShareDialog::source() const {
    return sources_.value(list_->currentRow());
}

bool ShareDialog::sound() const { return sound_->isChecked(); }

ScreenEngine::Quality ShareDialog::quality() const {
    return qualityOf(quality_->currentData().toInt(), resolution_->currentData().toInt(),
                     static_cast<int>(std::lround(bitrate_->value() * 1000)), serverKbps_);
}

ScreenEngine::Quality ShareDialog::rememberedQuality(int serverKbps) {
    // The dialog knows what may be chosen, and what counts if something else is stored.
    return ShareDialog{{}, serverKbps}.quality();
}

bool ShareDialog::rememberedSound() { return QSettings{}.value("share/sound", false).toBool(); }

}  // namespace openspeak::app
