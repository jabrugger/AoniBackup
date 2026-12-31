#include "core/destsync.hpp"
#include "core/modeswitch.hpp"
#include "core/netshare.hpp"
#include "core/service.hpp"
#include "core/models.hpp"
#include "core/runner.hpp"
#include "core/scheduler.hpp"
#include "core/store.hpp"
#include "core/vss.hpp"

#include <windows.h>
#include <sddl.h>

#include <algorithm>
#include <chrono>
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace fs = std::filesystem;

namespace aoni {

namespace {

std::atomic<bool> g_running_as_service{false};

// Security descriptor for the local Named Pipe when running as Windows Service (Session 0):
// Strictly SYSTEM and Administrators ONLY to prevent non-admin users from controlling the service.
PSECURITY_DESCRIPTOR create_pipe_sd() {
    PSECURITY_DESCRIPTOR psd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(service_pipe_sddl(), SDDL_REVISION_1, &psd, nullptr)) {
        return nullptr;
    }
    return psd;
}

std::string describe_moved(const std::vector<fs::path>& moved) {
    if (moved.empty()) return "";
    std::string out = "Por seguridad se apartaron archivos que no había creado un administrador y que el servicio "
                      "habría usado con permisos de sistema. No se borró nada:";
    for (const auto& p : moved) out += "\n- " + wide_to_utf8(p.wstring());
    return out;
}

/// Locks down the data folder before the service trusts anything in it.
void prepare_service_data() {
    const auto moved = Store::ensure_service_data_dir_acls();
    if (moved.empty()) return; // the usual case: do not open the database twice
    Store store(Store::service_db_path());
    add_mode_notice(store, describe_moved(moved));
}

void wait_for_service_state(SC_HANDLE svc, DWORD target_state, DWORD timeout_ms) {
    DWORD start = GetTickCount();
    SERVICE_STATUS_PROCESS ssp{};
    DWORD bytes = 0;
    while (GetTickCount() - start < timeout_ms) {
        if (!QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &bytes)) {
            break;
        }
        if (ssp.dwCurrentState == target_state) return;
        Sleep(200);
    }
}

std::string format_win_err(const char* prefix, DWORD err) {
    return std::string(prefix) + " (error " + std::to_string(err) + ")";
}

} // namespace

// ---- Mode flags ----

bool is_running_as_service() {
    return g_running_as_service.load(std::memory_order_relaxed);
}

void set_running_as_service(bool v) {
    g_running_as_service.store(v, std::memory_order_relaxed);
}

const wchar_t* service_pipe_sddl() {
    return L"D:(A;;GA;;;SY)(A;;GA;;;BA)";
}

uint32_t service_pipe_mode() {
    return PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS;
}

// ---- SCM queries & lifecycle ----

ServiceState query_service_state() {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return ServiceState::NotInstalled;

    SC_HANDLE svc = OpenServiceW(scm, SERVICE_NAME, SERVICE_QUERY_STATUS);
    if (!svc) {
        CloseServiceHandle(scm);
        return ServiceState::NotInstalled;
    }

    SERVICE_STATUS_PROCESS ssp{};
    DWORD bytes = 0;
    ServiceState result = ServiceState::Stopped;
    if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &bytes)) {
        switch (ssp.dwCurrentState) {
            case SERVICE_RUNNING:
                result = ServiceState::Running;
                break;
            case SERVICE_STOPPED:
                result = ServiceState::Stopped;
                break;
            default:
                result = ServiceState::Pending;
                break;
        }
    }

    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return result;
}

bool is_service_installed() {
    return query_service_state() != ServiceState::NotInstalled;
}

bool is_service_running() {
    return query_service_state() == ServiceState::Running;
}

