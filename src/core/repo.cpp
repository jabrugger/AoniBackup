#include "core/repo.hpp"
#include "core/crypto.hpp"
#include "core/explorer_tree.hpp"
#include "core/service.hpp"
#include "core/store.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace aoni {

namespace fs = std::filesystem;

namespace {

constexpr const wchar_t* POLICY_FILE_NAME = L".aoni-policy.json";

std::string trim_cr_nl(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n')) s.pop_back();
    return s;
}

std::string trim_ws(std::string s) {
    size_t a = 0;
    while (a < s.size() && static_cast<unsigned char>(s[a]) <= ' ') ++a;
    size_t b = s.size();
    while (b > a && static_cast<unsigned char>(s[b - 1]) <= ' ') --b;
    return s.substr(a, b - a);
}

std::wstring quote_win_arg(const std::wstring& arg) {
    if (arg.empty()) return L"\"\"";
    bool need = false;
    for (wchar_t c : arg) {
        if (c == L' ' || c == L'\t' || c == L'\n' || c == L'\v' || c == L'"') {
            need = true;
            break;
        }
    }
    if (!need) return arg;

    std::wstring out;
    out.push_back(L'"');
    size_t bs = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++bs;
        } else if (c == L'"') {
            out.append(bs * 2 + 1, L'\\');
            out.push_back(L'"');
            bs = 0;
        } else {
            out.append(bs, L'\\');
            bs = 0;
            out.push_back(c);
        }
    }
    out.append(bs * 2, L'\\');
    out.push_back(L'"');
    return out;
}

std::wstring get_env_var(const wchar_t* name) {
    DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) return {};
    std::wstring out(needed, L'\0');
    DWORD got = GetEnvironmentVariableW(name, out.data(), needed);
    if (got == 0) return {};
    out.resize(got);
    return out;
}

std::wstring to_lower_w(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) {
        return static_cast<wchar_t>(towlower(c));
    });
    return s;
}

