#pragma once

#include <QWidget>

#include <optional>

namespace openspeak::app {

/// Shows the microphone level and from where on it counts as speaking.
class LevelMeter : public QWidget {
    Q_OBJECT

public:
    static constexpr int kMinDb = -70;
    static constexpr int kMaxDb = -10;

    explicit LevelMeter(QWidget* parent = nullptr);
    void setLevel(float db);
    void setThreshold(std::optional<int> db);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    float level_ = kMinDb;
    std::optional<int> threshold_;
};

}  // namespace openspeak::app
