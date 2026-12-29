#pragma once

#include <windows.h>

namespace aoni::gui {

/// Unprivileged tray monitor for service mode: shows status and alerts, never controls the service.
int run_tray_monitor(HINSTANCE hinst);

} // namespace aoni::gui