std::vector<wchar_t> build_engine_env(
    const std::string& repo_path,
    const std::string& password, const std::string& from_password = "") {
    std::vector<std::pair<std::wstring, std::wstring>> vars;

    auto set_or_replace = [&](const std::wstring& k, const std::wstring& v) {
        std::wstring kl = to_lower_w(k);
        for (auto& [ek, ev] : vars) {
            if (to_lower_w(ek) == kl) {
                ev = v;
                return;
            }
        }
        vars.emplace_back(k, v);
    };

    bool has_cache_dir = false;
    if (LPWCH raw = GetEnvironmentStringsW()) {
        const wchar_t* p = raw;
        while (*p) {
            std::wstring entry(p);
            p += entry.size() + 1;
            size_t eq = entry.find(L'=');
            if (eq == std::wstring::npos || eq == 0) {
                // Keep special drive-letter entries like "=C:=C:\..."
                if (!entry.empty()) vars.emplace_back(entry, L"");
                continue;
            }
            std::wstring k = entry.substr(0, eq);
            std::wstring v = entry.substr(eq + 1);
            if (to_lower_w(k) == L"restic_cache_dir" && !v.empty()) {
                has_cache_dir = true;
            }
            vars.emplace_back(std::move(k), std::move(v));
        }
        FreeEnvironmentStringsW(raw);
    }

    set_or_replace(L"RESTIC_REPOSITORY", utf8_to_wide(repo_path));
    set_or_replace(L"RESTIC_PASSWORD", utf8_to_wide(password));
    set_or_replace(L"RESTIC_PROGRESS_FPS", L"4");
    if (!from_password.empty()) set_or_replace(L"RESTIC_FROM_PASSWORD", utf8_to_wide(from_password));
    if (!has_cache_dir) {
        std::error_code ec;
        bool cache_set = false;
        if (is_running_as_service() || is_service_installed()) {
            fs::path svc_cache = Store::service_db_path().parent_path() / L"cache";
            fs::create_directories(svc_cache, ec);
            if (!ec) {
                set_or_replace(L"RESTIC_CACHE_DIR", svc_cache.wstring());
                cache_set = true;
            }
        }
        if (!cache_set) {
            ec.clear();
            fs::path cache_dir = fs::temp_directory_path(ec) / L"AoniBackup-Cache";
            if (!ec) {
                fs::create_directories(cache_dir, ec);
                set_or_replace(L"RESTIC_CACHE_DIR", cache_dir.wstring());
            }
        }
    }

    std::vector<wchar_t> block;
    for (const auto& [k, v] : vars) {
        if (!k.empty() && k.front() == L'=') {
            block.insert(block.end(), k.begin(), k.end());
            block.push_back(L'\0');
            continue;
        }
        block.insert(block.end(), k.begin(), k.end());
        block.push_back(L'=');
        block.insert(block.end(), v.begin(), v.end());
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
}

struct EngineExecResult {
    DWORD exit_code = 1;
    std::string stdout_data;
    std::string stderr_data;
    bool aborted_by_callback = false;
};

constexpr DWORD ENGINE_EXIT_LOCKED = 11;
constexpr DWORD ENGINE_EXIT_WRONG_PASSWORD = 12;

EngineExecResult run_engine_once(
    const std::string& repo_path,
    const std::string& password,
    const std::vector<std::string>& args,
    const std::function<bool(const char*, size_t)>& on_stdout_chunk = nullptr,
    std::atomic<bool>* cancel_flag = nullptr,
    const std::string& from_password = "",
    const std::function<void(uint32_t)>& release_locks_of_cancelled = nullptr) {
    fs::path exe = AoniRepo::engine_exe_path();
    std::wstring cmdline = quote_win_arg(exe.wstring());
    for (const auto& a : args) {
        cmdline.push_back(L' ');
        cmdline.append(quote_win_arg(utf8_to_wide(a)));
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE out_r = nullptr, out_w = nullptr;
    HANDLE err_r = nullptr, err_w = nullptr;
    if (!CreatePipe(&out_r, &out_w, &sa, 0)) {
        throw std::runtime_error("Failed to create stdout pipe");
    }
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);

    if (!CreatePipe(&err_r, &err_w, &sa, 0)) {
        CloseHandle(out_r);
        CloseHandle(out_w);
        throw std::runtime_error("Failed to create stderr pipe");
    }
    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);

    HANDLE nul_in = CreateFileW(
        L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
        &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

    auto env_block = build_engine_env(repo_path, password, from_password);
    ProcessJobGuard job;
    PROCESS_INFORMATION pi{};
    BOOL ok = FALSE;
    DWORD spawn_err = 0;

    {
        // Serialize inheritable handle setup + CreateProcessW across threads and
        // restrict inherited handles strictly to stdout/stderr/stdin via PROC_THREAD_ATTRIBUTE_HANDLE_LIST.
        static std::mutex g_spawn_mu;
        std::lock_guard<std::mutex> spawn_lk(g_spawn_mu);

        HANDLE inherit_list[3]{};
        size_t inherit_count = 0;
        inherit_list[inherit_count++] = out_w;
        inherit_list[inherit_count++] = err_w;
        if (nul_in != INVALID_HANDLE_VALUE) {
            inherit_list[inherit_count++] = nul_in;
        }

        SIZE_T attr_size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
        std::vector<uint8_t> attr_buf(attr_size);
        auto* attr_list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf.data());
        bool attr_ok = InitializeProcThreadAttributeList(attr_list, 1, 0, &attr_size) != FALSE;
        bool list_ok = attr_ok &&
                       UpdateProcThreadAttribute(
                           attr_list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                           inherit_list, inherit_count * sizeof(HANDLE), nullptr, nullptr) != FALSE;

        STARTUPINFOEXW six{};
        six.StartupInfo.cb = sizeof(six);
        six.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        six.StartupInfo.hStdInput = (nul_in != INVALID_HANDLE_VALUE) ? nul_in : nullptr;
        six.StartupInfo.hStdOutput = out_w;
        six.StartupInfo.hStdError = err_w;
        six.lpAttributeList = list_ok ? attr_list : nullptr;

        DWORD creation_flags = CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED;
        if (list_ok) creation_flags |= EXTENDED_STARTUPINFO_PRESENT;

        ok = CreateProcessW(
            exe.c_str(),
            cmdline.data(),
            nullptr,
            nullptr,
            TRUE,
            creation_flags,
            env_block.data(),
            nullptr,
            reinterpret_cast<LPSTARTUPINFOW>(&six),
            &pi);
        if (!ok) spawn_err = GetLastError();

        if (attr_ok) {
            DeleteProcThreadAttributeList(attr_list);
        }
    }

    CloseHandle(out_w);
    CloseHandle(err_w);
    if (nul_in != INVALID_HANDLE_VALUE) CloseHandle(nul_in);

    if (!ok) {
        CloseHandle(out_r);
        CloseHandle(err_r);
        throw std::runtime_error(
            "No se pudo ejecutar el motor de backup (" + wide_to_utf8(exe.wstring()) +
            ", error Win32 " + std::to_string(spawn_err) + ")");
    }

    // Bind child process to kill-on-close Job Object before resuming so it can never be orphaned.
    if (job.valid()) {
        (void)job.assign(pi.hProcess);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    EngineExecResult res;
    std::string err_buf;
    std::thread err_thread([err_r, &err_buf]() {
        char buf[4096];
        DWORD n = 0;
        while (ReadFile(err_r, buf, sizeof(buf), &n, nullptr) && n > 0) {
            err_buf.append(buf, buf + n);
        }
        CloseHandle(err_r);
    });

    std::atomic<bool> child_done{false};
    std::atomic<bool> cancelled{false};
    std::thread cancel_thread;
    if (cancel_flag) {
        cancel_thread = std::thread([proc = pi.hProcess, cancel_flag, &child_done, &cancelled]() {
            while (!child_done.load(std::memory_order_relaxed)) {
                if (cancel_flag->load(std::memory_order_relaxed)) {
                    cancelled.store(true, std::memory_order_relaxed);
                    TerminateProcess(proc, 130);
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        });
    }

    bool aborted = false;
    std::vector<char> buf(65536);

    for (;;) {
        DWORD n = 0;
        if (!ReadFile(out_r, buf.data(), static_cast<DWORD>(buf.size()), &n, nullptr) || n == 0) {
            break;
        }
        if (on_stdout_chunk) {
            if (!on_stdout_chunk(buf.data(), static_cast<size_t>(n))) {
                aborted = true;
                TerminateProcess(pi.hProcess, 0);
                break;
            }
        } else {
            res.stdout_data.append(buf.data(), n);
        }
    }

    child_done.store(true, std::memory_order_relaxed);
    if (cancel_thread.joinable()) cancel_thread.join();

    CloseHandle(out_r);
    // A killed process can take a while to end, and its lock must not be touched before that.
    const bool exited =
        WaitForSingleObject(pi.hProcess, cancelled.load() ? 30000 : 5000) == WAIT_OBJECT_0;
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    if (err_thread.joinable()) err_thread.join();

    if (cancelled.load(std::memory_order_relaxed)) {
        // Before closing the handle, so that no other process can have taken the id yet.
        if (exited && release_locks_of_cancelled) release_locks_of_cancelled(pi.dwProcessId);
        CloseHandle(pi.hProcess);
        throw BackupCancelledError();
    }
    CloseHandle(pi.hProcess);

    res.exit_code = exit_code;
    res.stderr_data = trim_ws(std::move(err_buf));
    res.aborted_by_callback = aborted;
    return res;
}

void release_stale_locks(const std::string& repo_path, const std::string& password, uint32_t killed_pid = 0);

/// Runs the engine and recovers from the locks that a killed process leaves behind: when the
/// repository is locked, stale locks are released and the command waits for the live ones.
EngineExecResult run_engine_raw(
    const std::string& repo_path,
    const std::string& password,
    const std::vector<std::string>& args,
    const std::function<bool(const char*, size_t)>& on_stdout_chunk = nullptr,
    std::atomic<bool>* cancel_flag = nullptr,
    const std::string& from_password = "",
    const std::function<void(uint32_t)>& release_other_locks = nullptr) {
    auto release = [&](uint32_t killed_pid) {
        try { release_stale_locks(repo_path, password, killed_pid); } catch (const std::exception&) {}
        if (release_other_locks) release_other_locks(killed_pid);
    };
    auto run = [&](const std::vector<std::string>& a) {
        // A killed process leaves its lock, and other computers cannot tell that it is stale.
        return run_engine_once(repo_path, password, a, on_stdout_chunk, cancel_flag, from_password, release);
    };
    auto res = run(args);
    if (res.exit_code != ENGINE_EXIT_LOCKED) return res;
    release(0);

    // Only cancellable commands may wait long for another computer.
    std::vector<std::string> retry = {"--retry-lock", cancel_flag ? "10m" : "1m"};
    retry.insert(retry.end(), args.begin(), args.end());
    return run(retry);
}

std::string engine_error(const std::string& prefix, const EngineExecResult& res) {
    const std::string detail = res.stderr_data.empty() ? "exit " + std::to_string(res.exit_code) : res.stderr_data;
    if (res.exit_code == ENGINE_EXIT_LOCKED) {
        return prefix + ": el destino está en uso por otro proceso o equipo. " + detail;
    }
    return prefix + ": " + detail;
}

EngineExecResult run_engine_lines(
    const std::string& repo_path,
    const std::string& password,
    const std::vector<std::string>& args,
    const std::function<void(const std::string&)>& on_line,
    std::atomic<bool>* cancel_flag = nullptr) {
    std::string pending;
    auto res = run_engine_raw(
        repo_path, password, args,
        [&](const char* data, size_t len) -> bool {
            pending.append(data, len);
            size_t start = 0;
            for (;;) {
                size_t nl = pending.find('\n', start);
                if (nl == std::string::npos) break;
                std::string line = trim_cr_nl(pending.substr(start, nl - start));
                if (!line.empty() && on_line) on_line(line);
                start = nl + 1;
            }
            if (start > 0) pending.erase(0, start);
            return true;
        },
        cancel_flag);
    std::string tail = trim_cr_nl(pending);
    if (!tail.empty() && on_line) on_line(tail);
    return res;
}

// Parse RFC3339 timestamp (`2026-12-28T09:15:30.123456789-03:00` or `...Z`) to UTC Unix seconds + nanos.
std::pair<int64_t, int64_t> parse_rfc3339(const std::string& s) {
    if (s.size() < 19) return {0, 0};
    auto dig = [&](size_t pos, size_t len) -> int {
        int v = 0;
        for (size_t i = 0; i < len && pos + i < s.size(); ++i) {
            char c = s[pos + i];
            if (c < '0' || c > '9') return -1;
            v = v * 10 + (c - '0');
        }
        return v;
    };

    int year = dig(0, 4);
    int mon = dig(5, 2);
    int day = dig(8, 2);
    int hour = dig(11, 2);
    int min = dig(14, 2);
    int sec = dig(17, 2);
    if (year < 1970 || mon < 1 || mon > 12 || day < 1 || day > 31 || hour < 0 || min < 0 || sec < 0) {
        return {0, 0};
    }

    size_t idx = 19;
    int64_t frac_ns = 0;
    if (idx < s.size() && s[idx] == '.') {
        ++idx;
        int64_t mult = 100000000LL;
        while (idx < s.size() && s[idx] >= '0' && s[idx] <= '9') {
            if (mult > 0) {
                frac_ns += (s[idx] - '0') * mult;
                mult /= 10;
            }
            ++idx;
        }
    }

    int tz_offset_secs = 0;
    if (idx < s.size() && (s[idx] == '+' || s[idx] == '-')) {
        int sign = (s[idx] == '+') ? 1 : -1;
        ++idx;
        int tzh = dig(idx, 2);
        int tzm = 0;
        if (idx + 3 < s.size() && s[idx + 2] == ':') tzm = dig(idx + 3, 2);
        else if (idx + 2 < s.size()) tzm = dig(idx + 2, 2);
        if (tzh >= 0 && tzm >= 0) {
            tz_offset_secs = sign * (tzh * 3600 + tzm * 60);
        }
    }

    std::tm tm_utc{};
    tm_utc.tm_year = year - 1900;
    tm_utc.tm_mon = mon - 1;
    tm_utc.tm_mday = day;
    tm_utc.tm_hour = hour;
    tm_utc.tm_min = min;
    tm_utc.tm_sec = sec;
    int64_t unix_sec = static_cast<int64_t>(_mkgmtime(&tm_utc)) - tz_offset_secs;
    if (unix_sec < 0) unix_sec = 0;
    return {unix_sec, frac_ns};
}

int64_t parse_rfc3339_to_unix(const std::string& s) {
    return parse_rfc3339(s).first;
}

int64_t parse_rfc3339_to_ns(const std::string& s) {
    auto [sec, ns] = parse_rfc3339(s);
    if (sec <= 0) return 0;
    return sec * 1000000000LL + ns;
}

std::string to_restic_path(const std::string& file_path) {
    std::string p = file_path;
    std::replace(p.begin(), p.end(), '\\', '/');
    if (p.empty()) return "/";
    if (p.front() != '/') p.insert(p.begin(), '/');
    return p;
}

std::string strip_leading_slash(std::string p) {
    std::replace(p.begin(), p.end(), '\\', '/');
    while (!p.empty() && p.front() == '/') p.erase(p.begin());
    return p;
}

// Escape glob metacharacters (`[`, `*`, `?`) for restic CLI pattern flags (`--include`).
// Backslash escaping is rejected on Windows in restic 0.20.0, so use character classes.
std::string escape_restic_glob_literal_impl(const std::string& restic_path) {
    std::string out;
    out.reserve(restic_path.size() + 8);
    for (char c : restic_path) {
        if (c == '[') out += "[[]";
        else if (c == '*') out += "[*]";
        else if (c == '?') out += "[?]";
        else out.push_back(c);
    }
    return out;
}

std::string escape_restic_exclude_file_dollars_impl(const std::string& pattern) {
    std::string out;
    out.reserve(pattern.size() + 4);
    for (char c : pattern) {
        if (c == '$') out += "$$";
        else out.push_back(c);
    }
    return out;
}

std::string sanitize_tag_value(std::string v) {
    std::replace(v.begin(), v.end(), ',', ';');
    std::replace(v.begin(), v.end(), '\r', ' ');
    std::replace(v.begin(), v.end(), '\n', ' ');
    return v;
}

std::string compression_mode_for_level(int zstd_level) {
    if (zstd_level <= 0) return "off";
    if (zstd_level >= 10) return "max";
    return "auto";
}

void write_policy_file(const std::string& repo_path, bool append_only) {
    fs::path p = fs::path(utf8_to_wide(repo_path)) / POLICY_FILE_NAME;
    nlohmann::json doc = {{"append_only", append_only}};
    std::string dump = doc.dump(2);
    fs::path tmp = p;
    tmp += L".tmp";
    {
        std::ofstream os(tmp, std::ios::binary | std::ios::trunc);
        if (!os) throw std::runtime_error("No se pudo escribir política local del repositorio.");
        os.write(dump.data(), static_cast<std::streamsize>(dump.size()));
    }
    if (!MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::error_code ec;
        fs::remove(tmp, ec);
        throw std::runtime_error("No se pudo actualizar política local del repositorio.");
    }
}

bool read_policy_append_only(const std::string& repo_path) {
    fs::path p = fs::path(utf8_to_wide(repo_path)) / POLICY_FILE_NAME;
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return false;
    std::ifstream is(p, std::ios::binary);
    if (!is) return false;
    auto j = nlohmann::json::parse(is, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return false;
    return j.value("append_only", false);
}

struct TempFileGuard {
    fs::path path;
    ~TempFileGuard() {
        if (!path.empty()) {
            std::error_code ec;
            fs::remove(path, ec);
        }
    }
};

// Collect scoped patterns from any `.aoniignore` files inside `sources` into a temp exclude file.
TempFileGuard build_aoniignore_exclude_file(const std::vector<std::string>& sources) {
    std::vector<std::string> patterns;
    std::error_code ec;

    auto scan_dir = [&](auto&& self, const fs::path& dir) -> void {
        fs::path ig = dir / L".aoniignore";
        std::error_code iec;
        if (fs::is_regular_file(ig, iec)) {
            std::ifstream is(ig, std::ios::binary);
            std::string dir_str = wide_to_utf8(dir.wstring());
            while (!dir_str.empty() && (dir_str.back() == '\\' || dir_str.back() == '/')) {
                dir_str.pop_back();
            }
            std::string dir_esc = escape_restic_exclude_file_dollars_impl(escape_restic_glob_literal_impl(dir_str));
            std::string line;
            while (std::getline(is, line)) {
                std::string t = trim_ws(line);
                if (t.empty() || t.front() == '#') continue;
                std::replace(t.begin(), t.end(), '/', '\\');
                if (t.find('\\') != std::string::npos) {
                    while (!t.empty() && t.front() == '\\') t.erase(t.begin());
                    std::string t_esc = escape_restic_exclude_file_dollars_impl(t);
                    patterns.push_back(dir_esc + "\\" + t_esc);
                } else {
                    std::string t_esc = escape_restic_exclude_file_dollars_impl(t);
                    patterns.push_back(dir_esc + "\\" + t_esc);
                    patterns.push_back(dir_esc + "\\**\\" + t_esc);
                }
            }
        }

        std::error_code dec;
        fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, dec);
        if (dec) return;
        for (const auto& entry : it) {
            std::error_code tec;
            if (entry.is_symlink(tec)) continue;
            if (entry.is_directory(tec) && !tec) {
                self(self, entry.path());
            }
        }
    };

    for (const auto& s : sources) {
        fs::path p(utf8_to_wide(s));
        if (fs::is_directory(p, ec) && !ec) {
            scan_dir(scan_dir, p);
        }
    }

    TempFileGuard guard;
    if (patterns.empty()) return guard;
    fs::path tmp = fs::temp_directory_path(ec) / utf8_to_wide("aoni-ignore-" + generate_uuid_v4() + ".txt");
    if (ec) return guard;
    std::ofstream os(tmp, std::ios::binary | std::ios::trunc);
    if (!os) return guard;
    for (const auto& pat : patterns) {
        os << pat << "\n";
    }
    os.flush();
    guard.path = std::move(tmp);
    return guard;
}

SnapshotSummary parse_snapshot_summary_json(const nlohmann::json& j) {
    SnapshotSummary s;
    s.id = j.value("id", "");
    s.short_id = j.value("short_id", s.id.substr(0, std::min<size_t>(8, s.id.size())));
    s.tree_id = j.value("tree", "");
    s.time_utc = j.value("time", "");
    s.time_unix = parse_rfc3339_to_unix(s.time_utc);
    s.hostname = j.value("hostname", "");
    if (j.contains("paths") && j["paths"].is_array()) {
        s.sources = j["paths"].get<std::vector<std::string>>();
    }
    if (j.contains("tags") && j["tags"].is_array()) {
        s.tags = j["tags"].get<std::vector<std::string>>();
        for (const auto& t : s.tags) {
            if (t.rfind("task:", 0) == 0 && s.task_id.empty()) {
                s.task_id = t.substr(5);
            } else if (t.rfind("taskname:", 0) == 0 && s.task_name.empty()) {
                s.task_name = t.substr(9);
            }
        }
    }
    if (j.contains("summary") && j["summary"].is_object()) {
        const auto& sm = j["summary"];
        s.total_files = sm.value("total_files_processed", uint64_t{0});
        s.total_bytes = sm.value("total_bytes_processed", uint64_t{0});
    }
    return s;
}

} // namespace

std::string escape_restic_glob_literal(const std::string& literal_path) {
    return escape_restic_glob_literal_impl(literal_path);
}

std::string escape_restic_exclude_file_dollars(const std::string& pattern) {
    return escape_restic_exclude_file_dollars_impl(pattern);
}

std::string escape_restic_exclude_file_literal(const std::string& literal_path) {
    return escape_restic_exclude_file_dollars_impl(escape_restic_glob_literal_impl(literal_path));
}

std::vector<std::string> default_windows_exclude_presets() {
    return {
        "$RECYCLE.BIN",
        "System Volume Information",
        "pagefile.sys",
        "hiberfil.sys",
        "swapfile.sys",
        "*.tmp",
        "*.temp",
        "Thumbs.db",
        "desktop.ini",
        "*/Temp/*",
        "*/Cache/*",
    };
}

ProcessJobGuard::ProcessJobGuard() {
    HANDLE j = CreateJobObjectW(nullptr, nullptr);
    if (!j) return;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(j, JobObjectExtendedLimitInformation, &info, sizeof(info))) {
        CloseHandle(j);
        return;
    }
    job_ = j;
}

ProcessJobGuard::~ProcessJobGuard() {
    close();
}

ProcessJobGuard::ProcessJobGuard(ProcessJobGuard&& other) noexcept : job_(other.job_) {
    other.job_ = nullptr;
}

ProcessJobGuard& ProcessJobGuard::operator=(ProcessJobGuard&& other) noexcept {
    if (this != &other) {
        close();
        job_ = other.job_;
        other.job_ = nullptr;
    }
    return *this;
}

bool ProcessJobGuard::assign(void* process_handle) const {
    if (!job_ || !process_handle) return false;
    return AssignProcessToJobObject(static_cast<HANDLE>(job_), static_cast<HANDLE>(process_handle)) != FALSE;
}

void ProcessJobGuard::close() noexcept {
    if (job_) {
        CloseHandle(static_cast<HANDLE>(job_));
        job_ = nullptr;
    }
}

EngineProcessIsolationInfo AoniRepo::process_isolation_info() {
    return {true, true};
}

fs::path AoniRepo::engine_exe_path() {
    // 1. Explicit env override (authoritative when set — fails loudly if missing)
    std::wstring env_path = get_env_var(L"AONI_ENGINE_PATH");
    if (!env_path.empty()) {
        std::error_code ec;
        fs::path p(env_path);
        if (fs::is_regular_file(p, ec)) return p;
        throw std::runtime_error(
            "AONI_ENGINE_PATH apunta a un ejecutable inexistente: " + wide_to_utf8(env_path));
    }

    // 2. Relative to current executable directory
    wchar_t mod_buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, mod_buf, MAX_PATH);
    if (n > 0) {
        fs::path exe_dir = fs::path(std::wstring(mod_buf, n)).parent_path();
        std::error_code ec;
        const fs::path candidates[] = {
            exe_dir / L"restic.exe",
            exe_dir / L"bin" / L"restic.exe",
            exe_dir / L".." / L"vendor" / L"bin" / L"restic.exe",
        };
        for (const auto& c : candidates) {
            if (fs::is_regular_file(c, ec)) return c;
        }
    }

    // 3. System PATH fallback
    wchar_t found[MAX_PATH]{};
    DWORD len = SearchPathW(nullptr, L"restic.exe", nullptr, MAX_PATH, found, nullptr);
    if (len > 0 && len < MAX_PATH) {
        return fs::path(std::wstring(found, len));
    }

    throw std::runtime_error(
        "No se encontró el motor de backup (restic.exe) junto a la aplicación ni en PATH.");
}

