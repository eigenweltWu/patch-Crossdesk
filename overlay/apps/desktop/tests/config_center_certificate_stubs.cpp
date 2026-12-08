#include "platform/windows/service/autostart_control.h"

namespace crossdesk {
bool SupportsServiceAutostart() { return false; }
bool IsServiceAutostartEnabled() { return false; }
bool ServiceAutostartMatches(bool) { return true; }
bool SetServiceAutostart(bool, std::string&,
                         const std::function<bool(std::string&)>&) { return false; }
bool MigrateServiceAutostart(bool, std::string&) { return false; }
}  // namespace crossdesk
