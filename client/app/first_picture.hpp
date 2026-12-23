#pragma once

#include <QCoreApplication>

namespace openspeak::app {

/// From now on, new windows appear only once their content is painted. Windows shows them before that,
/// all in white, which flashes up when the look is dark. Does nothing on other systems.
void showWindowsOncePainted(QCoreApplication& app);

}  // namespace openspeak::app