void AoniRepo::init(
    const std::string& repo_path, const std::string& password, int zstd_level, const AoniRepo* same_chunks_as) {
    (void)zstd_level;
    fs::path root(utf8_to_wide(repo_path));
    std::error_code ec;
    if (fs::is_regular_file(root / L"config", ec)) {
        throw std::runtime_error("Repository already initialized at: " + repo_path);
    }
    fs::create_directories(root, ec);

    std::vector<std::string> args = {"init", "--repository-version", "2"};
    if (same_chunks_as) {
        args.insert(args.end(), {"--copy-chunker-params", "--from-repo", same_chunks_as->repo_path_});
    }
    auto res = run_engine_raw(
        repo_path, password, args, nullptr, nullptr, same_chunks_as ? same_chunks_as->password_ : "",
        [&](uint32_t killed_pid) {
            if (!same_chunks_as) return;
            try {
                release_stale_locks(same_chunks_as->repo_path_, same_chunks_as->password_, killed_pid);
            } catch (const std::exception&) {}
        });
    if (res.exit_code != 0) {
        throw std::runtime_error(
            "No se pudo inicializar el repositorio: " +
            (res.stderr_data.empty() ? ("exit " + std::to_string(res.exit_code)) : res.stderr_data));
    }
}

std::unique_ptr<AoniRepo> AoniRepo::open(const std::string& repo_path, const std::string& password, int zstd_level) {
    fs::path root(utf8_to_wide(repo_path));
    std::error_code ec;
    if (!fs::is_regular_file(root / L"config", ec)) {
        if (fs::is_regular_file(root / L"config.json", ec)) {
            throw std::runtime_error(
                "Este destino usa el formato experimental anterior (config.json) y no es compatible con el motor actual.");
        }
        throw std::runtime_error("Repositorio no válido (falta archivo config): " + repo_path);
    }

    // The config never changes, so reading it needs no lock.
    auto res = run_engine_once(repo_path, password, {"cat", "config", "--no-lock"});
    if (res.exit_code != 0) {
        throw std::runtime_error(engine_error(
            res.exit_code == ENGINE_EXIT_WRONG_PASSWORD
                ? "Clave de recuperación inválida"
                : "No se pudo abrir el repositorio",
            res));
    }

    auto cfg = nlohmann::json::parse(res.stdout_data, nullptr, false);
    if (cfg.is_discarded() || !cfg.is_object()) {
        throw std::runtime_error("Configuración de repositorio corrupta o ilegible.");
    }

    auto repo = std::make_unique<AoniRepo>();
    repo->repo_path_ = repo_path;
    repo->repo_id_ = cfg.value("id", "");
    repo->chunker_polynomial_ = cfg.value("chunker_polynomial", "");
    repo->password_ = password;
    repo->zstd_level_ = std::clamp(zstd_level, 0, 22);
    repo->append_only_ = read_policy_append_only(repo_path);
    return repo;
}