std::string install_service(const fs::path& aoni_exe_path, const std::string& account, const std::string& password) {
    fs::path abs_exe = fs::absolute(aoni_exe_path);
    if (!fs::exists(abs_exe)) {
        throw std::runtime_error("No se encontró el ejecutable del servicio: " + wide_to_utf8(abs_exe.wstring()));
    }

    // Reinstalling over an existing service (every upgrade does) must not bring back the old user copy.
    const bool entering_service_mode = !is_service_installed() || !fs::exists(Store::service_db_path());
    std::string notice = describe_moved(Store::ensure_service_data_dir_acls());
    if (entering_service_mode) {
        WindowsCredentialStore user_creds;
        MachineDpapiCredentialStore machine_creds(MachineDpapiCredentialStore::default_vault_dir());
        const auto carried = describe_carry_over(carry_over_config(
            Store::user_db_path(), user_creds, Store::service_db_path(), machine_creds));
        if (!notice.empty() && !carried.empty()) notice += "\n\n";
        notice += carried;
    }
    if (!notice.empty()) {
        Store store(Store::service_db_path());
        add_mode_notice(store, notice);
    }

    std::wstring cmdline = L"\"" + abs_exe.wstring() + L"\" --service";
    std::wstring acct_w = utf8_to_wide(account);
    std::wstring pass_w = utf8_to_wide(password);
    LPCWSTR start_name = acct_w.empty() ? nullptr : acct_w.c_str();
    LPCWSTR pass_ptr = acct_w.empty() ? nullptr : pass_w.c_str();

    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    if (!scm) {
        throw std::runtime_error(format_win_err("No se pudo abrir Service Control Manager (¿Administrador?)", GetLastError()));
    }

    SC_HANDLE svc = OpenServiceW(scm, SERVICE_NAME, SERVICE_ALL_ACCESS);
    if (svc) {
        if (!ChangeServiceConfigW(
                svc, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
                cmdline.c_str(), nullptr, nullptr, nullptr, start_name, pass_ptr, SERVICE_DISPLAY_NAME)) {
            DWORD err = GetLastError();
            CloseServiceHandle(svc);
            CloseServiceHandle(scm);
            throw std::runtime_error(format_win_err("ChangeServiceConfigW falló", err));
        }
    } else {
        svc = CreateServiceW(
            scm,
            SERVICE_NAME,
            SERVICE_DISPLAY_NAME,
            SERVICE_ALL_ACCESS,
            SERVICE_WIN32_OWN_PROCESS,
            SERVICE_AUTO_START,
            SERVICE_ERROR_NORMAL,
            cmdline.c_str(),
            nullptr, nullptr,
            L"VSS\0EventLog\0",
            start_name,
            pass_ptr);
        if (!svc) {
            DWORD err = GetLastError();
            CloseServiceHandle(scm);
            throw std::runtime_error(format_win_err("CreateServiceW falló", err));
        }
    }

    // Set friendly description
    SERVICE_DESCRIPTIONW desc{};
    wchar_t desc_text[] = L"Motor de respaldos cifrados y programados de AoniBackup (soporte VSS y ejecución sin sesión iniciada).";
    desc.lpDescription = desc_text;
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_DESCRIPTION, &desc);

    // Configure automatic restart on unexpected failure
    SC_ACTION actions[3]{};
    actions[0].Type = SC_ACTION_RESTART;
    actions[0].Delay = 5000;
    actions[1].Type = SC_ACTION_RESTART;
    actions[1].Delay = 15000;
    actions[2].Type = SC_ACTION_NONE;
    actions[2].Delay = 0;
    SERVICE_FAILURE_ACTIONSW sfa{};
    sfa.dwResetPeriod = 86400;
    sfa.cActions = 3;
    sfa.lpsaActions = actions;
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_FAILURE_ACTIONS, &sfa);

    // Start the service immediately
    if (!StartServiceW(svc, 0, nullptr)) {
        DWORD err = GetLastError();
        if (err != ERROR_SERVICE_ALREADY_RUNNING) {
            CloseServiceHandle(svc);
            CloseServiceHandle(scm);
            throw std::runtime_error(format_win_err("StartServiceW falló", err));
        }
    }
    wait_for_service_state(svc, SERVICE_RUNNING, 10000);

    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return notice;
}

void start_service() {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) throw std::runtime_error(format_win_err("OpenSCManagerW falló", GetLastError()));

    SC_HANDLE svc = OpenServiceW(scm, SERVICE_NAME, SERVICE_START | SERVICE_QUERY_STATUS);
    if (!svc) {
        DWORD err = GetLastError();
        CloseServiceHandle(scm);
        throw std::runtime_error(format_win_err("OpenServiceW falló", err));
    }

    if (!StartServiceW(svc, 0, nullptr)) {
        DWORD err = GetLastError();
        if (err != ERROR_SERVICE_ALREADY_RUNNING) {
            CloseServiceHandle(svc);
            CloseServiceHandle(scm);
            throw std::runtime_error(format_win_err("StartServiceW falló", err));
        }
    }
    wait_for_service_state(svc, SERVICE_RUNNING, 10000);
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
}

void stop_service() {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) throw std::runtime_error(format_win_err("OpenSCManagerW falló", GetLastError()));

    SC_HANDLE svc = OpenServiceW(scm, SERVICE_NAME, SERVICE_STOP | SERVICE_QUERY_STATUS);
    if (!svc) {
        DWORD err = GetLastError();
        CloseServiceHandle(scm);
        throw std::runtime_error(format_win_err("OpenServiceW falló", err));
    }

    SERVICE_STATUS ss{};
    if (ControlService(svc, SERVICE_CONTROL_STOP, &ss)) {
        wait_for_service_state(svc, SERVICE_STOPPED, 15000);
    } else {
        DWORD err = GetLastError();
        if (err != ERROR_SERVICE_NOT_ACTIVE) {
            CloseServiceHandle(svc);
            CloseServiceHandle(scm);
            throw std::runtime_error(format_win_err("ControlService(STOP) falló", err));
        }
    }

    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
}

