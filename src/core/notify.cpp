#include "core/notify.hpp"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <sstream>
#include <vector>

namespace aoni {

namespace {

constexpr const char* kNotifySettingKey = "notifications";

std::string get_local_hostname() {
    wchar_t buf[256]{};
    DWORD size = 256;
    if (GetComputerNameW(buf, &size)) {
        return wide_to_utf8(std::wstring(buf, size));
    }
    return "localhost";
}

std::string fmt_winhttp_err(const char* prefix, DWORD err) {
    return std::string(prefix) + " (WinHTTP error " + std::to_string(err) + ")";
}

} // namespace

bool should_notify(NotifyLevel level, RunStatus status) {
    if (status == RunStatus::Running || status == RunStatus::Cancelled) return false;
    switch (level) {
        case NotifyLevel::Never:
            return false;
        case NotifyLevel::ErrorsOnly:
            return status == RunStatus::Failed;
        case NotifyLevel::ErrorsAndPartial:
            return status == RunStatus::Failed || status == RunStatus::Partial;
        case NotifyLevel::Always:
            return status == RunStatus::Success || status == RunStatus::Partial || status == RunStatus::Failed;
        default:
            return false;
    }
}

NotificationConfig load_notification_config(const Store& store) {
    NotificationConfig cfg;
    auto raw = store.get_setting(kNotifySettingKey);
    if (!raw || raw->empty()) return cfg;
    auto j = nlohmann::json::parse(*raw, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return cfg;

    cfg.desktop_toast = j.value("desktop_toast", true);
    int lv = j.value("level", static_cast<int>(NotifyLevel::ErrorsAndPartial));
    if (lv >= 0 && lv <= 3) cfg.level = static_cast<NotifyLevel>(lv);
    cfg.webhook_enabled = j.value("webhook_enabled", false);
    cfg.webhook_url = j.value("webhook_url", "");
    cfg.webhook_auth_header = j.value("webhook_auth_header", "");
    cfg.timeout_ms = std::clamp<uint32_t>(j.value("timeout_ms", 8000u), 1000u, 30000u);
    return cfg;
}

void save_notification_config(Store& store, const NotificationConfig& cfg) {
    nlohmann::json j = {
        {"desktop_toast", cfg.desktop_toast},
        {"level", static_cast<int>(cfg.level)},
        {"webhook_enabled", cfg.webhook_enabled},
        {"webhook_url", cfg.webhook_url},
        {"webhook_auth_header", cfg.webhook_auth_header},
        {"timeout_ms", cfg.timeout_ms},
    };
    store.set_setting(kNotifySettingKey, j.dump());
}

nlohmann::json build_webhook_payload(const TaskRunRecord& run, const std::string& hostname) {
    std::string st = run_status_str(run.status);
    std::string sum = run.summary.value_or(st);
    std::ostringstream text_ss;
    text_ss << "[AoniBackup] " << hostname << " — " << run.task_name << ": " << st << " (" << sum << ")";

    nlohmann::json dests = nlohmann::json::array();
    for (const auto& d : run.destination_results) {
        nlohmann::json jd = {
            {"repository_name", d.repository_name},
            {"status", run_status_str(d.status)},
            {"total_files", d.total_files},
            {"total_bytes", d.total_bytes},
            {"data_added_packed_bytes", d.data_added_packed_bytes},
            {"duration_ms", d.duration_ms},
        };
        if (d.error_message) jd["error"] = *d.error_message;
        dests.push_back(std::move(jd));
    }

    return {
        {"event", "backup_completed"},
        {"app", "AoniBackup"},
        {"hostname", hostname},
        {"task_id", run.task_id},
        {"task_name", run.task_name},
        {"run_id", run.id},
        {"status", st},
        {"summary", sum},
        {"started_at", run.started_at},
        {"finished_at", run.finished_at.value_or("")},
        {"text", text_ss.str()},
        {"destinations", std::move(dests)},
    };
}

WebhookSendResult send_webhook_json(
    const std::string& url,
    const nlohmann::json& payload,
    const std::string& auth_header,
    uint32_t timeout_ms) {
    WebhookSendResult res;
    if (url.empty()) {
        res.error = "La URL del webhook está vacía.";
        return res;
    }

    std::wstring wurl = utf8_to_wide(url);
    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwSchemeLength = static_cast<DWORD>(-1);
    uc.dwHostNameLength = static_cast<DWORD>(-1);
    uc.dwUrlPathLength = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);

    if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)) {
        res.error = fmt_winhttp_err("URL inválida", GetLastError());
        return res;
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS) {
        res.error = "El webhook debe usar http:// o https://.";
        return res;
    }

    std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring path(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength > 0) {
        path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    }
    if (path.empty()) path = L"/";

    HINTERNET h_session = WinHttpOpen(
        L"AoniBackup/1.0",
        WINHTTP_ACCESS_TYPE_NO_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (!h_session) {
        res.error = fmt_winhttp_err("WinHttpOpen falló", GetLastError());
        return res;
    }

    int t = static_cast<int>(std::clamp<uint32_t>(timeout_ms, 1000u, 30000u));
    WinHttpSetTimeouts(h_session, t, t, t, t);

    HINTERNET h_connect = WinHttpConnect(h_session, host.c_str(), uc.nPort, 0);
    if (!h_connect) {
        res.error = fmt_winhttp_err("WinHttpConnect falló", GetLastError());
        WinHttpCloseHandle(h_session);
        return res;
    }

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET h_req = WinHttpOpenRequest(
        h_connect, L"POST", path.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!h_req) {
        res.error = fmt_winhttp_err("WinHttpOpenRequest falló", GetLastError());
        WinHttpCloseHandle(h_connect);
        WinHttpCloseHandle(h_session);
        return res;
    }

    std::wstring headers = L"Content-Type: application/json; charset=utf-8\r\n";
    if (!auth_header.empty()) {
        headers += L"Authorization: " + utf8_to_wide(auth_header) + L"\r\n";
    }
    WinHttpAddRequestHeaders(
        h_req, headers.c_str(), static_cast<DWORD>(headers.size()),
        WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);

    std::string body = payload.dump();
    DWORD body_len = static_cast<DWORD>(body.size());
    BOOL ok = WinHttpSendRequest(
        h_req,
        WINHTTP_NO_ADDITIONAL_HEADERS, 0,
        body_len > 0 ? const_cast<char*>(body.data()) : WINHTTP_NO_REQUEST_DATA,
        body_len, body_len, 0);
    if (!ok) {
        res.error = fmt_winhttp_err("WinHttpSendRequest falló", GetLastError());
    } else if (!WinHttpReceiveResponse(h_req, nullptr)) {
        res.error = fmt_winhttp_err("WinHttpReceiveResponse falló", GetLastError());
    } else {
        DWORD status_code = 0;
        DWORD sz = sizeof(status_code);
        if (WinHttpQueryHeaders(
                h_req,
                WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX,
                &status_code, &sz, WINHTTP_NO_HEADER_INDEX)) {
            res.http_status = static_cast<int>(status_code);
            if (status_code >= 200 && status_code < 300) {
                res.ok = true;
            } else {
                res.error = "El servidor respondió HTTP " + std::to_string(status_code);
            }
        } else {
            res.error = fmt_winhttp_err("WinHttpQueryHeaders falló", GetLastError());
        }
    }

    WinHttpCloseHandle(h_req);
    WinHttpCloseHandle(h_connect);
    WinHttpCloseHandle(h_session);
    return res;
}

void dispatch_run_notifications(Store& store, const TaskRunRecord& run) {
    try {
        NotificationConfig cfg = load_notification_config(store);
        if (!cfg.webhook_enabled || cfg.webhook_url.empty()) return;
        if (!should_notify(cfg.level, run.status)) return;

        auto payload = build_webhook_payload(run, get_local_hostname());
        auto res = send_webhook_json(cfg.webhook_url, payload, cfg.webhook_auth_header, cfg.timeout_ms);
        if (res.ok) {
            store.append_log(run.id, "INFO", "Notificación webhook enviada (HTTP " + std::to_string(res.http_status) + ").");
        } else {
            store.append_log(run.id, "WARN", "No se pudo enviar notificación webhook: " + res.error);
        }
    } catch (...) {
        // Notification errors must never disrupt backup status.
    }
}

} // namespace aoni