void AoniRepo::set_append_only(bool enabled) {
    write_policy_file(repo_path_, enabled);
    append_only_ = enabled;
}

namespace {

std::vector<RepoLockInfo> read_locks(const std::string& repo_path, const std::string& password) {
    auto res = run_engine_once(repo_path, password, {"list", "locks", "--no-lock"});
    if (res.exit_code != 0) {
        throw std::runtime_error("Error listando locks: " + res.stderr_data);
    }
    std::vector<RepoLockInfo> out;
    std::istringstream iss(res.stdout_data);
    std::string line;
    while (std::getline(iss, line)) {
        std::string lid = trim_ws(line);
        if (lid.empty()) continue;
        RepoLockInfo li;
        li.id = lid;
        auto cat = run_engine_once(repo_path, password, {"cat", "lock", lid, "--no-lock"});
        if (cat.exit_code == 0) {
            auto j = nlohmann::json::parse(cat.stdout_data, nullptr, false);
            if (!j.is_discarded() && j.is_object()) {
                li.exclusive = j.value("exclusive", false);
                li.hostname = j.value("hostname", "");
                li.pid = j.value("pid", uint32_t{0});
                li.created_unix = parse_rfc3339_to_unix(j.value("time", ""));
            }
        }
        out.push_back(std::move(li));
    }
    return out;
}

bool held_by_this_computer(const RepoLockInfo& lock) {
    wchar_t host[256]{};
    DWORD host_len = 256;
    return GetComputerNameExW(ComputerNamePhysicalDnsHostname, host, &host_len) &&
           to_lower_w(host) == to_lower_w(utf8_to_wide(lock.hostname));
}

// The engine writes a lock under a temporary name and then renames it. A kill in between leaves a
// file that it neither lists nor removes. A live writer renames it at once and holds it open until
// then, which makes the removal fail; if it still lost the file, the engine writes it again.
void remove_abandoned_temp_locks(const fs::path& locks_dir) {
    std::vector<fs::path> found;
    std::error_code ec;
    for (fs::directory_iterator it(locks_dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().filename().wstring().find(L"-tmp-") != std::wstring::npos) found.push_back(it->path());
    }
    if (found.empty()) return;
    std::this_thread::sleep_for(std::chrono::seconds(1));
    for (const auto& file : found) fs::remove(file, ec);
}

void remove_lock_file(const fs::path& file) {
    SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_NORMAL); // the engine writes them read-only
    // An antivirus that is scanning the new file holds it for a moment.
    for (int attempt = 0; attempt < 20; ++attempt) {
        if (DeleteFileW(file.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

// The engine takes a process it may not open for a dead one, so an unprivileged `unlock` would
// remove the lock of a backup that the service is running right now.
bool held_by_inaccessible_process(const RepoLockInfo& lock) {
    if (!held_by_this_computer(lock)) return false;
    if (now_unix_secs() - lock.created_unix > 30 * 60) return false; // stale by age for the engine
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, lock.pid);
    if (process) {
        CloseHandle(process);
        return false;
    }
    return GetLastError() == ERROR_ACCESS_DENIED;
}

// `killed_pid` is an engine process that we ended and that has already exited. Its locks are removed
// here: the engine's `unlock` keeps them while anything still holds a handle to the process, or once
// Windows has given its id to another one, which can be the `unlock` itself.
void release_stale_locks(const std::string& repo_path, const std::string& password, uint32_t killed_pid) {
    const fs::path locks_dir = fs::path(utf8_to_wide(repo_path)) / L"locks";
    if (killed_pid) remove_abandoned_temp_locks(locks_dir);
    auto locks = read_locks(repo_path, password);
    if (killed_pid) {
        std::erase_if(locks, [&](const RepoLockInfo& lock) {
            if (lock.pid != killed_pid || !held_by_this_computer(lock)) return false;
            remove_lock_file(locks_dir / utf8_to_wide(lock.id));
            return true;
        });
    }
    if (locks.empty() || std::any_of(locks.begin(), locks.end(), held_by_inaccessible_process)) return;
    auto res = run_engine_once(repo_path, password, {"unlock"});
    if (res.exit_code != 0) {
        throw std::runtime_error("Error liberando locks obsoletos: " + res.stderr_data);
    }
}

} // namespace

std::vector<RepoLockInfo> AoniRepo::list_active_locks() const {
    return read_locks(repo_path_, password_);
}

void AoniRepo::unlock_stale_locks() const {
    release_stale_locks(repo_path_, password_);
}

BackupReport AoniRepo::backup(
    const std::vector<std::string>& sources,
    const std::vector<std::string>& excludes,
    const std::vector<std::string>& tags,
    const std::string& task_id,
    const std::string& task_name,
    const ProgressCallback& on_progress,
    std::atomic<bool>* cancel_flag,
    const std::string& destination_name,
    bool use_vss) {
    if (sources.empty()) {
        throw std::runtime_error("No source paths provided for backup");
    }
    for (const auto& source : sources) {
        if (source.starts_with("\\\\") || source.starts_with("//")) {
            throw std::runtime_error("El motor de Windows no puede restaurar una raíz UNC. Prepará una copia local del origen.");
        }
    }

    auto start_tp = std::chrono::steady_clock::now();
    std::vector<std::string> args = {
        "backup",
        "--json",
        "--compression", compression_mode_for_level(zstd_level_),
    };

    if (use_vss) {
        args.push_back("--use-fs-snapshot");
    }

    // Tagging
    auto add_tag = [&](const std::string& t) {
        if (t.empty()) return;
        args.push_back("--tag");
        args.push_back(sanitize_tag_value(t));
    };
    if (!task_id.empty()) add_tag("task:" + task_id);
    if (!task_name.empty()) add_tag("taskname:" + task_name);
    for (const auto& t : tags) {
        if (!task_id.empty() && t == ("task:" + task_id)) continue;
        add_tag(t);
    }

    // Exclusions + scoped `.aoniignore`
    for (const auto& ex : excludes) {
        if (ex.empty()) continue;
        args.push_back("--iexclude");
        args.push_back(ex);
    }
    TempFileGuard ignore_file = build_aoniignore_exclude_file(sources);
    if (!ignore_file.path.empty()) {
        args.push_back("--iexclude-file");
        args.push_back(wide_to_utf8(ignore_file.path.wstring()));
    }

    // Sources
    for (const auto& s : sources) {
        args.push_back(s);
    }

    BackupReport report;
    uint64_t error_events = 0;

    auto record_error_item = [&](const std::string& item) {
        if (item.empty() || report.failed_files.size() >= 10) return;
        if (std::find(report.failed_files.begin(), report.failed_files.end(), item) == report.failed_files.end()) {
            report.failed_files.push_back(item);
        }
    };

    auto handle_line = [&](const std::string& line) {
        auto j = nlohmann::json::parse(line, nullptr, false);
        if (j.is_discarded() || !j.is_object()) return;
        std::string mtype = j.value("message_type", "");

        if (mtype == "status") {
            if (!on_progress) return;
            BackupProgress p;
            p.destination_name = destination_name;
            p.files_done = j.value("files_done", uint64_t{0});
            p.files_total = j.value("total_files", uint64_t{0});
            p.bytes_done = j.value("bytes_done", uint64_t{0});
            p.bytes_total = j.value("total_bytes", uint64_t{0});
            p.elapsed_ms = static_cast<uint64_t>(j.value("seconds_elapsed", 0.0) * 1000.0);
            if (j.contains("current_files") && j["current_files"].is_array() && !j["current_files"].empty()) {
                p.current_file = j["current_files"][0].get<std::string>();
            }
            on_progress(p);
        } else if (mtype == "error") {
            ++error_events;
            record_error_item(j.value("item", ""));
        } else if (mtype == "summary") {
            report.snapshot_id = j.value("snapshot_id", "");
            report.files_new = j.value("files_new", uint64_t{0});
            report.files_changed = j.value("files_changed", uint64_t{0});
            report.files_unmodified = j.value("files_unmodified", uint64_t{0});
            report.total_files_processed = j.value("total_files_processed", uint64_t{0});
            report.total_bytes_processed = j.value("total_bytes_processed", uint64_t{0});
            report.data_added_bytes = j.value("data_added", uint64_t{0});
            report.data_added_packed_bytes = j.value("data_added_packed", uint64_t{0});
            report.duration_ms = static_cast<uint64_t>(j.value("total_duration", 0.0) * 1000.0);
        }
    };

    auto res = run_engine_lines(repo_path_, password_, args, handle_line, cancel_flag);

    // restic emits JSON error events on stderr during backup.
    if (!res.stderr_data.empty()) {
        std::istringstream err_iss(res.stderr_data);
        std::string eline;
        while (std::getline(err_iss, eline)) {
            std::string trimmed = trim_ws(eline);
            if (!trimmed.empty() && trimmed.front() == '{') {
                handle_line(trimmed);
            }
        }
    }

    // Exit code 3 = partial backup (some source files/folders could not be read).
    const bool is_partial_backup = (res.exit_code == 3) || (error_events > 0);
    if (res.exit_code != 0 && res.exit_code != 3) {
        throw std::runtime_error(engine_error("Error en backup", res));
    }

    if (report.snapshot_id.empty()) {
        throw std::runtime_error(
            "El motor finalizó sin devolver snapshot_id. " + res.stderr_data);
    }

    if (is_partial_backup) {
        report.files_failed = std::max<uint64_t>(1, error_events);
        // CRITICAL: Always tag partial snapshots on disk so retention never treats them as clean!
        // `restic tag` replaces the snapshot and produces a NEW snapshot ID; capture it before reading tree_id.
        if (std::find(tags.begin(), tags.end(), "partial") == tags.end()) {
            try {
                report.snapshot_id = change_snapshot_tag(report.snapshot_id, "partial", true);
            } catch (const std::exception& ex) {
                report.tag_error = ex.what(); // the data is safe: the caller remembers it is partial
            }
        }
    }

    // Fetch exact Merkle tree ID from snapshot metadata.
    auto snap_res = run_engine_raw(repo_path_, password_, {"snapshots", report.snapshot_id, "--json"});
    if (snap_res.exit_code == 0) {
        auto arr = nlohmann::json::parse(snap_res.stdout_data, nullptr, false);
        if (!arr.is_discarded() && arr.is_array() && !arr.empty()) {
            report.tree_id = arr[0].value("tree", "");
        }
    }

    if (report.duration_ms == 0) {
        report.duration_ms = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_tp).count());
    }
    report.repo_size_bytes = dir_size_bytes(fs::path(utf8_to_wide(repo_path_)));
    return report;
}

