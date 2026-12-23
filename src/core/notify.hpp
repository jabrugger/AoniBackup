#pragma once

#include "core/models.hpp"
#include "core/store.hpp"

#include <cstdint>
#include <string>

#include <nlohmann/json.hpp>

namespace aoni {

enum class NotifyLevel {
    Never = 0,
    ErrorsOnly = 1,
    ErrorsAndPartial = 2,
    Always = 3,
};

struct NotificationConfig {
    bool desktop_toast = true;
    NotifyLevel level = NotifyLevel::ErrorsAndPartial;
    bool webhook_enabled = false;
    std::string webhook_url;
    std::string webhook_auth_header;
    uint32_t timeout_ms = 8000;
};

struct WebhookSendResult {
    bool ok = false;
    int http_status = 0;
    std::string error;
};

bool should_notify(NotifyLevel level, RunStatus status);

NotificationConfig load_notification_config(const Store& store);
void save_notification_config(Store& store, const NotificationConfig& cfg);

nlohmann::json build_webhook_payload(const TaskRunRecord& run, const std::string& hostname);

WebhookSendResult send_webhook_json(
    const std::string& url,
    const nlohmann::json& payload,
    const std::string& auth_header = "",
    uint32_t timeout_ms = 8000);

/// Sends configured remote notifications (HTTP/JSON webhook) after a task run finishes
/// and records the outcome in the run log. Never throws.
void dispatch_run_notifications(Store& store, const TaskRunRecord& run);

} // namespace aoni
