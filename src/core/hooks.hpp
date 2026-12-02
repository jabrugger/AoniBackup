#pragma once

#include "core/models.hpp"

#include <optional>
#include <string>

namespace aoni {

struct HookContext {
    std::string task_id;
    std::string task_name;
    std::string run_id;
    std::string status;
};

enum class HookStatus { Ok, Partial, Failed, TimedOut };

struct HookOutcome {
    std::string command;
    HookStatus status = HookStatus::Failed;
    std::optional<int> exit_code;
    uint64_t duration_ms = 0;
};

HookOutcome run_hook(const HookConfig& hook, const HookContext& ctx);

} // namespace aoni
