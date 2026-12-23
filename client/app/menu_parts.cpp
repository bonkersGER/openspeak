#include "app/menu_parts.hpp"

#include <QActionGroup>
#include <QLabel>
#include <QMenu>
#include <QSet>
#include <QSlider>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidgetAction>

#include "app/level_meter.hpp"

namespace openspeak::app {
namespace {

void addPanel(QMenu& menu, QWidget* panel) {
    auto* action = new QWidgetAction{&menu};
    action->setDefaultWidget(panel);
    menu.addAction(action);
}

}  // namespace

void MenuParts::addDevices(QMenu& menu, const QList<Device>& devices, const QString& standard, const QString& chosen,
                           const QString& missing, const std::function<void(const QString& id)>& choose) {
    auto* group = new QActionGroup{&menu};
    const auto add = [&](const QString& id, QString text) {
        // Otherwise "Bang & Olufsen" would get a shortcut in place of the "&".
        auto* action = menu.addAction(text.replace(u'&', QStringLiteral("&&")));
        action->setCheckable(true);
        action->setChecked(id == chosen);
        action->setData(id);
        group->addAction(action);
        QObject::connect(action, &QAction::triggered, &menu, [choose, id] { choose(id); });
        return action;
    };
    add({}, standard.isEmpty() ? tr("System default") : tr("System default (%1)").arg(standard));
    // Two with the same id cannot be told apart, so only the first of them would ever be used.
    QSet<QString> known{QString{}};
    for (const auto& device : devices)
        if (!known.contains(device.id)) {
            known.insert(device.id);
            add(device.id, device.name);
        }
    if (!known.contains(chosen))
        add(chosen, missing)->setEnabled(false);
}

QSlider* MenuParts::addVolume(QMenu& menu, int percent, const std::function<void(int percent)>& changed) {
    auto* panel = new QWidget;
    auto* layout = new QVBoxLayout{panel};
    auto* label = new QLabel;
    auto* slider = new QSlider{Qt::Horizontal};
    slider->setObjectName("volume");
    slider->setRange(0, 200);
    slider->setPageStep(10);
    slider->setMinimumWidth(220);
    slider->setAccessibleName(tr("Volume"));
    const auto show = [label](int value) { label->setText(tr("Volume: %1 %").arg(value)); };
    slider->setValue(percent);
    show(slider->value());
    QObject::connect(slider, &QSlider::valueChanged, slider, [changed, show](int value) {
        changed(value);
        show(value);
    });
    layout->addWidget(label);
    layout->addWidget(slider);
    addPanel(menu, panel);
    return slider;
}

void MenuParts::addLevel(QMenu& menu, const std::function<float()>& db, std::optional<int> threshold) {
    auto* panel = new QWidget;
    auto* layout = new QVBoxLayout{panel};
    auto* meter = new LevelMeter;
    meter->setThreshold(threshold);
    layout->addWidget(new QLabel{tr("Level")});
    layout->addWidget(meter);
    addPanel(menu, panel);
    auto* timer = new QTimer{meter};
    QObject::connect(timer, &QTimer::timeout, meter, [meter, db] { meter->setLevel(db()); });
    timer->start(40);
}

}  // namespace openspeak::app