std::string uninstall_service() {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) throw std::runtime_error(format_win_err("OpenSCManagerW falló", GetLastError()));

    SC_HANDLE svc = OpenServiceW(scm, SERVICE_NAME, SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE);
    if (!svc) {
        DWORD err = GetLastError();
        CloseServiceHandle(scm);
        if (err == ERROR_SERVICE_DOES_NOT_EXIST) return "";
        throw std::runtime_error(format_win_err("OpenServiceW falló", err));
    }

    SERVICE_STATUS ss{};
    if (ControlService(svc, SERVICE_CONTROL_STOP, &ss)) {
        wait_for_service_state(svc, SERVICE_STOPPED, 15000);
    }

    // The application mode goes on with what the service had. A failure here does not keep the
    // service: nothing is lost, because its own copy stays in %ProgramData%.
    std::string notice;
    try {
        HybridCredentialStore service_creds;
        WindowsCredentialStore user_creds;
        notice = describe_carry_over(carry_over_config(
            Store::service_db_path(), service_creds, Store::user_db_path(), user_creds));
    } catch (const std::exception& ex) {
        notice = "No se pudo traer la configuración del servicio al modo aplicación: " + std::string(ex.what()) +
                 "\nSigue guardada en " + wide_to_utf8(Store::service_db_path().parent_path().wstring()) +
                 "; si reinstalás el servicio la vas a recuperar.";
    }
    try {
        Store store(Store::user_db_path());
        add_mode_notice(store, notice);
    } catch (const std::exception&) {
        // The caller still gets it.
    }

    if (!DeleteService(svc)) {
        DWORD err = GetLastError();
        if (err != ERROR_SERVICE_MARKED_FOR_DELETE) {
            CloseServiceHandle(svc);
            CloseServiceHandle(scm);
            throw std::runtime_error(format_win_err("DeleteService falló", err));
        }
    }

    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return notice;
}

// ---- ServiceEngine (Named Pipe IPC + Background Scheduler) ----

ServiceEngine::ServiceEngine(
    fs::path db_path,
    std::unique_ptr<CredentialStore> creds,
    std::wstring pipe_name,
    bool enable_scheduler)
    : db_path_(std::move(db_path)),
      creds_(std::move(creds)),
      pipe_name_(std::move(pipe_name)),
      enable_scheduler_(enable_scheduler) {}

ServiceEngine::~ServiceEngine() {
    stop();
}

void ServiceEngine::start() {
    stop_flag_.store(false, std::memory_order_relaxed);
    if (!stop_event_) {
        stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    } else {
        ResetEvent(static_cast<HANDLE>(stop_event_));
    }
    monitor_ = MonitorStatus{};
    monitor_.instance = generate_uuid_v4();
    try {
        Store(db_path_).fail_interrupted_runs(INTERRUPTED_BY_CRASH);
    } catch (const std::exception& ex) {
        report_problem("Base de datos", ex.what());
    }
    pipe_thread_ = std::thread(&ServiceEngine::pipe_loop, this);
    monitor_thread_ = std::thread(&ServiceEngine::monitor_loop, this);
    if (enable_scheduler_) {
        sched_thread_ = std::thread(&ServiceEngine::scheduler_loop, this);
    }
}

void ServiceEngine::stop() noexcept {
    bool was_stopping = stop_flag_.exchange(true, std::memory_order_relaxed);
    if (was_stopping) return;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        for (auto& [id, run] : runs_) run.cancel->store(true);
    }

    if (stop_event_) {
        SetEvent(static_cast<HANDLE>(stop_event_));
    }

    if (pipe_thread_.joinable()) pipe_thread_.join();
    if (monitor_thread_.joinable()) monitor_thread_.join();
    if (sched_thread_.joinable()) sched_thread_.join();
    // Nothing starts a run any more, so the map no longer changes: the runs use this object until they end.
    for (auto& [id, run] : runs_) {
        if (run.thread.joinable()) run.thread.join();
    }
    runs_.clear();

    if (stop_event_) {
        CloseHandle(static_cast<HANDLE>(stop_event_));
        stop_event_ = nullptr;
    }
}

