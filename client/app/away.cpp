#include "app/away.hpp"

#include <QCoreApplication>
#include <QEvent>

#include <algorithm>

#include "app/last_input.hpp"

namespace openspeak::app {

AwayDetector::AwayDetector(QObject* parent) : AwayDetector{systemLastInput, Clock::now, parent} {
    QCoreApplication::instance()->installEventFilter(this);
    connect(&timer_, &QTimer::timeout, this, &AwayDetector::check);
    timer_.start(1000);
}

AwayDetector::AwayDetector(LastInput lastInput, std::function<Clock::time_point()> now, QObject* parent)
    : QObject{parent}, lastInput_{std::move(lastInput)}, now_{std::move(now)}, active_{now_()} {}

AwayDetector::~AwayDetector() {
    if (auto* application = QCoreApplication::instance())
        application->removeEventFilter(this);
}

void AwayDetector::setMinutes(int minutes) {
    minutes_ = minutes;
    check();
}

void AwayDetector::setManual(bool away) {
    manual_ = away;
    // Whoever says they are back is there now.
    if (!away)
        active_ = now_();
    check();
}

void AwayDetector::noteActivity() { active_ = std::max(active_, now_()); }

AwayDetector::Clock::duration AwayDetector::idle() const {
    return std::max(Clock::duration::zero(), now_() - std::max(active_, lastInput_()));
}

void AwayDetector::check() {
    if (busy_ && busy_())
        noteActivity();
    const auto last = std::max(active_, lastInput_());
    set(manual_ || (minutes_ > 0 && now_() - last >= std::chrono::minutes{minutes_}));
}

void AwayDetector::set(bool away) {
    if (away_ == away)
        return;
    away_ = away;
    Q_EMIT changed(away);
}

bool AwayDetector::eventFilter(QObject* watched, QEvent* event) {
    switch (event->type()) {
    case QEvent::KeyPress:
    case QEvent::MouseButtonPress:
    case QEvent::MouseMove:
    case QEvent::Wheel:
        noteActivity();
        break;
    default:
        break;
    }
    return QObject::eventFilter(watched, event);
}

}  // namespace openspeak::app
