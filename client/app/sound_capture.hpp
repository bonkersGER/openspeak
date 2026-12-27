#pragma once

#include <QObject>

#include <memory>

#include "app/screen_capture.hpp"

namespace openspeak {
class ScreenSound;
}

namespace openspeak::app {

/// Records the sound that goes with a shared screen and hands it to ScreenSound: of a window,
/// the sound of its program; of a whole screen, everything played except OpenSpeak itself.
/// Takes Windows 10 2004 or later, or on Linux PulseAudio or PipeWire.
class SoundCapture : public QObject {
    Q_OBJECT

public:
    explicit SoundCapture(ScreenSound& sound, QObject* parent = nullptr);
    ~SoundCapture() override;

    void start(const ScreenCapture::Source& source);
    void stop();
    bool running() const;

Q_SIGNALS:
    /// Recording could not start or stopped by itself. Sharing the picture goes on.
    void failed(const QString& reason);

private:
    struct Impl;
    ScreenSound& sound_;
    std::unique_ptr<Impl> impl_;
};

}  // namespace openspeak::app