void ServiceEngine::publish_result(const std::string& task, const std::string& status, const std::string& message) {
    ++last_finished_seq_;
    monitor_.last_seq = last_finished_seq_;
    monitor_.last_task = task;
    monitor_.last_status = status;
    if (status == "failed" || status == "partial") {
        monitor_.problem_seq = last_finished_seq_;
        monitor_.problem_task = task;
        monitor_.problem_status = status;
    }
    last_finished_msg_ = message;
    last_finished_status_ = status;
    last_finished_task_ = task;
}

void ServiceEngine::report_problem(const std::string& subject, const std::string& message) {
    std::lock_guard<std::mutex> lk(state_mu_);
    const std::string text = subject + ": " + message;
    if (text == last_problem_) return;
    last_problem_ = text;
    publish_result(subject, "failed", text);
}

void ServiceEngine::dispatch_task(const std::string& task_id) {
    std::lock_guard<std::mutex> lk(state_mu_);
    if (stop_flag_.load() || active_task_ids_.count(task_id)) return;
    for (auto it = runs_.begin(); it != runs_.end();) {
        if (it->second.finished) {
            it->second.thread.join(); // it already released state_mu_ for the last time
            it = runs_.erase(it);
        } else {
            ++it;
        }
    }
    auto& run = runs_[task_id];
    active_task_ids_.insert(task_id);
    try {
        run.thread = std::thread([this, task_id, cancel = run.cancel]() { execute_task(task_id, *cancel); });
    } catch (const std::exception&) {
        active_task_ids_.erase(task_id);
        runs_.erase(task_id);
        throw;
    }
}

void ServiceEngine::execute_task(const std::string& task_id, std::atomic<bool>& cancel) {
    std::string final_msg;
    std::string final_status = "failed";
    std::string final_task = task_id;
    bool started = false;
    try {
        std::lock_guard<std::mutex> serial(backup_serial_mu_);
        Store store(db_path_);
        {
            auto task = store.get_task(task_id);
            if (task) final_task = task->name;
            std::lock_guard<std::mutex> lk(state_mu_);
            monitor_.running_task = task ? task->name : std::string();
            monitor_.pct = 0;
        }
        auto on_prog = [this, task_id](const BackupProgress& p) {
            int pct = 0;
            if (p.bytes_total > 0) {
                pct = static_cast<int>(std::min<uint64_t>(100, (p.bytes_done * 100) / p.bytes_total));
            } else if (p.files_total > 0) {
                pct = static_cast<int>(std::min<uint64_t>(100, (p.files_done * 100) / p.files_total));
            }
            std::lock_guard<std::mutex> lk(state_mu_);
            progress_.running = true;
            progress_.task_id = task_id;
            progress_.destination_name = p.destination_name;
            progress_.pct = pct;
            progress_.files_done = p.files_done;
            progress_.files_total = p.files_total;
            progress_.bytes_done = p.bytes_done;
            progress_.bytes_total = p.bytes_total;
            progress_.elapsed_ms = p.elapsed_ms;
            progress_.current_file = p.current_file;
            monitor_.pct = pct;
        };
        auto run = run_task(store, *creds_, task_id, on_prog, &cancel);
        started = true;
        if (run.status == RunStatus::Cancelled && stop_flag_.load()) {
            // Nobody cancelled it: as a failure it is retried when the service comes back.
            run.status = RunStatus::Failed;
            run.summary = INTERRUPTED_BY_STOP;
            store.update_run(run);
        }
        final_status = run_status_str(run.status);
        final_task = run.task_name;
        final_msg = "Tarea \"" + run.task_name + "\" finalizada: " + run.summary.value_or(final_status);
    } catch (const std::exception& ex) {
        final_msg = std::string("Error en servicio: ") + ex.what();
    }

    std::lock_guard<std::mutex> lk(state_mu_);
    active_task_ids_.erase(task_id);
    if (active_task_ids_.empty()) {
        progress_ = ServiceProgressInfo{};
        monitor_.running_task.clear();
        monitor_.pct = 0;
    }
    // Without a record of the run the scheduler would start it again every 30 seconds.
    if (started) not_before_.erase(task_id);
    else not_before_[task_id] = now_unix_secs() + 15 * 60;
    publish_result(final_task, final_status, final_msg);
    runs_.at(task_id).finished = true;
}

