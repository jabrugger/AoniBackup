#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace aoni {

/// Read-only status channel for the unprivileged tray monitor. The service only writes to it.
inline constexpr const wchar_t* MONITOR_PIPE_SUFFIX = L".status";
inline constexpr const wchar_t* DEFAULT_MONITOR_PIPE_NAME = L"\\\\.\\pipe\\AoniBackupService.status";

/// SYSTEM and Administrators: full. Interactive users: read only.
const wchar_t* monitor_pipe_sddl();
uint32_t monitor_pipe_mode();

/// What an unprivileged user may see: no paths, file names, keys or error texts.
struct MonitorStatus {
    std::string instance; // changes on every service start (sequence numbers restart)
    bool running = false;
    std::string running_task;
    int pct = 0;
    uint64_t last_seq = 0;
    std::string last_task;
    std::string last_status;
    uint64_t problem_seq = 0; // last run that ended failed or partial
    std::string problem_task;
    std::string problem_status;
};

std::string serialize_monitor_status(const MonitorStatus& s);
std::optional<MonitorStatus> parse_monitor_status(const std::string& json);
std::optional<MonitorStatus> read_monitor_status(
    const std::wstring& pipe_name = DEFAULT_MONITOR_PIPE_NAME, uint32_t timeout_ms = 500);

struct MonitorAlert {
    std::string title;
    std::string body;
    bool is_error = false;
};

/// Turns successive polls into a tooltip and, at most once per event, an alert.
class MonitorTracker {
public:
    std::optional<MonitorAlert> update(const std::optional<MonitorStatus>& status);
    std::string tooltip() const;

private:
    std::optional<MonitorStatus> current_;
    std::string seen_instance_;
    uint64_t seen_problem_seq_ = 0;
    int missed_polls_ = 0;
};

} // namespace aoni
