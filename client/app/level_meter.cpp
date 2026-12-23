#include "app/level_meter.hpp"

#include <QPainter>

#include <algorithm>

#include "app/icons.hpp"

namespace openspeak::app {

LevelMeter::LevelMeter(QWidget* parent) : QWidget{parent} {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAccessibleName(tr("Microphone level"));
}

void LevelMeter::setLevel(float db) {
    // Rises at once and falls slowly, which is easier to read.
    level_ = std::max(std::clamp(db, float{kMinDb}, float{kMaxDb}), level_ - 2);
    update();
}

void LevelMeter::setThreshold(std::optional<int> db) {
    threshold_ = db;
    update();
}

QSize LevelMeter::sizeHint() const { return {240, 12}; }

void LevelMeter::paintEvent(QPaintEvent*) {
    QPainter painter{this};
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    const QRectF track = QRectF{rect()}.adjusted(0, 2, 0, -2);
    const auto position = [&](double db) { return track.width() * (db - kMinDb) / (kMaxDb - kMinDb); };
    painter.setBrush(palette().color(QPalette::Mid));
    painter.drawRoundedRect(track, 4, 4);
    const bool speaking = !threshold_ || level_ >= static_cast<float>(*threshold_);
    painter.setBrush(speaking ? speakingColor() : palette().color(QPalette::PlaceholderText));
    auto filled = track;
    filled.setWidth(position(level_));
    painter.drawRoundedRect(filled, 4, 4);
    if (threshold_) {
        painter.setBrush(palette().color(QPalette::WindowText));
        painter.drawRect(QRectF{position(*threshold_) - 1, 0, 2, static_cast<double>(height())});
    }
}

}  // namespace openspeak::app
