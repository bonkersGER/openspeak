#pragma once

#include <QCoreApplication>
#include <QList>
#include <QString>

#include <functional>
#include <optional>

class QMenu;
class QSlider;

namespace openspeak::app {

/// What several menus have in common.
class MenuParts {
    Q_DECLARE_TR_FUNCTIONS(openspeak::app::MenuParts)

public:
    struct Device {
        QString id;  ///< What is kept in the settings.
        QString name;
    };
    /// Entries for the default of the system, which is `standard` right now, and for each of the
    /// `devices`. The `chosen` one is ticked; an empty id is the default. If it is not among them,
    /// it is shown as `missing`, which cannot be chosen again.
    static void addDevices(QMenu& menu, const QList<Device>& devices, const QString& standard, const QString& chosen,
                           const QString& missing, const std::function<void(const QString& id)>& choose);

    /// A volume between 0 and 200 percent, which `changed` hears of while it is dragged.
    static QSlider* addVolume(QMenu& menu, int percent, const std::function<void(int percent)>& changed);

    /// How loud the microphone is while the menu is open, and from which `threshold` on it is heard.
    static void addLevel(QMenu& menu, const std::function<float()>& db, std::optional<int> threshold);
};

}  // namespace openspeak::app
