#pragma once

#include <string>

namespace aoni {

/// Where the "run at logon" entries live. The defaults are the real Windows Run keys;
/// tests point them somewhere else.
struct AutostartRoots {
    void* user_hive = nullptr;    // HKEY; nullptr = HKEY_CURRENT_USER
    void* machine_hive = nullptr; // HKEY; nullptr = HKEY_LOCAL_MACHINE
    std::wstring user_key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    std::wstring machine_key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
};

/// App mode: "AoniBackup" (--minimized) per user.
/// Service mode: "AoniBackupMonitor" (--monitor) for the machine; writing it needs elevation.
bool autostart_enabled(bool service_mode, const AutostartRoots& roots = {});

/// Writes or removes the entry of the given mode and drops the other mode's entry.
/// `gui_exe` is the full path of AoniBackup.exe.
bool set_autostart_entry(
    bool service_mode, bool enabled, const std::wstring& gui_exe, const AutostartRoots& roots = {});

} // namespace aoni