std::string AoniRepo::change_snapshot_tag(const std::string& id, const std::string& tag, bool add) const {
    auto result = run_engine_raw(repo_path_, password_, {"tag", add ? "--add" : "--remove", tag, "--json", id});
    if (result.exit_code != 0) throw std::runtime_error(engine_error("Error al etiquetar snapshot", result));
    std::istringstream lines(result.stdout_data);
    std::string line;
    while (std::getline(lines, line)) {
        auto j = nlohmann::json::parse(line, nullptr, false);
        if (j.is_object() && j.value("message_type", "") == "changed") {
            auto updated = j.value("new_snapshot_id", "");
            if (!updated.empty()) return updated;
        }
    }
    throw std::runtime_error("El motor no confirmó el cambio de etiqueta");
}

std::vector<SnapshotSummary> AoniRepo::list_snapshots(const std::string& filter_task_id) const {
    std::vector<std::string> args = {"snapshots", "--no-lock", "--json"};
    if (!filter_task_id.empty()) {
        args.push_back("--tag");
        args.push_back("task:" + filter_task_id);
    }
    auto res = run_engine_raw(repo_path_, password_, args);
    if (res.exit_code != 0) {
        throw std::runtime_error(engine_error("Error listando snapshots", res));
    }
    std::string body = trim_ws(res.stdout_data);
    if (body.empty() || body == "null") return {};

    auto arr = nlohmann::json::parse(body, nullptr, false);
    if (arr.is_discarded() || !arr.is_array()) {
        throw std::runtime_error("Respuesta inválida al listar snapshots.");
    }

    std::vector<SnapshotSummary> out;
    out.reserve(arr.size());
    for (const auto& item : arr) {
        if (!item.is_object()) continue;
        out.push_back(parse_snapshot_summary_json(item));
    }
    std::sort(out.begin(), out.end(), [](const SnapshotSummary& a, const SnapshotSummary& b) {
        return a.time_unix > b.time_unix;
    });
    return out;
}