// Serves a sanitized status snapshot to unprivileged monitors. The pipe is outbound only:
// each client receives one JSON document and the handle is closed.
void ServiceEngine::monitor_loop() {
    const std::wstring name = pipe_name_ + MONITOR_PIPE_SUFFIX;
    PSECURITY_DESCRIPTOR psd = nullptr;
    if (is_running_as_service() &&
        !ConvertStringSecurityDescriptorToSecurityDescriptorW(monitor_pipe_sddl(), SDDL_REVISION_1, &psd, nullptr)) {
        return; // fail closed
    }
    SECURITY_ATTRIBUTES sa{sizeof(sa), psd, FALSE};
    HANDLE h_stop = static_cast<HANDLE>(stop_event_);
    HANDLE h_io = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!h_io) {
        if (psd) LocalFree(psd);
        return;
    }

    auto make_instance = [&](bool first) {
        return CreateNamedPipeW(
            name.c_str(),
            PIPE_ACCESS_OUTBOUND | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
            monitor_pipe_mode(), PIPE_UNLIMITED_INSTANCES, 65536, 0, 0, psd ? &sa : nullptr);
    };

    HANDLE pipe = INVALID_HANDLE_VALUE;
    while (!stop_flag_.load(std::memory_order_relaxed)) {
        if (pipe == INVALID_HANDLE_VALUE) {
            pipe = make_instance(true);
            if (pipe == INVALID_HANDLE_VALUE) {
                if (WaitForSingleObject(h_stop, 500) == WAIT_OBJECT_0) break;
                continue;
            }
        }

        OVERLAPPED ov{};
        ov.hEvent = h_io;
        ResetEvent(h_io);
        bool connected = ConnectNamedPipe(pipe, &ov) != FALSE;
        if (!connected) {
            DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                connected = true;
            } else if (err == ERROR_IO_PENDING) {
                HANDLE waits[2] = {h_stop, h_io};
                DWORD got = 0;
                if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0) {
                    CancelIoEx(pipe, &ov);
                    GetOverlappedResult(pipe, &ov, &got, TRUE);
                    break;
                }
                connected = GetOverlappedResult(pipe, &ov, &got, TRUE) != FALSE;
            }
        }

        // Keep a listening instance alive before releasing this one.
        HANDLE next = make_instance(false);
        if (connected) {
            std::string body;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                monitor_.running = !active_task_ids_.empty();
                body = serialize_monitor_status(monitor_);
            }
            OVERLAPPED wov{};
            wov.hEvent = h_io;
            ResetEvent(h_io);
            DWORD put = 0;
            if (!WriteFile(pipe, body.data(), static_cast<DWORD>(body.size()), &put, &wov) &&
                GetLastError() == ERROR_IO_PENDING) {
                if (WaitForSingleObject(h_io, 1000) != WAIT_OBJECT_0) CancelIoEx(pipe, &wov);
                GetOverlappedResult(pipe, &wov, &put, TRUE);
            }
        }
        CloseHandle(pipe); // buffered bytes remain readable by the client
        pipe = next;
    }

    if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
    if (h_io) CloseHandle(h_io);
    if (psd) LocalFree(psd);
}

std::string ServiceEngine::handle_request(const std::string& json_line) {
    auto req = nlohmann::json::parse(json_line, nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        return R"({"ok":false,"error":"invalid_json"})" "\n";
    }
    std::string cmd = req.value("cmd", "");
    if (cmd == "ping" || cmd == "status") {
        std::lock_guard<std::mutex> lk(state_mu_);
        nlohmann::json active = nlohmann::json::array();
        for (const auto& id : active_task_ids_) active.push_back(id);
        nlohmann::json resp = {
            {"ok", true},
            {"elevated", is_process_elevated()},
            {"active_task_ids", active},
            {"last_finished_seq", last_finished_seq_},
            {"last_finished_msg", last_finished_msg_},
            {"last_finished_status", last_finished_status_},
            {"last_finished_task", last_finished_task_},
            {"progress", {
                {"running", progress_.running},
                {"task_id", progress_.task_id},
                {"destination_name", progress_.destination_name},
                {"pct", progress_.pct},
                {"files_done", progress_.files_done},
                {"files_total", progress_.files_total},
                {"bytes_done", progress_.bytes_done},
                {"bytes_total", progress_.bytes_total},
                {"elapsed_ms", progress_.elapsed_ms},
                {"current_file", progress_.current_file},
            }},
        };
        return resp.dump() + "\n";
    }
    if (cmd == "run") {
        std::string tid = req.value("task_id", "");
        if (tid.empty()) return R"({"ok":false,"error":"missing_task_id"})" "\n";
        dispatch_task(tid);
        return R"({"ok":true})" "\n";
    }
    if (cmd == "cancel") {
        std::lock_guard<std::mutex> lk(state_mu_);
        for (auto& [id, run] : runs_) run.cancel->store(true);
        return R"({"ok":true})" "\n";
    }
    return R"({"ok":false,"error":"unknown_cmd"})" "\n";
}

