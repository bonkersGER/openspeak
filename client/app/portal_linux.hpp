#pragma once

#include <QObject>
#include <QString>
#include <QVariant>

#include <functional>

/// The portals of a desktop: what a program may only do after the user agreed, the same for GNOME, KDE
/// and others. See https://flatpak.github.io/xdg-desktop-portal/docs/
namespace openspeak::app::portal {

inline constexpr QLatin1StringView kService{"org.freedesktop.portal.Desktop"};
inline constexpr QLatin1StringView kPath{"/org/freedesktop/portal/desktop"};

/// The version of an interface, or 0 if the desktop does not have it.
uint version(const char* interface);

/// How a request ended.
enum class Result { Done, Refused, Failed };
using Answer = std::function<void(Result, const QVariantMap&)>;

/// Calls a method whose answer comes later, once the user has decided. `arguments` go before the
/// options. Nothing is called any more once `context` is gone.
void request(QObject* context, const char* interface, const char* method, const QVariantList& arguments,
             const QVariantMap& options, Answer answer);

/// Something new for a name that the portal wants from us.
QString token();
/// The window that the desktop shall put its own in front of.
QString parentWindow();

/// Waits for the answer to one request.
class Response : public QObject {
    Q_OBJECT

public:
    Response(QObject* context, Answer answer) : QObject{context}, answer_{std::move(answer)} {}
    void end(Result result, const QVariantMap& values = {});

public Q_SLOTS:
    void received(uint result, const QVariantMap& values);

private:
    Answer answer_;
};

}  // namespace openspeak::app::portal