SnapshotFull AoniRepo::load_snapshot(const std::string& snapshot_id) const {
    SnapshotFull out;
    bool saw_snapshot = false;

    auto ls_res = run_engine_lines(
        repo_path_, password_, {"ls", "--no-lock", snapshot_id, "--json"},
        [&](const std::string& line) {
            auto j = nlohmann::json::parse(line, nullptr, false);
            if (j.is_discarded() || !j.is_object()) return;
            std::string mtype = j.value("message_type", "");
            if (mtype == "snapshot") {
                out.summary = parse_snapshot_summary_json(j);
                saw_snapshot = true;
                return;
            }
            if (mtype != "node") return;
            FileEntry fe;
            fe.path = strip_leading_slash(j.value("path", ""));
            if (fe.path.empty()) return;
            std::string ntype = j.value("type", "file");
            fe.is_dir = (ntype == "dir");
            fe.size = fe.is_dir ? uint64_t{0} : j.value("size", uint64_t{0});
            fe.mtime_ns = parse_rfc3339_to_ns(j.value("mtime", ""));
            out.entries.push_back(std::move(fe));
        });
    if (ls_res.exit_code != 0) {
        throw std::runtime_error("Error listando archivos del snapshot " + snapshot_id + ": " + ls_res.stderr_data);
    }
    if (!saw_snapshot) {
        throw std::runtime_error("Snapshot no encontrado: " + snapshot_id);
    }
    return out;
}

std::vector<FileEntry> AoniRepo::list_directory(
    const std::string& snapshot_id,
    const std::string& dir_path) const {
    const std::string target_norm = strip_leading_slash(dir_path);
    const std::string target_arg = target_norm.empty() ? "/" : ("/" + target_norm);

    std::vector<FileEntry> out;
    auto ls_res = run_engine_lines(
        repo_path_, password_, {"ls", "--no-lock", snapshot_id, "--json", target_arg},
        [&](const std::string& line) {
            auto j = nlohmann::json::parse(line, nullptr, false);
            if (j.is_discarded() || !j.is_object()) return;
            if (j.value("message_type", "") != "node") return;
            FileEntry fe;
            fe.path = strip_leading_slash(j.value("path", ""));
            if (fe.path.empty() || fe.path == target_norm) return;

            if (target_norm.empty()) {
                if (fe.path.find('/') != std::string::npos) return;
            } else {
                if (fe.path.size() <= target_norm.size() + 1 ||
                    fe.path.compare(0, target_norm.size(), target_norm) != 0 ||
                    fe.path[target_norm.size()] != '/' ||
                    fe.path.find('/', target_norm.size() + 1) != std::string::npos) {
                    return;
                }
            }

            std::string ntype = j.value("type", "file");
            fe.is_dir = (ntype == "dir");
            fe.size = fe.is_dir ? uint64_t{0} : j.value("size", uint64_t{0});
            fe.mtime_ns = parse_rfc3339_to_ns(j.value("mtime", ""));
            out.push_back(std::move(fe));
        });
    if (ls_res.exit_code != 0) {
        throw std::runtime_error("Error listando carpeta del snapshot " + snapshot_id + ": " + ls_res.stderr_data);
    }
    sort_explorer_entries(out);
    return out;
}

