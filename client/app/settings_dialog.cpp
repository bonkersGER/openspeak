#include "app/settings_dialog.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QKeyEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QMouseEvent>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QSystemTrayIcon>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

#include "app/camera_capture.hpp"
#include "app/level_meter.hpp"
#include "app/log_file.hpp"
#include "app/menu_entry.hpp"
#include "app/updates.hpp"
#include "core/key_watcher.hpp"

namespace openspeak::app {

KeyButton::KeyButton(int code, const QString& name, QWidget* parent)
    : QPushButton{parent}, code_{code}, name_{name} {
    setText(name_.isEmpty() ? tr("Choose…") : name_);
    setAutoDefault(false);
    connect(this, &QPushButton::clicked, this, [this] {
        if (desktop_) {
            Q_EMIT desktopWanted();
            return;
        }
        listening_ = true;
        setText(tr("Press a key or mouse button…"));
        grabKeyboard();
        grabMouse();
    });
}

bool KeyButton::event(QEvent* event) {
    if (!listening_)
        return QPushButton::event(event);
    switch (event->type()) {
    case QEvent::ShortcutOverride:  // Otherwise escape closes the dialog and F-keys get lost.
        event->accept();
        return true;
    case QEvent::KeyPress: {
        const auto* key = static_cast<QKeyEvent*>(event);
        if (key->isAutoRepeat())
            return true;
#ifdef Q_OS_WIN
        const auto code = key->nativeVirtualKey();
#else
        const auto code = key->nativeScanCode();
#endif
        if (key->key() == Qt::Key_Escape)
            stop();
        else if (code != 0)
            choose(static_cast<int>(code), QKeySequence{key->key()}.toString(QKeySequence::NativeText));
        return true;
    }
    case QEvent::KeyRelease:
    case QEvent::MouseButtonRelease:
    case QEvent::MouseButtonDblClick:
        return true;
    case QEvent::MouseButtonPress: {
        const auto button = static_cast<QMouseEvent*>(event)->button();
        if (button == Qt::BackButton)
            choose(KeyWatcher::codeOf("mouse4").value_or(0), tr("Mouse button 4"));
        else if (button == Qt::ForwardButton)
            choose(KeyWatcher::codeOf("mouse5").value_or(0), tr("Mouse button 5"));
        else
            stop();  // The main buttons are needed for everything else.
        return true;
    }
    case QEvent::FocusOut:
    case QEvent::Hide:
        stop();
        break;
    default:
        break;
    }
    return QPushButton::event(event);
}

void KeyButton::choose(int code, const QString& name) {
    if (code != 0) {
        code_ = code;
        name_ = name.isEmpty() ? tr("Key %1").arg(code) : name;
    }
    stop();
    Q_EMIT keyChosen();
}

void KeyButton::clear() {
    code_ = 0;
    name_.clear();
    stop();
    Q_EMIT keyChosen();
}

void KeyButton::showDesktopKey(const QString& name) {
    desktop_ = true;
    setText(name.isEmpty() ? tr("Choose…") : name);
}

void KeyButton::stop() {
    listening_ = false;
    releaseKeyboard();
    releaseMouse();
    setDown(false);
    setText(name_.isEmpty() ? tr("Choose…") : name_);
}

SettingsDialog::SettingsDialog(const Settings& settings, Audio& audio, QWidget* parent)
    : QDialog{parent}, settings_{settings}, audio_{audio}, audioUse_{audio} {
    setWindowTitle(tr("Settings"));

    const auto deviceBox = [this](const QStringList& devices, const QString& selected) {
        auto* box = new QComboBox;
        box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        box->setMinimumContentsLength(28);
        box->addItem(tr("System default"), QString{});
        for (const auto& device : devices)
            box->addItem(device, device);
        if (!selected.isEmpty() && !devices.contains(selected))
            box->addItem(tr("%1 (not connected)").arg(selected), selected);
        box->setCurrentIndex(std::max(0, box->findData(selected)));
        connect(box, &QComboBox::activated, this, &SettingsDialog::collect);
        return box;
    };
    const auto slider = [this](int low, int high, int value) {
        auto* s = new QSlider{Qt::Horizontal};
        s->setRange(low, high);
        s->setPageStep(5);
        s->setValue(value);
        connect(s, &QSlider::valueChanged, this, &SettingsDialog::collect);
        return s;
    };
    const auto check = [this](const QString& text, bool value) {
        auto* c = new QCheckBox{text};
        c->setChecked(value);
        connect(c, &QCheckBox::toggled, this, &SettingsDialog::collect);
        return c;
    };

    microphone_ = deviceBox(audio_.microphones(), settings.microphone);
    speaker_ = deviceBox(audio_.speakers(), settings.speaker);
    microphoneVolume_ = slider(0, 200, settings.microphonePercent);
    speakerVolume_ = slider(0, 200, settings.speakerPercent);
    auto* devices = new QGroupBox{tr("Devices")};
    auto* deviceForm = new QFormLayout{devices};
    deviceForm->addRow(tr("Microphone"), microphone_);
    deviceForm->addRow(tr("Volume"), microphoneVolume_);
    deviceForm->addRow(tr("Speaker"), speaker_);
    deviceForm->addRow(tr("Volume"), speakerVolume_);
    test_ = new QPushButton;
    test_->setObjectName("microphoneTest");
    test_->setAutoDefault(false);
    connect(test_, &QPushButton::clicked, this, &SettingsDialog::toggleTest);
    testText_ = new QLabel;
    testText_->setObjectName("microphoneTestText");
    testText_->setWordWrap(true);
    // Room for the longer texts, so that nothing jumps.
    testText_->setMinimumHeight(testText_->fontMetrics().lineSpacing() * 3);
    testText_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    auto* testRow = new QHBoxLayout;
    testRow->addWidget(test_);
    testRow->addWidget(testText_, 1);
    deviceForm->addRow(testRow);

    mode_ = new QComboBox;
    mode_->addItem(tr("When I speak"), static_cast<int>(TransmitMode::VoiceActivation));
    mode_->addItem(tr("While I hold a key"), static_cast<int>(TransmitMode::PushToTalk));
    mode_->addItem(tr("Always"), static_cast<int>(TransmitMode::Continuous));
    if (!audio_.keysSupported())
        mode_->removeItem(1);
    mode_->setCurrentIndex(std::max(0, mode_->findData(static_cast<int>(settings.gate.mode))));
    connect(mode_, &QComboBox::activated, this, [this] {
        collect();
        if (settings_.gate.mode == TransmitMode::PushToTalk)
            audio_.askForKeys();
    });
    meter_ = new LevelMeter;
    threshold_ = slider(LevelMeter::kMinDb, LevelMeter::kMaxDb, static_cast<int>(settings.gate.thresholdDb));
    thresholdLabel_ = new QLabel{tr("Sensitivity")};
    threshold_->setToolTip(tr("Set the marker so that your voice is above it and noise below."));
    threshold_->setAccessibleName(thresholdLabel_->text());
    keyLabel_ = new QLabel{tr("Key")};
    key_ = new KeyButton{settings.pushToTalkCode, settings.pushToTalkName};
    key_->setObjectName("talkKey");
    connect(key_, &KeyButton::keyChosen, this, &SettingsDialog::collect);
    auto* transmit = new QGroupBox{tr("Transmit my voice")};
    auto* transmitForm = new QFormLayout{transmit};
    transmitForm->addRow(mode_);
    transmitForm->addRow(tr("Level"), meter_);
    transmitForm->addRow(thresholdLabel_, threshold_);
    transmitForm->addRow(keyLabel_, key_);

    // Keys that work in every program, each of which may also be none.
    const auto keyRow = [this](KeyButton* button, const char* name) {
        button->setObjectName(QLatin1StringView{name});
        connect(button, &KeyButton::keyChosen, this, &SettingsDialog::collect);
        auto* none = new QToolButton;
        none->setText(QStringLiteral("✕"));
        none->setToolTip(tr("No key"));
        none->setAccessibleName(tr("No key"));
        connect(none, &QToolButton::clicked, button, &KeyButton::clear);
        if (audio_.desktopKeys())
            none->hide();  // The desktop has its own way for that.
        auto* row = new QHBoxLayout;
        row->addWidget(button, 1);
        row->addWidget(none);
        return row;
    };
    whisperKey_ = new KeyButton{settings.whisperCode, settings.whisperName};
    whisperKey_->setToolTip(tr("While you hold it, only those hear you whom you have chosen with a "
                               "right click."));
    priorityKey_ = new KeyButton{settings.priorityCode, settings.priorityName};
    priorityKey_->setToolTip(tr("While you hold it, everyone in your channel hears you, and the others "
                                "turned down. Only if the server allows you to."));
    muteKey_ = new KeyButton{settings.muteCode, settings.muteName};
    muteKey_->setToolTip(tr("Turns your microphone off, and on again when pressed once more."));
    deafenKey_ = new KeyButton{settings.deafenCode, settings.deafenName};
    deafenKey_->setToolTip(tr("Turns all sound off, and your microphone with it, and both on again when "
                              "pressed once more."));
    auto* keys = new QGroupBox{tr("Keys that work in every program")};
    auto* keysForm = new QFormLayout{keys};
    keysForm->addRow(tr("Whisper"), keyRow(whisperKey_, "whisperKey"));
    keysForm->addRow(tr("Speak with priority"), keyRow(priorityKey_, "priorityKey"));
    keysForm->addRow(tr("Microphone off and on"), keyRow(muteKey_, "muteKey"));
    keysForm->addRow(tr("Sound off and on"), keyRow(deafenKey_, "deafenKey"));
#ifdef Q_OS_WIN
    keys->setToolTip(tr("They do nothing while a program with administrator rights is in front, as Windows keeps "
                        "keys from others then."));
#endif
    if (audio_.desktopKeys()) {
        desktopKeys_ = new QLabel;
        desktopKeys_->setObjectName("desktopKeys");
        desktopKeys_->setWordWrap(true);
        keysForm->addRow(desktopKeys_);
        for (auto* button : {key_, whisperKey_, priorityKey_, muteKey_, deafenKey_})
            connect(button, &KeyButton::desktopWanted, &audio_, &Audio::chooseKeys);
        connect(&audio_, &Audio::desktopKeysChanged, this, &SettingsDialog::showDesktopKeys);
    }
    auto* noKeys = new QGroupBox{keys->title()};
    auto* noKeysText = new QLabel{tr("This desktop tells no program about keys while another one is in front. It works "
                                     "with newer desktops, and with those that use X11.")};
    noKeysText->setWordWrap(true);
    auto* noKeysLayout = new QVBoxLayout{noKeys};
    noKeysLayout->addWidget(noKeysText);
    // Only ever hidden here: made visible without a parent, it would flash up as a window of its own.
    (audio_.keysSupported() ? noKeys : keys)->hide();

    remoteControl_ = check(tr("Let a Stream Deck control OpenSpeak"), settings.remoteControl.value_or(false));
    remoteControl_->setObjectName("remoteControl");
    remoteControl_->setToolTip(tr("Its keys can turn microphone, sound and camera on and off and share the window in "
                                  "front. Needs the OpenSpeak plugin for the Stream Deck."));
    auto* remote = new QGroupBox{tr("Stream Deck")};
    auto* remoteLayout = new QVBoxLayout{remote};
    remoteLayout->addWidget(remoteControl_);
#ifndef Q_OS_WIN
    remote->hide();
#endif

    auto* sounds = new QGroupBox{tr("Sounds")};
    auto* soundsForm = new QFormLayout{sounds};
    soundVolume_ = slider(0, 100, settings.soundPercent);
    soundVolume_->setObjectName("soundVolume");
    soundVolume_->setAccessibleName(tr("Volume of the sounds"));
    soundsForm->addRow(tr("Volume"), soundVolume_);
    soundConnection_ = check(tr("Connecting and disconnecting"), settings.soundConnection);
    soundPeople_ = check(tr("Somebody connects to the server or leaves it"), settings.soundPeople);
    soundChannel_ = check(tr("Somebody comes into my channel or leaves it, or I go elsewhere"), settings.soundChannel);
    soundMessages_ = check(tr("Messages"), settings.soundMessages);
    soundMute_ = check(tr("Microphone or sound turned off and on"), settings.soundMute);
    for (auto* box : {soundConnection_, soundPeople_, soundChannel_, soundMessages_, soundMute_})
        soundsForm->addRow(box);

    notify_ = new QComboBox;
    notify_->setObjectName("notify");
    notify_->addItem(tr("Show who wrote and the message"), static_cast<int>(Settings::Notify::Message));
    notify_->addItem(tr("Show only who wrote"), static_cast<int>(Settings::Notify::Who));
    notify_->addItem(tr("Show nothing"), static_cast<int>(Settings::Notify::Off));
    notify_->setCurrentIndex(notify_->findData(static_cast<int>(settings.notify)));
    notify_->setToolTip(tr("When somebody writes to you alone or mentions your name in the channel, and the window is not "
                           "in front. Never while you share a whole screen."));
    connect(notify_, &QComboBox::currentIndexChanged, this, &SettingsDialog::collect);
    auto* notifications = new QGroupBox{tr("Notifications")};
    auto* notificationsForm = new QFormLayout{notifications};
    notificationsForm->addRow(tr("Messages for me"), notify_);

    theme_ = new QComboBox;
    theme_->setObjectName("theme");
    theme_->addItem(tr("Like the system"), static_cast<int>(Theme::System));
    theme_->addItem(tr("Black"), static_cast<int>(Theme::Black));
    theme_->addItem(tr("Night blue"), static_cast<int>(Theme::NightBlue));
    theme_->addItem(tr("Teal, dark"), static_cast<int>(Theme::TealDark));
    theme_->addItem(tr("Teal, light"), static_cast<int>(Theme::TealLight));
    theme_->setCurrentIndex(theme_->findData(static_cast<int>(settings.theme)));
    connect(theme_, &QComboBox::activated, this, &SettingsDialog::collect);
    const auto sizes = [this](std::initializer_list<int> percents, int current) {
        auto* box = new QComboBox;
        for (const int percent : percents)
            box->addItem(tr("%1 %").arg(percent), percent);
        if (box->findData(current) < 0)
            box->addItem(tr("%1 %").arg(current), current);
        box->setCurrentIndex(box->findData(current));
        connect(box, &QComboBox::activated, this, &SettingsDialog::collect);
        return box;
    };
    scale_ = sizes({75, 100, 125, 150, 175, 200}, settings.scalePercent);
    scale_->setObjectName("scale");
    scale_->setToolTip(tr("Everything in the window. Takes effect when OpenSpeak starts again."));
    textSize_ = sizes({80, 90, 100, 110, 125, 150, 175, 200}, settings.textPercent);
    textSize_->setObjectName("textSize");
    buttons_ = new QComboBox;
    buttons_->setObjectName("buttons");
    buttons_->addItem(tr("Symbols and text"), true);
    buttons_->addItem(tr("Only symbols"), false);
    buttons_->setCurrentIndex(settings.buttonTexts ? 0 : 1);
    buttons_->setToolTip(tr("Those at the bottom of the window. In a narrow window there is only room for the symbols."));
    connect(buttons_, &QComboBox::currentIndexChanged, this, &SettingsDialog::collect);
    auto* view = new QGroupBox{tr("Look")};
    auto* viewForm = new QFormLayout{view};
    viewForm->addRow(tr("Colors"), theme_);
    viewForm->addRow(tr("Size of everything"), scale_);
    viewForm->addRow(tr("Text size"), textSize_);
    viewForm->addRow(tr("Buttons"), buttons_);
    auto* restart = new QLabel{tr("A new size of everything takes effect when OpenSpeak starts again.")};
    restart->setWordWrap(true);
    restart->setEnabled(false);
    viewForm->addRow(restart);

    echo_ = check(tr("Remove echo from my speakers"), settings.processing.echoCancellation);
    echo_->setObjectName("echoCancellation");
    noise_ = check(tr("Suppress background noise"), settings.processing.noiseSuppression);
    noise_->setToolTip(tr("Turn this off if another program already does it, such as NVIDIA Broadcast."));
    gain_ = check(tr("Adjust my volume automatically"), settings.processing.automaticGain);
    auto* processing = new QGroupBox{tr("Voice quality")};
    auto* processingLayout = new QVBoxLayout{processing};
    for (auto* box : {echo_, noise_, gain_})
        processingLayout->addWidget(box);

    slots_ = new QComboBox;
    slots_->setObjectName("slots");
    for (const int count : {8, 12, 16})
        slots_->addItem(QString::number(count), count);
    slots_->setCurrentIndex(std::max(0, slots_->findData(settings.slots)));
    slots_->setToolTip(tr("When more talk at once, you do not hear the ones who started last. More "
                          "costs the server a little more work."));
    connect(slots_, &QComboBox::activated, this, &SettingsDialog::collect);
    auto* hearing = new QGroupBox{tr("Hearing others")};
    auto* hearingForm = new QFormLayout{hearing};
    hearingForm->addRow(tr("Speakers heard at once"), slots_);
    auto* reconnect = new QLabel{tr("Takes effect when you connect the next time.")};
    reconnect->setWordWrap(true);
    reconnect->setEnabled(false);
    hearingForm->addRow(reconnect);

    closing_ = new QComboBox;
    closing_->setObjectName("closing");
    closing_->addItem(tr("Quits OpenSpeak"), false);
    closing_->addItem(tr("Keeps OpenSpeak running in the notification area"), true);
    closing_->setCurrentIndex(settings.closeToTray ? 1 : 0);
    closing_->setToolTip(tr("When it keeps running, you stay connected and hear the others. A click on the icon next to "
                            "the clock opens the window again, a right click quits."));
    connect(closing_, &QComboBox::currentIndexChanged, this, &SettingsDialog::collect);
    connectAtStart_ = check(tr("Connect to the last server when OpenSpeak starts"), settings.connectAtStart);
    connectAtStart_->setObjectName("connectAtStart");
    auto* startAndEnd = new QGroupBox{tr("Starting and closing")};
    auto* startForm = new QFormLayout{startAndEnd};
    startForm->addRow(tr("Closing the window"), closing_);
    if (!QSystemTrayIcon::isSystemTrayAvailable()) {
        auto* noArea = new QLabel{tr("This desktop has no notification area now, so closing the window quits in any "
                                     "case. GNOME gets one with the extension “AppIndicator”.")};
        noArea->setWordWrap(true);
        noArea->setEnabled(false);
        startForm->addRow(noArea);
    }
    startForm->addRow(connectAtStart_);
    if (menu::possible()) {
        menuEntry_ = new QCheckBox{tr("Show OpenSpeak in the menu of programs")};
        menuEntry_->setObjectName("menuEntry");
        menuEntry_->setToolTip(tr("Links to servers need it, and with Wayland also keys while another program is in "
                                  "front, from the next start on."));
        menuEntry_->setChecked(menu::exists());
        connect(menuEntry_, &QCheckBox::toggled, this, [this](bool wanted) {
            if (!wanted)
                menu::remove();
            else if (!menu::add())
                menuEntry_->setChecked(false);
        });
        startForm->addRow(menuEntry_);
    }

    awayMinutes_ = new QSpinBox;
    awayMinutes_->setRange(0, 240);
    awayMinutes_->setSuffix(tr(" min"));
    awayMinutes_->setSpecialValueText(tr("Never"));
    awayMinutes_->setValue(settings.awayMinutes);
    awayMinutes_->setToolTip(tr("When you have not used keyboard or mouse for this long, others see "
                                "you as away, and the server may move you to its AFK channel. Speaking and "
                                "watching screens or cameras count as being there."));
    connect(awayMinutes_, &QSpinBox::valueChanged, this, &SettingsDialog::collect);
    auto* away = new QGroupBox{tr("Away")};
    auto* awayForm = new QFormLayout{away};
    awayForm->addRow(tr("Show me as away after"), awayMinutes_);

    const auto transfers = [this](int value, const QString& tip) {
        auto* box = new QSpinBox;
        box->setRange(1, 10);
        box->setValue(value);
        box->setToolTip(tip);
        connect(box, &QSpinBox::valueChanged, this, &SettingsDialog::collect);
        return box;
    };
    uploads_ = transfers(settings.uploads, tr("More wait until one of these is done."));
    uploads_->setObjectName("uploads");
    downloads_ = transfers(settings.downloads, tr("More wait until one of these is done."));
    downloads_->setObjectName("downloads");
    auto* files = new QGroupBox{tr("Files")};
    auto* filesForm = new QFormLayout{files};
    filesForm->addRow(tr("Sent at once"), uploads_);
    filesForm->addRow(tr("Received at once"), downloads_);

    encoding_ = new QComboBox;
    encoding_->setObjectName("encoding");
    encoding_->addItem(tr("Graphics card, if it can"), true);
    encoding_->addItem(tr("Processor only"), false);
    encoding_->setCurrentIndex(settings.screenHardware ? 0 : 1);
    encoding_->setToolTip(tr("The graphics card takes much less of the processor, which helps while playing. "
                             "When it cannot, or somebody watching cannot show its pictures, the processor encodes. "
                             "The screens of others are drawn by the graphics card too."));
    connect(encoding_, &QComboBox::currentIndexChanged, this, &SettingsDialog::collect);
    auto* screens = new QGroupBox{tr("Sharing your screen and camera")};
    auto* screensForm = new QFormLayout{screens};
    screensForm->addRow(tr("Encode on"), encoding_);
    cameraDevice_ = new QComboBox;
    cameraDevice_->setObjectName("cameraDevice");
    cameraDevice_->addItem(tr("System default"), QString{});
    for (const auto& device : CameraCapture::devices())
        cameraDevice_->addItem(device.name, device.id);
    if (const int index = cameraDevice_->findData(settings.cameraDevice); index >= 0)
        cameraDevice_->setCurrentIndex(index);
    else {
        // Kept, or changing something else would choose another one.
        cameraDevice_->addItem(tr("Chosen camera (not connected)"), settings.cameraDevice);
        cameraDevice_->setCurrentIndex(cameraDevice_->count() - 1);
    }
    connect(cameraDevice_, &QComboBox::currentIndexChanged, this, &SettingsDialog::collect);
    screensForm->addRow(tr("Camera"), cameraDevice_);
    cameraDegrees_ = new QComboBox;
    cameraDegrees_->setObjectName("cameraDegrees");
    cameraDegrees_->addItem(tr("Not turned"), 0);
    cameraDegrees_->addItem(tr("90° to the right"), 90);
    cameraDegrees_->addItem(tr("Upside down"), 180);
    cameraDegrees_->addItem(tr("90° to the left"), 270);
    cameraDegrees_->setCurrentIndex(std::max(0, cameraDegrees_->findData(settings.cameraDegrees)));
    cameraDegrees_->setToolTip(tr("For a camera that stands on its side or hangs upside down. "
                                  "Also with a right click on the camera button."));
    connect(cameraDegrees_, &QComboBox::currentIndexChanged, this, &SettingsDialog::collect);
    screensForm->addRow(tr("Turn the picture"), cameraDegrees_);
    cameraMirror_ = new QCheckBox{tr("Mirror the picture")};
    cameraMirror_->setObjectName("cameraMirror");
    cameraMirror_->setChecked(settings.cameraMirror);
    cameraMirror_->setToolTip(tr("Left and right swap places, for you and for everybody watching."));
    connect(cameraMirror_, &QCheckBox::toggled, this, &SettingsDialog::collect);
    screensForm->addRow(QString{}, cameraMirror_);

    auto* updates = new QGroupBox{tr("Updates")};
    auto* updatesLayout = new QVBoxLayout{updates};
    checkUpdates_ = new QCheckBox{tr("Check for new versions automatically")};
    checkUpdates_->setObjectName("checkUpdates");
    checkUpdates_->setChecked(settings.checkUpdates);
    checkUpdates_->setToolTip(tr("Asks GitHub once a day whether there is a new version. Nothing else is sent."));
    connect(checkUpdates_, &QCheckBox::toggled, this, &SettingsDialog::collect);
    installUpdates_ = new QCheckBox{tr("Install updates when you quit OpenSpeak, without asking")};
    installUpdates_->setObjectName("installUpdates");
    installUpdates_->setChecked(settings.installUpdates);
    installUpdates_->setToolTip(tr("New versions are downloaded in the background either way."));
    connect(installUpdates_, &QCheckBox::toggled, this, &SettingsDialog::collect);
    auto* checkNow = new QPushButton{tr("Check now")};
    checkNow->setObjectName("checkNow");
    connect(checkNow, &QPushButton::clicked, this, [this] {
        updateStatus_->setText(tr("Checking…"));
        Q_EMIT updateCheckRequested();
    });
    updateStatus_ = new QLabel;
    updateStatus_->setObjectName("updateStatus");
    updateStatus_->setWordWrap(true);
    updateStatus_->setTextFormat(Qt::PlainText);  // It may hold what a server answered.
    lastCheck_ = new QLabel;
    lastCheck_->setObjectName("lastCheck");
    lastCheck_->setWordWrap(true);
    showLastCheck(settings.lastUpdateCheck);
    auto* checkRow = new QHBoxLayout;
    checkRow->addWidget(checkNow);
    checkRow->addWidget(updateStatus_, 1);
    updatesLayout->addWidget(checkUpdates_);
    updatesLayout->addWidget(installUpdates_);
    updatesLayout->addLayout(checkRow);
    updatesLayout->addWidget(lastCheck_);
    if (updatesForbidden()) {
        checkUpdates_->setEnabled(false);
        checkUpdates_->setChecked(false);
        installUpdates_->setEnabled(false);
        checkNow->setEnabled(false);
        updateStatus_->setText(tr("Turned off for this computer at installation."));
        lastCheck_->hide();
    }
    if (!updatesSupported())
        updates->hide();  // Never shown here, like the keys above.

    auto* profile = new QGroupBox{tr("Profile")};
    auto* profileLayout = new QVBoxLayout{profile};
    profile_ = new QLabel;
    profile_->setObjectName("profile");
    profile_->setWordWrap(true);
    profile_->setTextFormat(Qt::PlainText);  // The name may come from a file of somebody else.
    auto* exportProfile = exportProfile_ = new QPushButton{tr("Export…")};
    exportProfile->setObjectName("exportProfile");
    exportProfile->setToolTip(tr("Saves the profile in a file with a password, to use it on another computer "
                                 "or after installing the system again."));
    connect(exportProfile, &QPushButton::clicked, this, &SettingsDialog::exportProfileRequested);
    auto* importProfile = new QPushButton{tr("Import…")};
    importProfile->setObjectName("importProfile");
    importProfile->setToolTip(tr("Replaces the profile on this computer with one from a file."));
    connect(importProfile, &QPushButton::clicked, this, &SettingsDialog::importProfileRequested);
    auto* profileRow = new QHBoxLayout;
    profileRow->addWidget(exportProfile);
    profileRow->addWidget(importProfile);
    profileRow->addStretch(1);
    fingerprint_ = new QLabel;
    fingerprint_->setObjectName("fingerprint");
    fingerprint_->setWordWrap(true);
    fingerprint_->setTextFormat(Qt::PlainText);
    fingerprint_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    profileLayout->addWidget(profile_);
    profileLayout->addWidget(fingerprint_);
    profileLayout->addLayout(profileRow);

    auto* buttons = new QDialogButtonBox{QDialogButtonBox::Close};
    buttons->button(QDialogButtonBox::Close)->setText(tr("Close"));
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    auto* version = new QLabel{QStringLiteral("OpenSpeak %1").arg(QStringLiteral(OPENSPEAK_VERSION))};
    version->setObjectName("version");
    version->setEnabled(false);
    auto* logs = new QPushButton{tr("Open log folder")};
    logs->setObjectName("openLogs");
    logs->setToolTip(tr("What OpenSpeak noted down, and reports of crashes. Attach them when you report a problem."));
    connect(logs, &QPushButton::clicked, this, [] { openLogFolder(); });
    auto* bottom = new QHBoxLayout;
    bottom->addWidget(version);
    bottom->addWidget(logs);
    bottom->addWidget(buttons, 1);

    // In pages, as everything would not fit on a screen.
    const auto page = [](std::initializer_list<QWidget*> groups) {
        auto* widget = new QWidget;
        auto* layout = new QVBoxLayout{widget};
        for (auto* group : groups)
            layout->addWidget(group);
        layout->addStretch(1);
        return widget;
    };
    auto* tabs = new QTabWidget;
    tabs->setObjectName("pages");
    pages_ = tabs;
    // In the order of Page.
    tabs->addTab(page({devices, transmit, processing, hearing}), tr("Voice"));
    tabs->addTab(page({keys, noKeys, remote, sounds, notifications}), tr("Keys and sounds"));
    tabs->addTab(page({view, startAndEnd, away, files, screens}), tr("Window"));
    tabs->addTab(page({profile, updates}), tr("Profile and updates"));
    if (desktopKeys_)
        showDesktopKeys();
    auto* layout = new QVBoxLayout{this};
    layout->addWidget(tabs, 1);
    layout->addLayout(bottom);

    connect(&meterTimer_, &QTimer::timeout, this,
            [this] {
                meter_->setLevel(audio_.engine().microphoneDb());
                updateTest();
            });
    meterTimer_.start(40);
    updateMode();
    test_->setText(tr("Test microphone"));
    testText_->setText(tr("Records you for %1 seconds and plays it to you. The others do not hear it.")
                           .arg(AudioEngine::kTestSeconds));
}

SettingsDialog::~SettingsDialog() { audio_.engine().stopMicrophoneTest(); }

void SettingsDialog::showPage(Page page) { pages_->setCurrentIndex(static_cast<int>(page)); }

void SettingsDialog::toggleTest() {
    auto& engine = audio_.engine();
    if (testStep_ == AudioEngine::MicrophoneTest::Off) {
        testSince_.start();
        engine.startMicrophoneTest();
    } else {
        engine.stopMicrophoneTest();
        testSince_.invalidate();  // Ended by hand, so there is nothing to say about it.
    }
    updateTest();
}

void SettingsDialog::updateTest() {
    using Test = AudioEngine::MicrophoneTest;
    auto& engine = audio_.engine();
    const auto step = engine.microphoneTest();
    const auto before = std::exchange(testStep_, step);
    if (step == Test::Off && before == Test::Off)
        return;
    if (step != before && step != Test::Off)
        testSince_.start();
    test_->setText(step == Test::Off ? tr("Test microphone") : tr("Stop"));
    if (step == Test::Off) {
        const auto verdict = testSince_.isValid() ? testVerdict() : QString{};
        testText_->setText(verdict.isEmpty() ? tr("Did that sound good? If not, try another microphone or other "
                                                  "settings under “Voice quality”.")
                                             : verdict);
        return;
    }
    // Without a device nothing moves on by itself.
    constexpr int kStepMs = AudioEngine::kTestSeconds * 1000;
    if (testSince_.elapsed() > kStepMs + 2000) {
        engine.stopMicrophoneTest();
        testStep_ = Test::Off;
        test_->setText(tr("Test microphone"));
        testText_->setText(step == Test::Recording ? tr("Nothing comes from the microphone. Choose another one, or check "
                                                        "the privacy settings of your system.")
                                                   : tr("The speaker does not play anything. Choose another one."));
        return;
    }
    const auto left = std::max<qint64>(1, (kStepMs - testSince_.elapsed() + 999) / 1000);
    testText_->setText(step == Test::Recording ? tr("Say something… %1").arg(left) : tr("This is how the others hear you."));
}

QString SettingsDialog::testVerdict() const {
    const float loudest = audio_.engine().microphoneTestDb();
    if (loudest < -65)
        return tr("The microphone was silent. Is it turned off, or is it the wrong one?");
    if (settings_.gate.mode == TransmitMode::VoiceActivation && loudest < settings_.gate.thresholdDb)
        return tr("You were too quiet to be transmitted. Move the marker under “Sensitivity” to the left, or turn "
                  "the microphone up.");
    return {};
}

void SettingsDialog::collect() {
    settings_.microphone = microphone_->currentData().toString();
    settings_.speaker = speaker_->currentData().toString();
    settings_.microphonePercent = microphoneVolume_->value();
    settings_.speakerPercent = speakerVolume_->value();
    settings_.gate.mode = static_cast<TransmitMode>(mode_->currentData().toInt());
    settings_.gate.thresholdDb = static_cast<float>(threshold_->value());
    settings_.pushToTalkCode = key_->code();
    settings_.pushToTalkName = key_->name();
    settings_.whisperCode = whisperKey_->code();
    settings_.whisperName = whisperKey_->name();
    settings_.priorityCode = priorityKey_->code();
    settings_.priorityName = priorityKey_->name();
    settings_.muteCode = muteKey_->code();
    settings_.muteName = muteKey_->name();
    settings_.deafenCode = deafenKey_->code();
    settings_.deafenName = deafenKey_->name();
    settings_.soundPercent = soundVolume_->value();
    settings_.soundConnection = soundConnection_->isChecked();
    settings_.soundPeople = soundPeople_->isChecked();
    settings_.soundChannel = soundChannel_->isChecked();
    settings_.soundMessages = soundMessages_->isChecked();
    settings_.soundMute = soundMute_->isChecked();
    settings_.notify = static_cast<Settings::Notify>(notify_->currentData().toInt());
    settings_.theme = static_cast<Theme>(theme_->currentData().toInt());
    settings_.scalePercent = scale_->currentData().toInt();
    settings_.textPercent = textSize_->currentData().toInt();
    settings_.buttonTexts = buttons_->currentData().toBool();
    settings_.processing = {echo_->isChecked(), noise_->isChecked(), gain_->isChecked()};
    settings_.slots = slots_->currentData().toInt();
    settings_.closeToTray = closing_->currentData().toBool();
    settings_.connectAtStart = connectAtStart_->isChecked();
    // Whoever changes something else has not answered this yet.
    if (remoteControl_->isChecked() != settings_.remoteControl.value_or(false))
        settings_.remoteControl = remoteControl_->isChecked();
    settings_.awayMinutes = awayMinutes_->value();
    settings_.uploads = uploads_->value();
    settings_.downloads = downloads_->value();
    settings_.screenHardware = encoding_->currentData().toBool();
    settings_.cameraDevice = cameraDevice_->currentData().toString();
    settings_.cameraDegrees = cameraDegrees_->currentData().toInt();
    settings_.cameraMirror = cameraMirror_->isChecked();
    if (checkUpdates_->isEnabled())
        settings_.checkUpdates = checkUpdates_->isChecked();
    if (installUpdates_->isEnabled())
        settings_.installUpdates = installUpdates_->isChecked();
    updateMode();
    Q_EMIT changed(settings_);
}

void SettingsDialog::showUpdateStatus(const QString& text) {
    updateStatus_->setText(text);
}

void SettingsDialog::showLastCheck(const QDateTime& when) {
    lastCheck_->setText(when.isValid() ? tr("Last successful check: %1")
                                             .arg(QLocale{}.toString(when.toLocalTime(), QLocale::ShortFormat))
                                       : tr("No check has been successful yet."));
}

void SettingsDialog::showDesktopKeys() {
    const auto* desktop = audio_.desktopKeys();
    const std::pair<KeyButton*, KeyAction> buttons[]{{key_, KeyAction::Talk},
                                                     {whisperKey_, KeyAction::Whisper},
                                                     {priorityKey_, KeyAction::Priority},
                                                     {muteKey_, KeyAction::Mute},
                                                     {deafenKey_, KeyAction::Deafen}};
    const bool fixed = desktop->running() && !desktop->configurable();
    for (const auto& [button, action] : buttons) {
        button->showDesktopKey(desktop->trigger(action));
        button->setEnabled(!fixed);
    }
    if (fixed)
        desktopKeys_->setText(tr("Your desktop follows these keys. You can change them in its settings."));
    else if (menu::possible() && !menu::exists())
        desktopKeys_->setText(tr("Your desktop only gives keys to programs in its menu. You can add OpenSpeak on the page "
                                 "“%1”; it counts from the next start on.")
                                  .arg(pages_->tabText(static_cast<int>(Page::Window))));
    else
        desktopKeys_->setText(tr("Your desktop follows these keys, and asks you for them in a window of its own."));
}

void SettingsDialog::updateMode() {
    const bool activation = settings_.gate.mode == TransmitMode::VoiceActivation;
    const bool pushToTalk = settings_.gate.mode == TransmitMode::PushToTalk;
    thresholdLabel_->setVisible(activation);
    threshold_->setVisible(activation);
    keyLabel_->setVisible(pushToTalk);
    key_->setVisible(pushToTalk);
    meter_->setThreshold(activation ? std::optional{threshold_->value()} : std::nullopt);
}

void SettingsDialog::showFingerprint(const QString& fingerprint, const QString& server) {
    fingerprint_->setText(fingerprint.isEmpty()
                              ? tr("While you are connected, your fingerprint on that server is shown here. "
                                   "Admins find you by it.")
                              : tr("Your fingerprint on %1, by which admins find you: %2").arg(server, fingerprint));
}

void SettingsDialog::showProfile(const QString& name) {
    exportProfile_->setEnabled(!name.isEmpty());
    if (name.isEmpty()) {
        profile_->setText(tr("You get a profile when you connect to a server for the first time. Servers "
                             "recognize you by it, without a password."));
        return;
    }
    profile_->setText(tr("Servers recognize you by your profile “%1”, without a password. Admins give it "
                         "rights. Export it before you install the system again, or it is lost.")
                          .arg(name));
}

}  // namespace openspeak::app