void ServiceEngine::pipe_loop() {
    // Only apply the cross-user SDDL when running under SCM (Session 0 service).
    // In standalone/test/console mode, use the caller's default DACL (nullptr).
    PSECURITY_DESCRIPTOR psd = is_running_as_service() ? create_pipe_sd() : nullptr;
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = psd;
    sa.bInheritHandle = FALSE;

    HANDLE h_stop = static_cast<HANDLE>(stop_event_);
    HANDLE h_io = CreateEventW(nullptr, TRUE, FALSE, nullptr);

    while (!stop_flag_.load(std::memory_order_relaxed)) {
        HANDLE pipe = CreateNamedPipeW(
            pipe_name_.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            service_pipe_mode(),
            PIPE_UNLIMITED_INSTANCES,
            16384,
            16384,
            0,
            psd ? &sa : nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            DWORD perr = GetLastError();
            if (perr == ERROR_ACCESS_DENIED && psd) {
                // Fallback for restricted/sandboxed tokens that cannot apply custom SDDL on pipes.
                LocalFree(psd);
                psd = nullptr;
                continue;
            }
            if (h_stop && WaitForSingleObject(h_stop, 200) == WAIT_OBJECT_0) break;
            continue;
        }

        OVERLAPPED ov{};
        ov.hEvent = h_io;
        ResetEvent(h_io);
        BOOL ok_conn = ConnectNamedPipe(pipe, &ov);
        bool connected = false;
        if (ok_conn) {
            connected = true;
        } else {
            DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                connected = true;
            } else if (err == ERROR_IO_PENDING) {
                HANDLE waits[2] = {h_stop, h_io};
                DWORD wr = WaitForMultipleObjects(h_stop ? 2 : 1, h_stop ? waits : &h_io, FALSE, INFINITE);
                if (h_stop && wr == WAIT_OBJECT_0) {
                    CancelIoEx(pipe, &ov);
                    CloseHandle(pipe);
                    break;
                }
                DWORD dummy = 0;
                connected = (GetOverlappedResult(pipe, &ov, &dummy, TRUE) != FALSE);
            }
        }

        if (stop_flag_.load(std::memory_order_relaxed)) {
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            break;
        }

        if (connected) {
            auto read_ov = [&](void* buf, DWORD cap, DWORD timeout_ms) -> DWORD {
                OVERLAPPED rov{};
                rov.hEvent = h_io;
                ResetEvent(h_io);
                DWORD got = 0;
                if (!ReadFile(pipe, buf, cap, &got, &rov)) {
                    if (GetLastError() == ERROR_IO_PENDING) {
                        if (WaitForSingleObject(h_io, timeout_ms) == WAIT_OBJECT_0) {
                            GetOverlappedResult(pipe, &rov, &got, FALSE);
                        } else {
                            CancelIoEx(pipe, &rov);
                        }
                    }
                }
                return got;
            };

            auto write_ov = [&](const char* data, DWORD len, DWORD timeout_ms) {
                OVERLAPPED wov{};
                wov.hEvent = h_io;
                ResetEvent(h_io);
                DWORD put = 0;
                if (!WriteFile(pipe, data, len, &put, &wov)) {
                    if (GetLastError() == ERROR_IO_PENDING) {
                        if (WaitForSingleObject(h_io, timeout_ms) == WAIT_OBJECT_0) {
                            GetOverlappedResult(pipe, &wov, &put, FALSE);
                        } else {
                            CancelIoEx(pipe, &wov);
                        }
                    }
                }
            };

            std::string req;
            char buf[2048];
            for (;;) {
                DWORD got = read_ov(buf, sizeof(buf), 2000);
                if (got == 0) break;
                req.append(buf, buf + got);
                if (req.find('\n') != std::string::npos || req.size() > 65536) break;
            }
            if (!req.empty()) {
                std::string resp = handle_request(req);
                write_ov(resp.data(), static_cast<DWORD>(resp.size()), 2000);
                // Do NOT call blocking FlushFileBuffers: give the client a brief window to read cleanly.
                Sleep(10);
            }
        }

        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }

    if (h_io) CloseHandle(h_io);
    if (psd) LocalFree(psd);
}

