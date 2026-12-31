#include "core/hooks.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace aoni {

namespace {
std::string replace_all(std::string s, const std::string& from, const std::string& to) {
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

std::string quote_arg(const std::string& arg) {
    if (arg.find_first_of(" \t\"") == std::string::npos) return arg;
    std::string out = "\"";
    for (char c : arg) {
        if (c == '"') out += "\\\"";
        else out.push_back(c);
    }
    out.push_back('"');
    return out;
}
} // namespace

HookOutcome run_hook(const HookConfig& hook, const HookContext& ctx, std::atomic<bool>* cancel_flag) {
    auto start_tp = std::chrono::steady_clock::now();

    std::string cmdline = quote_arg(hook.command);
    for (const auto& raw_arg : hook.args) {
        std::string a = raw_arg;
        a = replace_all(a, "{TASK_ID}", ctx.task_id);
        a = replace_all(a, "{TASK_NAME}", ctx.task_name);
        a = replace_all(a, "{RUN_ID}", ctx.run_id);
        a = replace_all(a, "{STATUS}", ctx.status);
        cmdline.push_back(' ');
        cmdline += quote_arg(a);
    }

    std::wstring wcmd = utf8_to_wide(cmdline);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, wcmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        throw std::runtime_error("CreateProcessW failed for hook '" + hook.command + "' (error " + std::to_string(GetLastError()) + ")");
    }

    const uint64_t deadline = GetTickCount64() + std::min<uint64_t>(hook.timeout_secs * 1000ULL, 0x7FFFFFFFULL);
    DWORD wait_res = WAIT_TIMEOUT;
    bool cancelled = false;
    for (;;) {
        const uint64_t now = GetTickCount64();
        wait_res = WaitForSingleObject(pi.hProcess, now < deadline ? static_cast<DWORD>(std::min<uint64_t>(deadline - now, 200)) : 0);
        if (wait_res != WAIT_TIMEOUT || now >= deadline) break;
        if (cancel_flag && cancel_flag->load()) {
            cancelled = true;
            break;
        }
    }

    HookOutcome out;
    out.command = hook.command;

    if (wait_res == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 1);
        out.status = cancelled ? HookStatus::Cancelled : HookStatus::TimedOut;
    } else {
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        int icode = static_cast<int>(code);
        out.exit_code = icode;
        if (icode == 0) {
            out.status = HookStatus::Ok;
        } else if (std::find(hook.partial_exit_codes.begin(), hook.partial_exit_codes.end(), icode) != hook.partial_exit_codes.end()) {
            out.status = HookStatus::Partial;
        } else {
            out.status = HookStatus::Failed;
        }
    }

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    out.duration_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_tp).count());
    return out;
}

} // namespace aoni