bool AoniRepo::stream_file_bytes(
    const std::string& snapshot_id,
    const std::string& file_path,
    uint64_t offset,
    uint64_t length,
    const std::function<bool(const uint8_t*, size_t)>& sink) const {
    if (length == 0) return true;
    uint64_t skipped = 0;
    uint64_t sent = 0;
    bool sink_ok = true;

    auto res = run_engine_raw(
        repo_path_, password_,
        {"dump", "--no-lock", snapshot_id, to_restic_path(file_path)},
        [&](const char* data, size_t len) -> bool {
            size_t pos = 0;
            if (skipped < offset) {
                uint64_t need_skip = offset - skipped;
                if (len <= need_skip) {
                    skipped += len;
                    return true;
                }
                pos = static_cast<size_t>(need_skip);
                skipped = offset;
            }
            size_t avail = len - pos;
            uint64_t remaining = length - sent;
            size_t take = static_cast<size_t>(std::min<uint64_t>(avail, remaining));
            if (take > 0) {
                if (!sink(reinterpret_cast<const uint8_t*>(data + pos), take)) {
                    sink_ok = false;
                    return false;
                }
                sent += take;
            }
            // Let dump release its repository lock even when the requested range is complete.
            return true;
        });

    return sink_ok && sent == length && res.exit_code == 0;
}

std::tuple<std::vector<uint8_t>, uint64_t, double> AoniRepo::read_file_bytes(
    const std::string& snapshot_id,
    const std::string& file_path,
    uint64_t offset,
    size_t max_bytes) const {
    auto start_tp = std::chrono::steady_clock::now();

    uint64_t total_size = 0;
    std::string target_norm = strip_leading_slash(file_path);
    auto ls_res = run_engine_lines(
        repo_path_, password_, {"ls", "--no-lock", snapshot_id, "--json", to_restic_path(file_path)},
        [&](const std::string& line) {
            auto j = nlohmann::json::parse(line, nullptr, false);
            if (j.is_discarded() || !j.is_object()) return;
            if (j.value("message_type", "") == "node" && strip_leading_slash(j.value("path", "")) == target_norm) {
                total_size = j.value("size", uint64_t{0});
            }
        });
    if (ls_res.exit_code != 0) throw std::runtime_error("No se pudo consultar el archivo: " + file_path);

    std::vector<uint8_t> out;
    out.reserve(std::min<size_t>(max_bytes, 128 * 1024));
    bool ok = stream_file_bytes(
        snapshot_id, file_path, offset,
        offset >= total_size ? 0 : std::min<uint64_t>(max_bytes, total_size - offset),
        [&](const uint8_t* ptr, size_t len) -> bool {
            out.insert(out.end(), ptr, ptr + len);
            return true;
        });
    if (!ok) {
        throw std::runtime_error("Error leyendo archivo desde snapshot: " + file_path);
    }
    if (total_size == 0 && offset == 0) total_size = out.size();

    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_tp).count();
    return {std::move(out), total_size, ms};
}

std::tuple<fs::path, uint64_t, double> AoniRepo::extract_file_ephemeral(
    const std::string& snapshot_id,
    const std::string& file_path) const {
    auto start_tp = std::chrono::steady_clock::now();

    fs::path temp_dir = fs::temp_directory_path() / L"AoniBackup-Open" / utf8_to_wide(generate_uuid_v4());
    fs::create_directories(temp_dir);
    fs::path fname = fs::path(utf8_to_wide(file_path)).filename();
    if (fname.empty()) fname = L"aoni-preview.bin";
    fs::path out_path = temp_dir / fname;

    uint64_t written = 0;
    {
        std::ofstream os(out_path, std::ios::binary | std::ios::trunc);
        if (!os) throw std::runtime_error("Failed to create temp preview file");
        auto res = run_engine_raw(
            repo_path_, password_,
            {"dump", "--no-lock", snapshot_id, to_restic_path(file_path)},
            [&](const char* data, size_t len) -> bool {
                os.write(data, static_cast<std::streamsize>(len));
                written += len;
                return static_cast<bool>(os);
            });
        if (res.exit_code != 0) {
            std::error_code ec;
            fs::remove_all(temp_dir, ec);
            throw std::runtime_error("Error extrayendo archivo: " + res.stderr_data);
        }
    }

    SetFileAttributesW(out_path.c_str(), FILE_ATTRIBUTE_READONLY);
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_tp).count();
    return {out_path, written, ms};
}

RestoreReport AoniRepo::restore(
    const std::string& snapshot_id,
    const std::string& subpath,
    const fs::path& destination,
    RestoreOverwrite overwrite) const {
    auto start_tp = std::chrono::steady_clock::now();
    fs::create_directories(destination);

    std::string ow_flag = "always";
    if (overwrite == RestoreOverwrite::IfChanged) ow_flag = "if-changed";
    else if (overwrite == RestoreOverwrite::Never) ow_flag = "never";

    std::vector<std::string> args = {
        "restore",
        snapshot_id,
        "--target", wide_to_utf8(destination.wstring()),
        "--overwrite", ow_flag,
        "--verify",
        "--json",
    };
    if (!subpath.empty()) {
        args.push_back("--include");
        args.push_back(escape_restic_glob_literal(to_restic_path(subpath)));
    }

    RestoreReport rep;
    rep.destination = wide_to_utf8(destination.wstring());
    uint64_t total_files = 0;
    uint64_t files_skipped = 0;

    auto res = run_engine_lines(
        repo_path_, password_, args,
        [&](const std::string& line) {
            auto j = nlohmann::json::parse(line, nullptr, false);
            if (j.is_discarded() || !j.is_object()) return;
            if (j.value("message_type", "") == "summary") {
                total_files = j.value("total_files", uint64_t{0});
                files_skipped = j.value("files_skipped", uint64_t{0});
                rep.files_restored = j.value("files_restored", uint64_t{0});
                rep.bytes_restored = j.value("bytes_restored", uint64_t{0});
            }
        });

    if (res.exit_code != 0) {
        throw std::runtime_error(
            "Error al restaurar snapshot: " +
            (res.stderr_data.empty() ? ("exit " + std::to_string(res.exit_code)) : res.stderr_data));
    }

    if (!subpath.empty() && total_files == 0 && rep.files_restored == 0 && files_skipped == 0) {
        throw std::runtime_error(
            "No se encontró la ruta solicitada en el snapshot (0 elementos restaurados): " + subpath);
    }

    rep.duration_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_tp).count());
    return rep;
}

SnapshotDiffReport AoniRepo::diff_snapshots(
    const std::string& base_snapshot_id,
    const std::string& target_snapshot_id) const {
    auto start_tp = std::chrono::steady_clock::now();
    SnapshotDiffReport rep;
    rep.base_snapshot_id = base_snapshot_id;
    rep.target_snapshot_id = target_snapshot_id;

    auto res = run_engine_lines(
        repo_path_, password_, {"diff", "--no-lock", "--json", base_snapshot_id, target_snapshot_id},
        [&](const std::string& line) {
            auto j = nlohmann::json::parse(line, nullptr, false);
            if (j.is_discarded() || !j.is_object()) return;
            if (j.value("message_type", "") != "change") return;

            std::string raw_path = j.value("path", "");
            if (raw_path.empty() || raw_path.back() == '/' || raw_path.back() == '\\') {
                return; // skip directory-only diff lines
            }
            std::string mod = j.value("modifier", "");
            SnapshotDiffEntry e;
            e.path = strip_leading_slash(raw_path);
            if (mod == "+") {
                e.kind = DiffKind::Added;
                ++rep.added;
            } else if (mod == "-") {
                e.kind = DiffKind::Removed;
                ++rep.removed;
            } else {
                e.kind = DiffKind::Modified;
                ++rep.modified;
            }
            rep.entries.push_back(std::move(e));
        });

    if (res.exit_code != 0) {
        throw std::runtime_error("Error comparando snapshots: " + res.stderr_data);
    }

    std::sort(rep.entries.begin(), rep.entries.end(), [](const SnapshotDiffEntry& a, const SnapshotDiffEntry& b) {
        return a.path < b.path;
    });
    rep.duration_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_tp).count());
    return rep;
}

