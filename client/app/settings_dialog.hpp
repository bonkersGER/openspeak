#pragma once

#include <QDialog>
#include <QElapsedTimer>
#include <QPushButton>
#include <QTimer>

#include <optional>

#include "app/audio.hpp"
#include "app/settings.hpp"

class QCheckBox;
class QComboBox;
class QLabel;
class QSlider;
class QSpinBox;
class QTabWidget;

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

/// A button that takes the next key or mouse button as the one to hold.
class KeyButton : public QPushButton {
    Q_OBJECT

public:
    KeyButton(int code, const QString& name, QWidget* parent = nullptr);
    int code() const { return code_; }
    QString name() const { return name_; }
    /// No key any more.
    void clear();

Q_SIGNALS:
    void keyChosen();

protected:
    bool event(QEvent* event) override;

private:
    void choose(int code, const QString& name);
    void stop();

    int code_;
    QString name_;
    bool listening_ = false;
};

/// Changes take effect at once, so that they can be judged by ear.
class SettingsDialog : public QDialog {
    Q_OBJECT

public:
    SettingsDialog(const Settings& settings, Audio& audio, QWidget* parent = nullptr);
    ~SettingsDialog() override;

    enum class Page { Voice, Keys, Window, Profile };
    void showPage(Page page);

    /// What came of a check for updates that was asked for here.
    void showUpdateStatus(const QString& text);
    /// When a check for updates last got an answer; invalid if never.
    void showLastCheck(const QDateTime& when);
    /// The name of the profile on this computer.
    void showProfile(const QString& name);
    /// What the server we are on shows others of the profile; empty if there is none.
    void showFingerprint(const QString& fingerprint, const QString& server);

Q_SIGNALS:
    void changed(const openspeak::app::Settings& settings);
    void updateCheckRequested();
    void exportProfileRequested();
    void importProfileRequested();

private:
    void collect();
    void updateMode();
    void toggleTest();
    /// Follows the microphone test, many times a second.
    void updateTest();
    /// What was wrong with the recording, or empty.
    QString testVerdict() const;

    Settings settings_;
    Audio& audio_;
    Audio::Use audioUse_;  // For the level meter, even without a connection.
    QTabWidget* pages_;
    QComboBox* microphone_;
    QComboBox* speaker_;
    QSlider* microphoneVolume_;
    QSlider* speakerVolume_;
    QComboBox* mode_;
    QLabel* thresholdLabel_;
    QSlider* threshold_;
    LevelMeter* meter_;
    QLabel* keyLabel_;
    KeyButton* key_;
    KeyButton* whisperKey_;
    KeyButton* priorityKey_;
    KeyButton* muteKey_;
    KeyButton* deafenKey_;
    QSlider* soundVolume_;
    QCheckBox* soundConnection_;
    QCheckBox* soundPeople_;
    QCheckBox* soundChannel_;
    QCheckBox* soundMessages_;
    QCheckBox* soundMute_;
    QComboBox* theme_;
    QComboBox* scale_;
    QComboBox* textSize_;
    QCheckBox* echo_;
    QCheckBox* noise_;
    QCheckBox* gain_;
    QComboBox* slots_;
    QComboBox* notify_;
    QComboBox* closing_;
    QCheckBox* connectAtStart_;
    QCheckBox* remoteControl_;
    QSpinBox* awayMinutes_;
    QSpinBox* uploads_;
    QSpinBox* downloads_;
    QComboBox* encoding_;
    QComboBox* cameraDevice_;
    QComboBox* cameraDegrees_;
    QCheckBox* cameraMirror_;
    QCheckBox* checkUpdates_;
    QCheckBox* installUpdates_;
    QLabel* updateStatus_;
    QLabel* lastCheck_;
    QLabel* profile_;
    QLabel* fingerprint_;
    QPushButton* exportProfile_;
    QTimer meterTimer_;
    QPushButton* test_;
    QLabel* testText_;
    AudioEngine::MicrophoneTest testStep_ = AudioEngine::MicrophoneTest::Off;
    QElapsedTimer testSince_;  ///< The current step.
};

}  // namespace openspeak::app
