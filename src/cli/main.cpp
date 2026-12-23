#include "core/crypto.hpp"
#include "core/importers.hpp"
#include "core/models.hpp"
#include "core/repo.hpp"
#include "core/runner.hpp"
#include "core/service.hpp"
#include "core/store.hpp"

#include <windows.h>

#include <chrono>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static std::string fmt_bytes(uint64_t b) {
    static constexpr const char* U[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    double v = static_cast<double>(b);
    int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; ++i; }
    std::ostringstream os;
    os << std::fixed << std::setprecision(i == 0 ? 0 : 2) << v << " " << U[i];
    return os.str();
}

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cout << "AoniBackup CLI (C++20 x64)\n"
                      << "Usage:\n"
                      << "  aoni bench <repo_dir> <source_dir> [zstd_level]\n"
                      << "  aoni check <repo_dir> <password> [--read-data]\n"
                      << "  aoni import-preview <file>\n"
                      << "  aoni service-install [account] [password]\n"
                      << "  aoni service-uninstall\n"
                      << "  aoni service-start | service-stop | service-status\n"
                      << "  aoni --service | --service-console\n";
            return 0;
        }

        std::string cmd = argv[1];
        if (cmd == "bench" && argc >= 4) {
            std::string repo_dir = argv[2];
            std::string source_dir = argv[3];
            int zstd_level = argc >= 5 ? std::stoi(argv[4]) : 3;
            std::string pass = "phase0-cpp-bench-key";

            std::error_code ec;
            fs::remove_all(fs::path(aoni::utf8_to_wide(repo_dir)), ec);

            std::cout << "=== AoniBackup C++20 x64 Benchmark ===\n";
            std::cout << "Source: " << source_dir << " (read-only)\n";
            std::cout << "Zstd level: " << zstd_level << "\n\n";

            aoni::AoniRepo::init(repo_dir, pass, zstd_level);
            auto repo = aoni::AoniRepo::open(repo_dir, pass);

            std::cout << "[1/4] Running initial backup...\n";
            auto r1 = repo->backup({source_dir}, {}, {"bench"}, "bench-task", "Bench");
            double ratio = r1.total_bytes_processed > 0
                ? (static_cast<double>(r1.repo_size_bytes) / static_cast<double>(r1.total_bytes_processed)) * 100.0
                : 0.0;
            double mibs = r1.duration_ms > 0
                ? (static_cast<double>(r1.total_bytes_processed) / (1024.0 * 1024.0)) / (static_cast<double>(r1.duration_ms) / 1000.0)
                : 0.0;
            std::cout << "  Snapshot: " << r1.snapshot_id.substr(0, 8)
                      << " (tree " << r1.tree_id.substr(0, 8) << ")\n";
            std::cout << "  Files: " << r1.total_files_processed
                      << " | Processed: " << fmt_bytes(r1.total_bytes_processed)
                      << " | Repo on disk: " << fmt_bytes(r1.repo_size_bytes)
                      << " (" << std::fixed << std::setprecision(1) << ratio << "% of original)\n";
            std::cout << "  Duration: " << std::fixed << std::setprecision(2)
                      << (static_cast<double>(r1.duration_ms) / 1000.0) << " s ("
                      << std::setprecision(1) << mibs << " MiB/s)\n\n";

            std::cout << "[2/4] Running 2nd (incremental/dedup) backup...\n";
            auto r2 = repo->backup({source_dir}, {}, {"bench"}, "bench-task", "Bench");
            std::cout << "  Snapshot: " << r2.snapshot_id.substr(0, 8)
                      << " (tree " << r2.tree_id.substr(0, 8)
                      << " | unchanged_tree=" << (r1.tree_id == r2.tree_id ? "true" : "false") << ")\n";
            std::cout << "  New/Changed/Unmodified: " << r2.files_new << "/" << r2.files_changed << "/" << r2.files_unmodified
                      << " | Packed added: " << fmt_bytes(r2.data_added_packed_bytes)
                      << " | Repo on disk: " << fmt_bytes(r2.repo_size_bytes) << "\n";
            std::cout << "  Duration: " << std::fixed << std::setprecision(2)
                      << (static_cast<double>(r2.duration_ms) / 1000.0) << " s\n\n";

            std::cout << "[3/4] Listing snapshot entries (cached open repo)...\n";
            auto t0 = std::chrono::steady_clock::now();
            auto full = repo->load_snapshot(r2.snapshot_id);
            double ls_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            std::cout << "  Listed " << full.entries.size() << " entries in " << std::fixed << std::setprecision(2) << ls_ms << " ms\n\n";

            std::cout << "[4/4] In-memory streaming read of 1 file (0 disk writes)...\n";
            for (const auto& e : full.entries) {
                if (!e.is_dir && e.size > 0) {
                    auto [bytes, total, ms] = repo->read_file_bytes(r2.snapshot_id, e.path, 0, 1024);
                    std::cout << "  File: " << e.path << " (" << fmt_bytes(total) << ") -> read "
                              << fmt_bytes(bytes.size()) << " in " << std::fixed << std::setprecision(2) << ms << " ms\n";
                    break;
                }
            }
            return 0;
        }

        if (cmd == "check" && argc >= 4) {
            bool read_data = argc >= 5 && std::string(argv[4]) == "--read-data";
            auto repo = aoni::AoniRepo::open(argv[2], argv[3]);
            auto rep = repo->check(read_data);
            std::cout << "ok=" << (rep.ok ? "true" : "false")
                      << " snapshots=" << rep.snapshots_checked
                      << " chunks=" << rep.chunks_checked
                      << " duration_ms=" << rep.duration_ms << "\n"
                      << rep.details << "\n";
            return rep.ok ? 0 : 2;
        }

        if (cmd == "import-preview" && argc >= 3) {
            auto res = aoni::ImporterRegistry::default_registry().import_file(
                fs::path(aoni::utf8_to_wide(argv[2])));
            std::cout << "Provider: " << res.provider_name << " (" << res.provider_id << ")\n"
                      << "Tasks: " << res.tasks.size() << "\n";
            for (const auto& w : res.warnings) {
                std::cout << "  [WARN] " << w << "\n";
            }
            for (size_t i = 0; i < res.tasks.size(); ++i) {
                const auto& it = res.tasks[i];
                std::cout << "\n[" << (i + 1) << "] " << it.task.name
                          << (it.task.enabled ? " (enabled)" : " (disabled)")
                          << (it.task.use_vss ? " [VSS]" : "") << "\n";
                std::cout << "  Sources (" << it.task.sources.size() << "):\n";
                for (const auto& s : it.task.sources) std::cout << "    - " << s << "\n";
                std::cout << "  Original destinations (" << it.original_destinations.size() << "):\n";
                for (const auto& d : it.original_destinations) std::cout << "    - " << d << "\n";
                std::cout << "  Schedule: " << static_cast<int>(it.task.schedule.kind)
                          << " " << it.task.schedule.hour << ":"
                          << std::setw(2) << std::setfill('0') << it.task.schedule.minute
                          << std::setfill(' ')
                          << " (interval=" << it.task.schedule.interval_minutes << "m)\n";
                std::cout << "  Excludes: " << it.task.excludes.size()
                          << " | Hooks pre/post: " << it.task.pre_hooks.size() << "/" << it.task.post_hooks.size() << "\n";
                for (const auto& w : it.warnings) {
                    std::cout << "  [WARN] " << w << "\n";
                }
            }
            return 0;
        }

        if (cmd == "--service") {
            return aoni::run_windows_service();
        }
        if (cmd == "--service-console") {
            return aoni::run_service_console();
        }
        if (cmd == "service-install") {
            wchar_t self_buf[MAX_PATH]{};
            DWORD len = GetModuleFileNameW(nullptr, self_buf, MAX_PATH);
            if (len == 0 || len >= MAX_PATH) {
                throw std::runtime_error("No se pudo obtener la ruta de aoni.exe");
            }
            std::string acct = argc >= 3 ? argv[2] : "";
            std::string pass = argc >= 4 ? argv[3] : "";
            aoni::install_service(fs::path(self_buf), acct, pass);
            std::cout << "Servicio AoniBackupService instalado e iniciado.\n";
            return 0;
        }
        if (cmd == "service-uninstall") {
            aoni::uninstall_service();
            std::cout << "Servicio AoniBackupService desinstalado.\n";
            return 0;
        }
        if (cmd == "service-start") {
            aoni::start_service();
            std::cout << "Servicio AoniBackupService iniciado.\n";
            return 0;
        }
        if (cmd == "service-stop") {
            aoni::stop_service();
            std::cout << "Servicio AoniBackupService detenido.\n";
            return 0;
        }
        if (cmd == "service-status") {
            auto st = aoni::query_service_state();
            std::cout << "scm_state=" << aoni::service_state_str(st) << "\n";
            if (st == aoni::ServiceState::Running) {
                aoni::ServiceIpcClient client;
                if (auto snap = client.query_status(800)) {
                    std::cout << "ipc=ok elevated=" << (snap->elevated ? "true" : "false")
                              << " active_tasks=" << snap->active_task_ids.size() << "\n";
                } else {
                    std::cout << "ipc=unreachable\n";
                }
            }
            return 0;
        }

        std::cerr << "Unknown command: " << cmd << "\n";
        return 1;
    } catch (const std::exception& ex) {
        std::cerr << "Error: " << ex.what() << "\n";
        return 1;
    }
}