void ServiceEngine::scheduler_loop() {
    for (int i = 0; i < 10 && !stop_flag_.load(std::memory_order_relaxed); ++i) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    int rounds = 0;
    while (!stop_flag_.load(std::memory_order_relaxed)) {
        // Every ~10 minutes: bring destinations that were unavailable up to date.
        if (++rounds % 20 == 0) {
            std::unique_lock<std::mutex> serial(backup_serial_mu_, std::try_to_lock);
            if (serial.owns_lock()) {
                try {
                    Store store(db_path_);
                    sync_all_pending(store, *creds_, &stop_flag_);
                } catch (const std::exception& ex) {
                    if (!stop_flag_.load()) report_problem("Sincronización", ex.what());
                }
            }
        }
        try {
            Store store(db_path_);
            const int64_t now = now_unix_secs();
            const auto pass = find_due_tasks(store, now);
            for (const auto& p : pass.problems) report_problem(p.task, p.message);
            for (const auto& id : pass.due) {
                {
                    std::lock_guard<std::mutex> lk(state_mu_);
                    const auto wait = not_before_.find(id);
                    if (wait != not_before_.end() && now < wait->second) continue;
                }
                dispatch_task(id);
            }
            if (pass.problems.empty()) {
                std::lock_guard<std::mutex> lk(state_mu_);
                last_problem_.clear();
            }
        } catch (const std::exception& ex) {
            report_problem("Planificador", ex.what());
        }

        for (int i = 0; i < 30 && !stop_flag_.load(std::memory_order_relaxed); ++i) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }
}

// ---- ServiceIpcClient ----

ServiceIpcClient::ServiceIpcClient(std::wstring pipe_name)
    : pipe_name_(std::move(pipe_name)) {}

std::optional<std::string> ServiceIpcClient::send_json_line(
    const std::string& req,
    uint32_t timeout_ms,
    std::string* err_out) const {
    const DWORD deadline = GetTickCount() + timeout_ms;
    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (;;) {
        pipe = CreateFileW(
            pipe_name_.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) break;

        DWORD err = GetLastError();
        DWORD now = GetTickCount();
        DWORD remaining = (deadline > now) ? (deadline - now) : 0;
        if (err == ERROR_PIPE_BUSY && remaining > 0) {
            WaitNamedPipeW(pipe_name_.c_str(), remaining);
            continue;
        }
        if (err == ERROR_FILE_NOT_FOUND && remaining > 0) {
            Sleep(std::min<DWORD>(20, remaining));
            continue;
        }
        if (err_out) *err_out = format_win_err("No se pudo conectar al pipe del servicio", err);
        return std::nullopt;
    }

    std::string payload = req + "\n";
    DWORD written = 0;
    if (!WriteFile(pipe, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr)) {
        if (err_out) *err_out = format_win_err("Error escribiendo al servicio", GetLastError());
        CloseHandle(pipe);
        return std::nullopt;
    }

    std::string resp;
    char buf[4096];
    DWORD read = 0;
    while (ReadFile(pipe, buf, sizeof(buf), &read, nullptr) && read > 0) {
        resp.append(buf, buf + read);
        if (resp.find('\n') != std::string::npos || resp.size() > 65536) break;
    }
    CloseHandle(pipe);
    return resp;
}

std::optional<ServiceStatusSnapshot> ServiceIpcClient::query_status(uint32_t timeout_ms, std::string* err_out) const {
    auto resp = send_json_line(R"({"cmd":"status"})", timeout_ms, err_out);
    if (!resp) return std::nullopt;
    auto j = nlohmann::json::parse(*resp, nullptr, false);
    if (j.is_discarded() || !j.is_object() || !j.value("ok", false)) return std::nullopt;

    ServiceStatusSnapshot s;
    s.connected = true;
    s.elevated = j.value("elevated", false);
    s.last_finished_seq = j.value("last_finished_seq", uint64_t{0});
    s.last_finished_msg = j.value("last_finished_msg", "");
    s.last_finished_status = j.value("last_finished_status", "");
    s.last_finished_task = j.value("last_finished_task", "");
    if (j.contains("active_task_ids") && j["active_task_ids"].is_array()) {
        s.active_task_ids = j["active_task_ids"].get<std::vector<std::string>>();
    }
    if (j.contains("progress") && j["progress"].is_object()) {
        const auto& p = j["progress"];
        s.progress.running = p.value("running", false);
        s.progress.task_id = p.value("task_id", "");
        s.progress.destination_name = p.value("destination_name", "");
        s.progress.pct = p.value("pct", 0);
        s.progress.files_done = p.value("files_done", uint64_t{0});
        s.progress.files_total = p.value("files_total", uint64_t{0});
        s.progress.bytes_done = p.value("bytes_done", uint64_t{0});
        s.progress.bytes_total = p.value("bytes_total", uint64_t{0});
        s.progress.elapsed_ms = p.value("elapsed_ms", uint64_t{0});
        s.progress.current_file = p.value("current_file", "");
    }
    return s;
}

bool ServiceIpcClient::trigger_run(const std::string& task_id, std::string& err_out, uint32_t timeout_ms) const {
    nlohmann::json req = {{"cmd", "run"}, {"task_id", task_id}};
    auto resp = send_json_line(req.dump(), timeout_ms, &err_out);
    if (!resp) return false;
    auto j = nlohmann::json::parse(*resp, nullptr, false);
    if (j.is_discarded() || !j.value("ok", false)) {
        err_out = j.is_object() ? j.value("error", "error desconocido") : "respuesta inválida";
        return false;
    }
    return true;
}

