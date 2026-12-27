#pragma once

#include <QObject>
#include <QTimer>

#include <chrono>
#include <functional>

namespace openspeak::app {

/// Decides whether the user is away: when nobody has used keyboard or mouse for a while, or when
/// they say so. Speaking and watching count as being there.
class AwayDetector : public QObject {
    Q_OBJECT

public:
    using Clock = std::chrono::steady_clock;
    /// When keyboard or mouse were last used anywhere on the computer. Where that is unknown, as
    /// on some desktops for Linux, only what happens in this program counts.
    using LastInput = std::function<Clock::time_point()>;

    explicit AwayDetector(QObject* parent = nullptr);
    /// For tests, which choose the time themselves and call check().
    AwayDetector(LastInput lastInput, std::function<Clock::time_point()> now, QObject* parent = nullptr);
    ~AwayDetector() override;

    /// 0 for never by itself.
    void setMinutes(int minutes);
    /// Whether the user does something that needs no keyboard or mouse. Asked once a second.
    void setBusy(std::function<bool()> busy) { busy_ = std::move(busy); }
    /// Away until the user says otherwise, whatever they do.
    void setManual(bool away);
    bool manual() const { return manual_; }
    bool away() const { return away_; }
    /// Since the user was last there.
    Clock::duration idle() const;
    /// Something happened in this program.
    void noteActivity();
    void check();

Q_SIGNALS:
    void changed(bool away);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void set(bool away);

    LastInput lastInput_;
    std::function<Clock::time_point()> now_;
    std::function<bool()> busy_;
    Clock::time_point active_;
    int minutes_ = 10;
    bool manual_ = false;
    bool away_ = false;
    QTimer timer_;
};

}  // namespace openspeak::app
