#pragma once

#include <QObject>
#include <QElapsedTimer>
#include <QStringList>
#include <QTimer>

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "app/desktop_keys.hpp"
#include "app/settings.hpp"
#include "core/audio_device.hpp"
#include "core/audio_engine.hpp"
#include "core/device_retry.hpp"
#include "core/key_watcher.hpp"

namespace openspeak::app {

/// The audio engine with sound card and keys, driven by the settings.
/// The microphone is only open while somebody needs it.
class Audio : public QObject {
    Q_OBJECT

public:
    /// Without devices nothing is recorded or played, which is meant for tests.
    explicit Audio(bool useDevices, QObject* parent = nullptr);
    ~Audio() override;

    AudioEngine& engine() { return engine_; }
    QStringList microphones();
    QStringList speakers();
    /// The same with which one is the default of the system.
    std::vector<DeviceInfo> devices(bool microphone) { return list_(microphone); }
    /// Where they come from; tests, which have none, replace it.
    void setDeviceList(std::function<std::vector<DeviceInfo>(bool microphone)> list) { list_ = std::move(list); }

    void apply(const Settings& settings);

    /// A short sound at 48 kHz in mono, at `volume` times the output volume. Only while the
    /// speaker is open, which it stays for a moment after the last use so that the sound for
    /// disconnecting is heard.
    void playSound(std::vector<float> sound, float volume);

    /// A button does the same as the key, which does not exist everywhere.
    void setWhisperButton(bool held);
    bool whisperHeld() const;
    /// The same for speaking with priority, which only counts while it is allowed.
    void setPriorityButton(bool held);
    void setPriorityAllowed(bool allowed);

    /// The keys that the desktop follows for us, or null where they are chosen in our settings.
    const DesktopKeys* desktopKeys() const { return desktopKeys_.get(); }
    /// Whether keys work while another program is in front.
    bool keysSupported() const { return desktopKeys_ || KeyWatcher::supported(); }
    /// What the key for this is called, or empty if there is none.
    QString keyName(KeyAction action) const;
    /// Asks the desktop for keys if it has not given us any, which may show a window.
    void askForKeys();
    /// The same, and lets the user change those there are.
    void chooseKeys();

    /// Keeps the devices open for as long as it exists.
    class Use {
    public:
        explicit Use(Audio& audio) : audio_{audio} { audio_.setUsers(audio_.users_ + 1); }
        ~Use() { audio_.setUsers(audio_.users_ - 1); }
        Use(const Use&) = delete;
        Use& operator=(const Use&) = delete;

    private:
        Audio& audio_;
    };

Q_SIGNALS:
    void problem(const QString& message);
    /// The keys for turning the microphone or all sound off and on were pressed.
    void muteKeyPressed();
    void deafenKeyPressed();
    /// The desktop has given us other keys, or none.
    void desktopKeysChanged();

private:
    struct Direction {
        const bool microphone;
        /// The chosen device is not in use, because it is not connected or does not work.
        bool missing = false;
        DeviceRetry retry{};
    };

    void setUsers(int users);
    /// Whether anything is open and works.
    bool runs(const Direction& direction) const;
    const QString& chosen(const Direction& direction) const;
    /// By its place in the list, or the system default for -1. False if it does not open.
    bool use(const Direction& direction, qsizetype index);
    /// A device stopped by itself, as if it had been unplugged.
    void deviceLost(Direction& direction);
    /// The chosen device, or else the system default; `quietly` when only trying again.
    void open(Direction& direction, bool quietly = false);
    /// Goes back to the chosen device once it is there again.
    void tryAgain(Direction& direction);
    void updateRetry();
    void watchKeys();
    /// Whether anything is to be done with a key at the moment.
    bool wanted(KeyAction action) const;
    /// A key was pressed or let go. From any thread.
    void useKey(KeyAction action, bool down);
    void closeDevices();

    /// A key that is only watched while it is needed.
    struct Key {
        void watch(int newCode, std::function<void(bool)> changed);
        std::optional<KeyWatcher> watcher;
        int code = 0;
    };

    AudioEngine engine_;
    std::unique_ptr<AudioDevices> devices_;
    std::function<std::vector<DeviceInfo>(bool microphone)> list_;
    Settings settings_;
    int users_ = 0;
    Direction microphone_{true};
    Direction speaker_{false};
    QTimer retry_;
    QElapsedTimer clock_;
    /// Tells the engine whether to speak with priority; with `keysMutex_` held.
    void updatePriority();

    mutable std::mutex keysMutex_;  // Keys report on threads of their own.
    bool whisperButton_ = false;
    bool whisperKeyDown_ = false;
    bool priorityButton_ = false;
    bool priorityKeyDown_ = false;
    bool priorityAllowed_ = false;
    Key talkKey_;
    Key whisperKey_;
    Key priorityKey_;
    Key muteKey_;
    Key deafenKey_;
    std::unique_ptr<DesktopKeys> desktopKeys_;
    bool askedDesktop_ = false;  // Since the devices were last needed.
    bool open_ = false;  // The devices, which may still be while sounds end.
    QTimer close_;
};

}  // namespace openspeak::app