bool AoniRepo::snapshots_have_same_content(
    const std::string& base_snapshot_id,
    const std::string& target_snapshot_id) const {
    if (base_snapshot_id == target_snapshot_id) return true;
    bool has_change_event = false;
    bool saw_stats = false;
    bool stats_clean = true;

    auto res = run_engine_lines(
        repo_path_, password_, {"diff", "--no-lock", "--json", base_snapshot_id, target_snapshot_id},
        [&](const std::string& line) {
            auto j = nlohmann::json::parse(line, nullptr, false);
            if (j.is_discarded() || !j.is_object()) return;
            std::string mtype = j.value("message_type", "");
            if (mtype == "change") {
                has_change_event = true;
            } else if (mtype == "statistics") {
                saw_stats = true;
                uint64_t changed_files = j.value("changed_files", uint64_t{0});
                uint64_t added_files = 0, added_dirs = 0, removed_files = 0, removed_dirs = 0;
                if (j.contains("added") && j["added"].is_object()) {
                    added_files = j["added"].value("files", uint64_t{0});
                    added_dirs = j["added"].value("dirs", uint64_t{0});
                }
                if (j.contains("removed") && j["removed"].is_object()) {
                    removed_files = j["removed"].value("files", uint64_t{0});
                    removed_dirs = j["removed"].value("dirs", uint64_t{0});
                }
                stats_clean = (changed_files == 0 && added_files == 0 && added_dirs == 0 &&
                               removed_files == 0 && removed_dirs == 0);
            }
        });

    if (res.exit_code != 0) {
        // Fail safe: if diff fails, treat as distinct so retention never drops a needed snapshot.
        return false;
    }
    if (has_change_event) return false;
    return saw_stats ? stats_clean : true;
}

size_t AoniRepo::delete_snapshots_and_prune(
    const std::vector<std::string>& snapshot_ids, std::atomic<bool>* cancel_flag) {
    if (snapshot_ids.empty()) return 0;
    if (append_only_) {
        throw std::runtime_error("Repository is in append-only mode: destructive operations are disabled.");
    }

    // In batches, because a Windows command line holds about 500 ids. Only the last one reclaims space.
    constexpr size_t BATCH = 200;
    for (size_t start = 0; start < snapshot_ids.size(); start += BATCH) {
        const size_t end = std::min(start + BATCH, snapshot_ids.size());
        std::vector<std::string> args = {"forget"};
        if (end == snapshot_ids.size()) args.push_back("--prune");
        args.insert(args.end(), snapshot_ids.begin() + start, snapshot_ids.begin() + end);
        auto res = run_engine_raw(repo_path_, password_, args, nullptr, cancel_flag);
        if (res.exit_code != 0) {
            throw std::runtime_error(engine_error("Error eliminando/purgando snapshots", res));
        }
    }
    return snapshot_ids.size();
}

CompactReport AoniRepo::compact(double min_dead_ratio) {
    if (append_only_) {
        throw std::runtime_error("Repository is in append-only mode: compaction is disabled.");
    }
    auto start_tp = std::chrono::steady_clock::now();
    fs::path data_dir = fs::path(utf8_to_wide(repo_path_)) / L"data";

    CompactReport rep;
    rep.bytes_before = dir_size_bytes(data_dir);

    int max_unused_pct = (min_dead_ratio <= 0.05)
        ? 0
        : std::clamp(static_cast<int>(std::lround(min_dead_ratio * 100.0)), 1, 99);

    auto res = run_engine_raw(
        repo_path_, password_,
        {"prune", "--max-unused", std::to_string(max_unused_pct) + "%"});
    if (res.exit_code != 0) {
        throw std::runtime_error(engine_error("Error compactando repositorio", res));
    }

    rep.bytes_after = dir_size_bytes(data_dir);
    rep.bytes_reclaimed = (rep.bytes_before > rep.bytes_after) ? (rep.bytes_before - rep.bytes_after) : 0;
    if (rep.bytes_reclaimed > 0) rep.packs_repacked = 1;
    rep.duration_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_tp).count());
    return rep;
}

CheckReport AoniRepo::check(bool read_data, int sample_percent, std::atomic<bool>* cancel_flag) const {
    auto start_tp = std::chrono::steady_clock::now();
    std::vector<std::string> args = {"check"};
    int pct = std::clamp(sample_percent, 1, 100);
    if (read_data) {
        if (pct >= 100) {
            args.push_back("--read-data");
        } else {
            args.push_back("--read-data-subset=" + std::to_string(pct) + "%");
        }
    }

    auto res = run_engine_raw(repo_path_, password_, args, nullptr, cancel_flag);
    CheckReport rep;
    rep.read_data = read_data;
    rep.ok = (res.exit_code == 0);
    rep.locked = (res.exit_code == ENGINE_EXIT_LOCKED);
    rep.duration_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_tp).count());

    try {
        rep.snapshots_checked = list_snapshots().size();
    } catch (...) {
        rep.snapshots_checked = 0;
    }
    if (rep.ok && read_data) {
        rep.chunks_checked = 1;
    }

    if (rep.ok) {
        rep.details = trim_ws(res.stdout_data);
        if (rep.details.empty()) {
            rep.details = read_data
                ? ("Verificación OK (" + std::to_string(pct) + "% de datos).")
                : "Integridad de snapshots e índices verificada correctamente.";
        }
    } else {
        std::ostringstream os;
        if (!res.stderr_data.empty()) os << res.stderr_data;
        if (!res.stdout_data.empty()) {
            if (!res.stderr_data.empty()) os << "\n";
            os << trim_ws(res.stdout_data);
        }
        rep.details = os.str();
        if (rep.details.empty()) rep.details = "Error de integridad (exit " + std::to_string(res.exit_code) + ")";
    }
    return rep;
}

void AoniRepo::copy_snapshot_from(
    const AoniRepo& source, const std::string& snapshot_id, std::atomic<bool>* cancel_flag) {
    auto res = run_engine_raw(
        repo_path_, password_, {"copy", "--from-repo", source.repo_path_, snapshot_id},
        nullptr, cancel_flag, source.password_,
        [&source](uint32_t killed_pid) {
            try {
                release_stale_locks(source.repo_path_, source.password_, killed_pid);
            } catch (const std::exception&) {}
        });
    if (res.exit_code != 0 || res.aborted_by_callback) {
        throw std::runtime_error(engine_error("No se pudo copiar el snapshot", res));
    }
}

CheckReport AoniRepo::check_data_part(int part, int total, std::atomic<bool>* cancel_flag) const {
    if (total < 1 || part < 1 || part > total) throw std::invalid_argument("Parte de verificación inválida");
    auto start_tp = std::chrono::steady_clock::now();
    auto res = run_engine_raw(
        repo_path_, password_,
        {"check", "--read-data-subset=" + std::to_string(part) + "/" + std::to_string(total)},
        nullptr, cancel_flag);
    CheckReport rep;
    rep.read_data = true;
    rep.ok = (res.exit_code == 0);
    rep.locked = (res.exit_code == ENGINE_EXIT_LOCKED);
    if (!rep.ok) rep.details = res.stderr_data;
    rep.duration_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_tp).count());
    return rep;
}

uint64_t AoniRepo::dir_size_bytes(const fs::path& dir) {
    uint64_t total = 0;
    std::error_code ec;
    if (!fs::exists(dir, ec)) return 0;
    for (const auto& e : fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
        if (e.is_regular_file(ec)) {
            total += e.file_size(ec);
        }
    }
    return total;
}

} // namespace aoni
