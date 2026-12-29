#include "core/monitor.hpp"
#include "core/crypto.hpp"

#include <windows.h>

#include <nlohmann/json.hpp>

namespace aoni {

namespace {
constexpr int MISSED_POLLS_BEFORE_ALERT = 3;
}

const wchar_t* monitor_pipe_sddl() {
    return L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;FR;;;IU)";
}

uint32_t monitor_pipe_mode() {
    return PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS;
}

std::string serialize_monitor_status(const MonitorStatus& s) {
    nlohmann::json j = {
        {"instance", s.instance},
        {"running", s.running},
        {"running_task", s.running_task},
        {"pct", s.pct},
        {"last_seq", s.last_seq},
        {"last_task", s.last_task},
        {"last_status", s.last_status},
        {"problem_seq", s.problem_seq},
        {"problem_task", s.problem_task},
        {"problem_status", s.problem_status},
    };
    return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

std::optional<MonitorStatus> parse_monitor_status(const std::string& json) {
    auto j = nlohmann::json::parse(json, nullptr, false);
    if (j.is_discarded() || !j.is_object() || !j.contains("instance")) return std::nullopt;
    try {
        MonitorStatus s;
        s.instance = j.value("instance", "");
        s.running = j.value("running", false);
        s.running_task = j.value("running_task", "");
        s.pct = j.value("pct", 0);
        s.last_seq = j.value("last_seq", uint64_t{0});
        s.last_task = j.value("last_task", "");
        s.last_status = j.value("last_status", "");
        s.problem_seq = j.value("problem_seq", uint64_t{0});
        s.problem_task = j.value("problem_task", "");
        s.problem_status = j.value("problem_status", "");
        return s;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

std::optional<MonitorStatus> read_monitor_status(const std::wstring& pipe_name, uint32_t timeout_ms) {
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (;;) {
        // SECURITY_ANONYMOUS: whoever serves the pipe cannot impersonate this user.
        pipe = CreateFileW(
            pipe_name.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
            SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_PIPE_BUSY || GetTickCount64() >= deadline) return std::nullopt;
        WaitNamedPipeW(pipe_name.c_str(), 100);
    }

    std::string body;
    char buf[4096];
    while (body.size() < 65536 && GetTickCount64() < deadline) {
        DWORD avail = 0;
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr)) break; // server closed: done
        if (avail == 0) {
            Sleep(5);
            continue;
        }
        DWORD got = 0;
        if (!ReadFile(pipe, buf, sizeof(buf), &got, nullptr) || got == 0) break;
        body.append(buf, got);
    }
    CloseHandle(pipe);
    return parse_monitor_status(body);
}

std::optional<MonitorAlert> MonitorTracker::update(const std::optional<MonitorStatus>& status) {
    if (!status) {
        current_.reset();
        if (++missed_polls_ == MISSED_POLLS_BEFORE_ALERT) {
            return MonitorAlert{
                "AoniBackup: el servicio no responde",
                "No se pueden consultar los respaldos. Verificá que AoniBackupService esté iniciado.",
                true};
        }
        return std::nullopt;
    }
    missed_polls_ = 0;
    current_ = status;

    const bool new_instance = status->instance != seen_instance_;
    if (new_instance) {
        seen_instance_ = status->instance;
        seen_problem_seq_ = 0;
    }
    if (status->problem_seq <= seen_problem_seq_) return std::nullopt;
    seen_problem_seq_ = status->problem_seq;

    // On first contact only report a problem that is still the latest result.
    if (new_instance && status->problem_seq != status->last_seq) return std::nullopt;

    const bool partial = status->problem_status == "partial";
    return MonitorAlert{
        partial ? "AoniBackup: respaldo parcial" : "AoniBackup: falló un respaldo",
        "Tarea \"" + status->problem_task + "\". Abrí AoniBackup para ver el detalle.",
        !partial};
}

std::string MonitorTracker::tooltip() const {
    if (!current_) return "AoniBackup: servicio sin respuesta";
    if (current_->running) {
        return "AoniBackup: respaldando " + current_->running_task + " (" + std::to_string(current_->pct) + "%)";
    }
    if (current_->last_seq == 0) return "AoniBackup: servicio activo";
    std::string result = current_->last_status == "success" ? "correcto"
        : current_->last_status == "partial" ? "parcial"
        : current_->last_status == "cancelled" ? "cancelado" : "con error";
    return "AoniBackup: " + current_->last_task + ", " + result;
}

} // namespace aoni
