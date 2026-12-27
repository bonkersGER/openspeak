#include "app/audio.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <utility>

#include "core/log.hpp"
#include "core/rtp.hpp"

namespace openspeak::app {
namespace {

QStringList names(const std::vector<DeviceInfo>& devices) {
    QStringList result;
    for (const auto& device : devices)
        result.append(QString::fromStdString(device.name));
    return result;
}

}  // namespace

Audio::Audio(bool useDevices, QObject* parent) : QObject{parent}, engine_{{}} {
    clock_.start();
    list_ = [this](bool microphone) -> std::vector<DeviceInfo> {
        if (!devices_)
            return {};
        try {
            return microphone ? devices_->microphones() : devices_->speakers();
        } catch (const std::runtime_error& e) {
            // The sound system may be starting anew.
            log::warning(e.what());
            return {};
        }
    };
    if (!KeyWatcher::supported() && DesktopKeys::supported()) {
        desktopKeys_ = std::make_unique<DesktopKeys>();
        connect(desktopKeys_.get(), &DesktopKeys::changed, this, [this](KeyAction action, bool down) {
            if (!down || wanted(action))
                useKey(action, down);
        });
        connect(desktopKeys_.get(), &DesktopKeys::triggersChanged, this, &Audio::desktopKeysChanged);
    }
    if (!useDevices)
        return;
    try {
        devices_ = std::make_unique<AudioDevices>(engine_);
    } catch (const std::runtime_error&) {
        // No sound system at all. Reported when somebody wants to use it.
        return;
    }
    devices_->setOnLost([this](bool microphone) {
        QMetaObject::invokeMethod(this, [this, microphone] { deviceLost(microphone ? microphone_ : speaker_); }, Qt::QueuedConnection);
    });
    retry_.setInterval(3000);
    connect(&retry_, &QTimer::timeout, this, [this] {
        tryAgain(microphone_);
        tryAgain(speaker_);
        updateRetry();
    });
    close_.setSingleShot(true);
    connect(&close_, &QTimer::timeout, this, &Audio::closeDevices);
}

Audio::~Audio() {
    talkKey_.watch(0, {});
    whisperKey_.watch(0, {});
    priorityKey_.watch(0, {});
    muteKey_.watch(0, {});
    deafenKey_.watch(0, {});
}

void Audio::playSound(std::vector<float> sound, float volume) {
    if (!open_ || volume <= 0 || sound.empty())
        return;
    const auto ms = static_cast<int>(sound.size() * 1000 / kSampleRate);
    engine_.play(std::move(sound), volume);
    if (users_ == 0)
        close_.start(std::max(close_.remainingTime(), ms + 200));
}

QStringList Audio::microphones() { return names(devices(true)); }
QStringList Audio::speakers() { return names(devices(false)); }

void Audio::apply(const Settings& settings) {
    const auto before = std::exchange(settings_, settings);
    engine_.setGate(settings.gate);
    engine_.setProcessing(settings.processing);
    engine_.setSlots(static_cast<std::size_t>(settings.slots));
    engine_.setMicrophoneGain(static_cast<float>(settings.microphonePercent) / 100);
    engine_.setOutputVolume(static_cast<float>(settings.speakerPercent) / 100);
    if (users_ > 0 && before.microphone != settings.microphone) {
        microphone_.retry = {};
        open(microphone_);
    }
    if (users_ > 0 && before.speaker != settings.speaker) {
        speaker_.retry = {};
        open(speaker_);
    }
    watchKeys();
}

void Audio::setWhisperButton(bool held) {
    const std::lock_guard lock{keysMutex_};
    whisperButton_ = held;
    engine_.setWhispering(whisperButton_ || whisperKeyDown_);
}

bool Audio::whisperHeld() const {
    const std::lock_guard lock{keysMutex_};
    return whisperButton_ || whisperKeyDown_;
}

void Audio::setPriorityButton(bool held) {
    const std::lock_guard lock{keysMutex_};
    priorityButton_ = held;
    updatePriority();
}

void Audio::setPriorityAllowed(bool allowed) {
    const std::lock_guard lock{keysMutex_};
    priorityAllowed_ = allowed;
    updatePriority();
}

void Audio::updatePriority() {
    engine_.setPrioritySpeaking(priorityAllowed_ && (priorityButton_ || priorityKeyDown_));
}

void Audio::Key::watch(int newCode, std::function<void(bool)> changed) {
    if (newCode == std::exchange(code, newCode))
        return;
    watcher.reset();
    if (newCode != 0)
        watcher.emplace(newCode, std::move(changed));
}

bool Audio::wanted(KeyAction action) const {
    return users_ > 0 && (action != KeyAction::Talk || settings_.gate.mode == TransmitMode::PushToTalk);
}

void Audio::useKey(KeyAction action, bool down) {
    switch (action) {
    case KeyAction::Talk:
        engine_.setPushToTalk(down);
        break;
    case KeyAction::Whisper: {
        const std::lock_guard lock{keysMutex_};
        whisperKeyDown_ = down;
        engine_.setWhispering(whisperButton_ || whisperKeyDown_);
        break;
    }
    case KeyAction::Priority: {
        const std::lock_guard lock{keysMutex_};
        priorityKeyDown_ = down;
        updatePriority();
        break;
    }
    // Only pressing counts.
    case KeyAction::Mute:
        if (down)
            QMetaObject::invokeMethod(this, &Audio::muteKeyPressed, Qt::QueuedConnection);
        break;
    case KeyAction::Deafen:
        if (down)
            QMetaObject::invokeMethod(this, &Audio::deafenKeyPressed, Qt::QueuedConnection);
        break;
    }
}

void Audio::watchKeys() {
    if (desktopKeys_) {
        if (users_ > 0 && settings_.desktopKeys && !std::exchange(askedDesktop_, true))
            desktopKeys_->start();
        // It goes on following them, also those that are not wanted any more.
        for (const auto action : {KeyAction::Talk, KeyAction::Whisper, KeyAction::Priority})
            if (!wanted(action))
                useKey(action, false);
        return;
    }
    const auto watch = [this](Key& key, KeyAction action, int code) {
        key.watch(wanted(action) ? code : 0, [this, action](bool down) { useKey(action, down); });
    };
    watch(talkKey_, KeyAction::Talk, settings_.pushToTalkCode);
    watch(whisperKey_, KeyAction::Whisper, settings_.whisperCode);
    watch(priorityKey_, KeyAction::Priority, settings_.priorityCode);
    watch(muteKey_, KeyAction::Mute, settings_.muteCode);
    watch(deafenKey_, KeyAction::Deafen, settings_.deafenCode);
}

QString Audio::keyName(KeyAction action) const {
    if (desktopKeys_)
        return desktopKeys_->trigger(action);
    if (!KeyWatcher::supported())
        return {};
    const auto name = [](int code, const QString& text) { return code == 0 ? QString{} : text; };
    switch (action) {
    case KeyAction::Talk:
        return name(settings_.pushToTalkCode, settings_.pushToTalkName);
    case KeyAction::Whisper:
        return name(settings_.whisperCode, settings_.whisperName);
    case KeyAction::Priority:
        return name(settings_.priorityCode, settings_.priorityName);
    case KeyAction::Mute:
        return name(settings_.muteCode, settings_.muteName);
    case KeyAction::Deafen:
        return name(settings_.deafenCode, settings_.deafenName);
    }
    return {};
}

void Audio::askForKeys() {
    if (!desktopKeys_)
        return;
    askedDesktop_ = true;
    desktopKeys_->start();
}

void Audio::chooseKeys() {
    if (desktopKeys_ && desktopKeys_->running())
        desktopKeys_->configure();
    else
        askForKeys();
}

void Audio::closeDevices() {
    if (users_ > 0 || !open_)
        return;
    open_ = false;
    if (devices_)
        devices_->stop();
}

void Audio::setUsers(int users) {
    const int before = std::exchange(users_, users);
    if (before == 0 && users > 0) {
        askedDesktop_ = false;
        close_.stop();
        if (!std::exchange(open_, true)) {
            speaker_.retry = microphone_.retry = {};
            open(speaker_);
            open(microphone_);
        }
    } else if (users == 0) {
        // A little later, for the sound of what ended.
        close_.start(300);
    }
    updateRetry();
    watchKeys();
}

bool Audio::runs(const Direction& direction) const {
    return devices_ && (direction.microphone ? devices_->microphoneRuns() : devices_->speakerRuns());
}

const QString& Audio::chosen(const Direction& direction) const {
    return direction.microphone ? settings_.microphone : settings_.speaker;
}

bool Audio::use(const Direction& direction, qsizetype index) {
    const auto device = index < 0 ? std::nullopt : std::optional{static_cast<std::size_t>(index)};
    const std::string what = direction.microphone ? "microphone" : "speaker";
    try {
        if (direction.microphone)
            devices_->useMicrophone(device);
        else
            devices_->useSpeaker(device);
    } catch (const std::runtime_error& e) {
        log::error("the " + what + " cannot be opened: " + e.what());
        return false;
    }
    log::info(what + ": " + (index < 0 ? std::string{"system default"} : chosen(direction).toStdString()));
    return true;
}

void Audio::deviceLost(Direction& direction) {
    // It may have been replaced since.
    if (users_ == 0 || !devices_ || runs(direction))
        return;
    const bool microphone = direction.microphone;
    log::warning(microphone ? "the microphone stopped by itself" : "the speaker stopped by itself");
    if (direction.retry.lost(clock_.elapsed())) {
        open(direction);
        return;
    }
    log::error("a device keeps stopping, trying again later");
    const auto name = chosen(direction);
    const bool another = !name.isEmpty() && !direction.missing;
    direction.missing = true;
    if (another && use(direction, -1))
        Q_EMIT problem((microphone ? tr("The microphone “%1” keeps stopping. Using the system default.")
                                   : tr("The speaker “%1” keeps stopping. Using the system default."))
                           .arg(name));
    else
        Q_EMIT problem(microphone ? tr("The microphone keeps stopping. Others will not hear you. Choose another "
                                       "one in the settings.")
                                  : tr("The speaker keeps stopping. You will not hear anybody. Choose another one "
                                       "in the settings."));
    updateRetry();
}

void Audio::tryAgain(Direction& direction) {
    if (users_ == 0 || !devices_ || !direction.missing)
        return;
    const bool ran = runs(direction);
    const auto listed = direction.microphone ? microphones() : speakers();
    const auto name = chosen(direction);
    // Until the chosen one is back, the default will do. If that does not run either, it is tried.
    if (listed.isEmpty() || (ran && !name.isEmpty() && !listed.contains(name))) {
        direction.retry.absent();
        return;
    }
    if (!direction.retry.due(clock_.elapsed()))
        return;
    open(direction, true);
    if (!direction.missing && !name.isEmpty())
        Q_EMIT problem((direction.microphone ? tr("The microphone “%1” is used again.")
                                             : tr("The speaker “%1” is used again."))
                           .arg(name));
    else if (!ran && runs(direction))
        Q_EMIT problem(direction.microphone ? tr("The microphone works again.") : tr("The speaker works again."));
}

void Audio::updateRetry() {
    if (users_ > 0 && (microphone_.missing || speaker_.missing)) {
        if (!retry_.isActive())
            retry_.start();
    } else {
        retry_.stop();
    }
}

void Audio::open(Direction& direction, bool quietly) {
    if (!devices_)
        return;
    const bool microphone = direction.microphone;
    const auto name = chosen(direction);
    const auto index = name.isEmpty() ? -1 : (microphone ? microphones() : speakers()).indexOf(name);
    const bool absent = index < 0 && !name.isEmpty();
    if (absent && !quietly)
        Q_EMIT problem((microphone ? tr("The microphone “%1” is not connected. Using the system default.")
                                   : tr("The speaker “%1” is not connected. Using the system default."))
                           .arg(name));
    bool works = use(direction, index);
    direction.missing = absent || !works;
    if (works) {
        direction.retry.opened();
    } else {
        direction.retry.failed(clock_.elapsed());
        // A try in the background leaves what works. Whoever has just chosen a device that does not
        // open gets the default, not the one they no longer want.
        if (index >= 0 && !(quietly && runs(direction))) {
            works = use(direction, -1);
            if (works && !quietly)
                Q_EMIT problem((microphone ? tr("The microphone “%1” cannot be opened. Using the system default.")
                                           : tr("The speaker “%1” cannot be opened. Using the system default."))
                                   .arg(name));
        }
    }
    if (!works && !quietly && !runs(direction))
        Q_EMIT problem(microphone ? tr("The microphone cannot be opened. Others will not hear you. "
                                       "Check the privacy settings of your system.")
                                  : tr("The speaker cannot be opened. You will not hear anybody."));
    updateRetry();
}

}  // namespace openspeak::app
