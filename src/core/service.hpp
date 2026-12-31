#pragma once

#include "core/crypto.hpp"
#include "core/monitor.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace aoni {

inline constexpr const wchar_t* SERVICE_NAME = L"AoniBackupService";
inline constexpr const wchar_t* SERVICE_DISPLAY_NAME = L"AoniBackup Engine Service";
inline constexpr const wchar_t* DEFAULT_PIPE_NAME = L"\\\\.\\pipe\\AoniBackupService";

enum class ServiceState {
    NotInstalled,
    Stopped,
    Running,
    Pending,
};

inline std::string service_state_str(ServiceState st) {
    switch (st) {
        case ServiceState::NotInstalled: return "not_installed";
        case ServiceState::Stopped: return "stopped";
        case ServiceState::Running: return "running";
        case ServiceState::Pending: return "pending";
        default: return "unknown";
    }
}

struct ServiceProgressInfo {
    bool running = false;
    std::string task_id;
    std::string destination_name;
    int pct = 0;
    uint64_t files_done = 0;
    uint64_t files_total = 0;
    uint64_t bytes_done = 0;
    uint64_t bytes_total = 0;
    uint64_t elapsed_ms = 0;
    std::string current_file;
};

struct ServiceStatusSnapshot {
    bool connected = false;
    bool elevated = false;
    std::vector<std::string> active_task_ids;
    ServiceProgressInfo progress;
    uint64_t last_finished_seq = 0;
    std::string last_finished_msg;
    std::string last_finished_status;
    std::string last_finished_task;
};

// ---- SCM & runtime mode helpers ----

ServiceState query_service_state();
bool is_service_installed();
bool is_service_running();

bool is_running_as_service();
void set_running_as_service(bool v);
const wchar_t* service_pipe_sddl();
uint32_t service_pipe_mode();

/// Installs AoniBackupService pointing to `"<aoni_exe_path>" --service`, sets up
/// `%ProgramData%\AoniBackup` ACLs, brings the user's configuration and keys when it was not
/// installed yet, and starts the service. Returns a notice for the user, empty if there is none.
/// Optional `account` (e.g. `.\user` or `DOMAIN\user`) lets the service access mapped user shares.
std::string install_service(
    const std::filesystem::path& aoni_exe_path,
    const std::string& account = "",
    const std::string& password = "");

/// Removes the service after handing its configuration and keys back to the application mode.
/// Returns a notice for the user, empty if there is none.
std::string uninstall_service();
void start_service();
void stop_service();

/// Background engine powering both the Windows Service (Session 0) and IPC integration tests.
/// Listens on a local Named Pipe (`\\.\pipe\AoniBackupService` by default) using single-line JSON.
class ServiceEngine {
public:
    ServiceEngine(
        std::filesystem::path db_path,
        std::unique_ptr<CredentialStore> creds,
        std::wstring pipe_name = DEFAULT_PIPE_NAME,
        bool enable_scheduler = true);
    ~ServiceEngine();

    ServiceEngine(const ServiceEngine&) = delete;
    ServiceEngine& operator=(const ServiceEngine&) = delete;

    void start();
    /// Cancels what is running and waits for it to end.
    void stop() noexcept;

private:
    std::filesystem::path db_path_;
    std::unique_ptr<CredentialStore> creds_;
    std::wstring pipe_name_;
    bool enable_scheduler_ = true;

    std::atomic<bool> stop_flag_{false};
    void* stop_event_ = nullptr; // HANDLE without leaking <windows.h>
    std::thread pipe_thread_;
    std::thread sched_thread_;

    std::mutex state_mu_;
    struct ActiveRun {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> cancel = std::make_shared<std::atomic<bool>>(false);
        bool finished = false;
    };
    std::unordered_map<std::string, ActiveRun> runs_; // by task id; finished ones wait to be joined
    std::unordered_set<std::string> active_task_ids_;
    std::unordered_map<std::string, int64_t> not_before_; // tasks that could not even start
    std::string last_problem_;
    ServiceProgressInfo progress_;
    uint64_t last_finished_seq_ = 0;
    std::string last_finished_msg_;
    std::string last_finished_status_;
    std::string last_finished_task_;
    MonitorStatus monitor_; // guarded by state_mu_
    std::thread monitor_thread_;

    std::mutex backup_serial_mu_;

    void pipe_loop();
    void monitor_loop();
    void scheduler_loop();
    std::string handle_request(const std::string& json_line);
    void dispatch_task(const std::string& task_id);
    void execute_task(const std::string& task_id, std::atomic<bool>& cancel);
    /// Shows a failure that belongs to no run in the GUI and the tray monitor, once while it lasts.
    void report_problem(const std::string& subject, const std::string& message);
    void publish_result(const std::string& task, const std::string& status, const std::string& message); // needs state_mu_
};

/// Lightweight Named Pipe client used by the desktop GUI and CLI to control the running service.
class ServiceIpcClient {
public:
    explicit ServiceIpcClient(std::wstring pipe_name = DEFAULT_PIPE_NAME);

    std::optional<ServiceStatusSnapshot> query_status(uint32_t timeout_ms = 600, std::string* err_out = nullptr) const;
    bool trigger_run(const std::string& task_id, std::string& err_out, uint32_t timeout_ms = 2000) const;
    bool trigger_cancel(std::string& err_out, uint32_t timeout_ms = 2000) const;

private:
    std::wstring pipe_name_;
    std::optional<std::string> send_json_line(const std::string& req, uint32_t timeout_ms, std::string* err_out = nullptr) const;
};

/// Entrypoint called by `aoni.exe --service` (Windows SCM dispatcher).
int run_windows_service();

/// Foreground console runner for debugging (`aoni.exe --service-console`).
int run_service_console();

} // namespace aoni
