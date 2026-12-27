#include "app/desktop_keys.hpp"

namespace openspeak::app {

// KeyWatcher follows the keys here.

struct DesktopKeys::Impl {};

bool DesktopKeys::supported() { return false; }
DesktopKeys::DesktopKeys(QObject* parent) : QObject{parent} {}
DesktopKeys::~DesktopKeys() = default;
void DesktopKeys::start() {}
bool DesktopKeys::running() const { return false; }
bool DesktopKeys::configurable() const { return false; }
void DesktopKeys::configure() {}

}  // namespace openspeak::app
