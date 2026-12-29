#include "core/autostart.hpp"

#include <windows.h>

namespace aoni {

namespace {

constexpr const wchar_t* APP_VALUE = L"AoniBackup";
constexpr const wchar_t* MONITOR_VALUE = L"AoniBackupMonitor";

HKEY user_hive(const AutostartRoots& r) {
    return r.user_hive ? static_cast<HKEY>(r.user_hive) : HKEY_CURRENT_USER;
}

HKEY machine_hive(const AutostartRoots& r) {
    return r.machine_hive ? static_cast<HKEY>(r.machine_hive) : HKEY_LOCAL_MACHINE;
}

bool has_value(HKEY hive, const std::wstring& key, const wchar_t* name) {
    return RegGetValueW(hive, key.c_str(), name, RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}

bool write_value(HKEY hive, const std::wstring& key, const wchar_t* name, const std::wstring& data) {
    return RegSetKeyValueW(hive, key.c_str(), name, REG_SZ, data.c_str(),
                           static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

bool remove_value(HKEY hive, const std::wstring& key, const wchar_t* name) {
    const LSTATUS st = RegDeleteKeyValueW(hive, key.c_str(), name);
    return st == ERROR_SUCCESS || st == ERROR_FILE_NOT_FOUND;
}

} // namespace

bool autostart_enabled(bool service_mode, const AutostartRoots& roots) {
    const bool app = has_value(user_hive(roots), roots.user_key, APP_VALUE);
    // In service mode a leftover app entry also ends up starting the monitor.
    return service_mode ? app || has_value(machine_hive(roots), roots.machine_key, MONITOR_VALUE) : app;
}

bool set_autostart_entry(
    bool service_mode, bool enabled, const std::wstring& gui_exe, const AutostartRoots& roots) {
    if (service_mode) {
        const bool app_removed = remove_value(user_hive(roots), roots.user_key, APP_VALUE);
        if (!enabled) {
            return remove_value(machine_hive(roots), roots.machine_key, MONITOR_VALUE) && app_removed;
        }
        return write_value(machine_hive(roots), roots.machine_key, MONITOR_VALUE,
                           L"\"" + gui_exe + L"\" --monitor");
    }
    // Best effort: unelevated processes cannot remove the machine entry, and the monitor
    // exits on its own when there is no service.
    remove_value(machine_hive(roots), roots.machine_key, MONITOR_VALUE);
    if (!enabled) return remove_value(user_hive(roots), roots.user_key, APP_VALUE);
    return write_value(user_hive(roots), roots.user_key, APP_VALUE, L"\"" + gui_exe + L"\" --minimized");
}

} // namespace aoni
