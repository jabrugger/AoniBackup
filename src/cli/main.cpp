#include "core/autostart.hpp"
#include "core/crypto.hpp"
#include "core/importers.hpp"
#include "core/models.hpp"
#include "core/repo.hpp"
#include "core/runner.hpp"
#include "core/service.hpp"
#include "core/store.hpp"
#include "core/vss.hpp"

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
                      << "  aoni check <repo_dir> <password> [--read-data] [--sample <1..100>]\n"
                      << "  aoni compact <repo_dir> <password> [min_dead_pct]\n"
                      << "  aoni append-only <repo_dir> <password> <on|off>\n"
                      << "  aoni diff <repo_dir> <password> <base_snap_id> <target_snap_id>\n"
                      << "  aoni import-preview <file> [--json]\n"
                      << "  aoni import-discover\n"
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

            // The benchmark creates its own repository: never touch a folder that already has something.
            const fs::path repo_path(aoni::utf8_to_wide(repo_dir));
            if (fs::exists(repo_path) && !(fs::is_directory(repo_path) && fs::is_empty(repo_path))) {
                throw std::runtime_error(
                    "bench necesita una carpeta nueva o vacía para el repositorio de prueba, y ya hay contenido en: " + repo_dir);
            }

            std::cout << "=== AoniBackup C++20 x64 Benchmark ===\n";
            std::cout << "Source: " << source_dir << " (read-only)\n";
            std::cout << "Zstd level: " << zstd_level << "\n\n";

            aoni::AoniRepo::init(repo_dir, pass, zstd_level);
            auto repo = aoni::AoniRepo::open(repo_dir, pass, zstd_level);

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
            bool read_data = false;
            int sample_pct = 100;
            for (int i = 4; i < argc; ++i) {
                std::string arg = argv[i];
                if (arg == "--read-data") {
                    read_data = true;
                } else if (arg == "--sample" && i + 1 < argc) {
                    read_data = true;
                    sample_pct = std::clamp(std::stoi(argv[++i]), 1, 100);
                }
            }
            auto repo = aoni::AoniRepo::open(argv[2], argv[3]);
            auto rep = repo->check(read_data, sample_pct);
            std::cout << "ok=" << (rep.ok ? "true" : "false")
                      << " snapshots=" << rep.snapshots_checked
                      << " chunks=" << rep.chunks_checked
                      << " sample_pct=" << sample_pct
                      << " duration_ms=" << rep.duration_ms << "\n"
                      << rep.details << "\n";
            return rep.ok ? 0 : 2;
        }

        if (cmd == "compact" && argc >= 4) {
            double min_dead_ratio = 0.35;
            if (argc >= 5) {
                int pct = std::clamp(std::stoi(argv[4]), 1, 99);
                min_dead_ratio = static_cast<double>(pct) / 100.0;
            }
            auto repo = aoni::AoniRepo::open(argv[2], argv[3]);
            auto rep = repo->compact(min_dead_ratio);
            std::cout << "packs_scanned=" << rep.packs_scanned
                      << " packs_removed_empty=" << rep.packs_removed_empty
                      << " packs_repacked=" << rep.packs_repacked
                      << " packs_created=" << rep.packs_created
                      << " live_chunks_moved=" << rep.live_chunks_moved
                      << " bytes_reclaimed=" << rep.bytes_reclaimed
                      << " duration_ms=" << rep.duration_ms << "\n";
            return 0;
        }

        if (cmd == "append-only" && argc >= 5) {
            std::string mode = argv[4];
            bool enable = (mode == "on" || mode == "true" || mode == "1");
            if (!enable && mode != "off" && mode != "false" && mode != "0") {
                throw std::runtime_error("Expected 'on' or 'off' for append-only");
            }
            auto repo = aoni::AoniRepo::open(argv[2], argv[3]);
            repo->set_append_only(enable);
            std::cout << "append_only=" << (repo->is_append_only() ? "on" : "off") << "\n";
            return 0;
        }

        if (cmd == "diff" && argc >= 6) {
            auto repo = aoni::AoniRepo::open(argv[2], argv[3]);
            auto rep = repo->diff_snapshots(argv[4], argv[5]);
            std::cout << "added=" << rep.added
                      << " modified=" << rep.modified
                      << " removed=" << rep.removed
                      << " duration_ms=" << rep.duration_ms << "\n";
            for (const auto& e : rep.entries) {
                char sym = e.kind == aoni::DiffKind::Added ? '+' : (e.kind == aoni::DiffKind::Modified ? '~' : '-');
                std::cout << sym << " " << e.path << "\n";
            }
            return 0;
        }

        if (cmd == "import-discover") {
            auto sources = aoni::ImporterRegistry::default_registry().discover_default_sources();
            if (sources.empty()) {
                std::cout << "No se detectaron carpetas predeterminadas de tareas.\n";
                return 0;
            }
            for (const auto& s : sources) {
                std::cout << "[" << s.provider_name << "] " << s.label
                          << " -> " << aoni::wide_to_utf8(s.directory.wstring()) << "\n";
                if (s.files.empty()) {
                    std::cout << "  (sin archivos de tareas)\n";
                } else {
                    for (const auto& f : s.files) {
                        std::cout << "  - " << aoni::wide_to_utf8(f.filename().wstring()) << "\n";
                    }
                }
            }
            return 0;
        }

        if (cmd == "import-preview" && argc >= 3) {
            auto res = aoni::ImporterRegistry::default_registry().import_file(
                fs::path(aoni::utf8_to_wide(argv[2])));
            if (argc == 4 && std::string(argv[3]) == "--json") {
                auto tasks = nlohmann::json::array();
                for (const auto& it : res.tasks) {
                    tasks.push_back({{"task", aoni::to_json_task(it.task)},
                                     {"original_task_id", it.original_task_id},
                                     {"destinations", it.original_destinations},
                                     {"warnings", it.warnings}});
                }
                std::cout << tasks.dump() << "\n";
                return 0;
            }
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
            // "--tray-monitor" (used by the GUI) also registers the monitor at logon.
            const bool tray_monitor = argc >= 3 && std::string(argv[argc - 1]) == "--tray-monitor";
            const int n = tray_monitor ? argc - 1 : argc;
            std::string acct = n >= 3 ? argv[2] : "";
            std::string pass = n >= 4 ? argv[3] : "";
            const std::string notice = aoni::install_service(fs::path(self_buf), acct, pass);
            if (tray_monitor) {
                const fs::path gui = fs::path(self_buf).parent_path() / L"AoniBackup.exe";
                if (!aoni::set_autostart_entry(true, true, gui.wstring())) {
                    std::cout << "Aviso: no se pudo registrar el monitor de bandeja.\n";
                }
            }
            std::cout << "Servicio AoniBackupService instalado e iniciado.\n";
            if (!notice.empty()) std::cout << "\nAviso: " << notice << "\n";
            return 0;
        }
        if (cmd == "service-uninstall") {
            const std::string notice = aoni::uninstall_service();
            if (argc >= 3 && std::string(argv[2]) == "--tray-monitor") {
                aoni::set_autostart_entry(true, false, L"");
            }
            std::cout << "Servicio AoniBackupService desinstalado.\n";
            if (!notice.empty()) std::cout << "\nAviso: " << notice << "\n";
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
        // No-op used by the GUI: launching it with "runas" makes Windows ask for admin consent.
        if (cmd == "confirm-admin") {
            return aoni::is_process_elevated() ? 0 : 1;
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