bool ServiceIpcClient::trigger_cancel(std::string& err_out, uint32_t timeout_ms) const {
    auto resp = send_json_line(R"({"cmd":"cancel"})", timeout_ms, &err_out);
    if (!resp) return false;
    auto j = nlohmann::json::parse(*resp, nullptr, false);
    return !j.is_discarded() && j.value("ok", false);
}

// ---- Windows SCM Service Dispatcher ----

namespace {
SERVICE_STATUS_HANDLE g_svc_status_handle = nullptr;
SERVICE_STATUS g_svc_status{};
HANDLE g_svc_stop_event = nullptr;

void report_svc_status(DWORD state, DWORD win32_exit_code = NO_ERROR, DWORD wait_hint = 0) {
    static DWORD checkpoint = 1;
    g_svc_status.dwCurrentState = state;
    g_svc_status.dwWin32ExitCode = win32_exit_code;
    g_svc_status.dwWaitHint = wait_hint;
    g_svc_status.dwControlsAccepted = (state == SERVICE_START_PENDING) ? 0 : (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN);
    g_svc_status.dwCheckPoint = (state == SERVICE_RUNNING || state == SERVICE_STOPPED) ? 0 : checkpoint++;
    if (g_svc_status_handle) SetServiceStatus(g_svc_status_handle, &g_svc_status);
}

void WINAPI service_ctrl_handler(DWORD ctrl) {
    if (ctrl == SERVICE_CONTROL_STOP || ctrl == SERVICE_CONTROL_SHUTDOWN) {
        report_svc_status(SERVICE_STOP_PENDING, NO_ERROR, 5000);
        if (g_svc_stop_event) SetEvent(g_svc_stop_event);
    }
}

void WINAPI service_main(DWORD, LPWSTR*) {
    g_svc_status_handle = RegisterServiceCtrlHandlerW(SERVICE_NAME, service_ctrl_handler);
    if (!g_svc_status_handle) return;

    g_svc_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_svc_status.dwServiceSpecificExitCode = 0;
    report_svc_status(SERVICE_START_PENDING, NO_ERROR, 5000);

    g_svc_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_svc_stop_event) {
        report_svc_status(SERVICE_STOPPED, GetLastError());
        return;
    }

    try {
        prepare_service_data();
        ServiceEngine engine(
            Store::service_db_path(),
            std::make_unique<HybridCredentialStore>(),
            DEFAULT_PIPE_NAME,
            true);
        engine.start();
        report_svc_status(SERVICE_RUNNING);

        WaitForSingleObject(g_svc_stop_event, INFINITE);

        // Windows must keep seeing progress while the running backup is cancelled.
        report_svc_status(SERVICE_STOP_PENDING, NO_ERROR, 5000);
        std::atomic<bool> stopped{false};
        std::thread stopper([&]() {
            engine.stop();
            stopped.store(true);
        });
        for (int i = 1; !stopped.load(); ++i) {
            Sleep(100);
            if (i % 10 == 0) report_svc_status(SERVICE_STOP_PENDING, NO_ERROR, 5000);
        }
        stopper.join();
    } catch (...) {
        CloseHandle(g_svc_stop_event);
        g_svc_stop_event = nullptr;
        report_svc_status(SERVICE_STOPPED, ERROR_EXCEPTION_IN_SERVICE);
        return;
    }

    CloseHandle(g_svc_stop_event);
    g_svc_stop_event = nullptr;
    report_svc_status(SERVICE_STOPPED);
}

BOOL WINAPI console_ctrl_handler(DWORD) {
    if (g_svc_stop_event) SetEvent(g_svc_stop_event);
    return TRUE;
}
} // namespace

int run_windows_service() {
    set_running_as_service(true);
    wchar_t svc_name_buf[] = L"AoniBackupService";
    SERVICE_TABLE_ENTRYW table[] = {
        {svc_name_buf, service_main},
        {nullptr, nullptr},
    };
    if (!StartServiceCtrlDispatcherW(table)) {
        return static_cast<int>(GetLastError());
    }
    return 0;
}

int run_service_console() {
    set_running_as_service(true);
    g_svc_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
    prepare_service_data();
    ServiceEngine engine(
        Store::service_db_path(),
        std::make_unique<HybridCredentialStore>(),
        DEFAULT_PIPE_NAME,
        true);
    engine.start();
    WaitForSingleObject(g_svc_stop_event, INFINITE);
    engine.stop();
    CloseHandle(g_svc_stop_event);
    g_svc_stop_event = nullptr;
    return 0;
}

} // namespace aoni
