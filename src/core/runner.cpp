#include "core/destsync.hpp"
#include "core/netshare.hpp"
#include "core/runner.hpp"
#include "core/hooks.hpp"
#include "core/notify.hpp"
#include "core/power.hpp"
#include "core/preflight.hpp"
#include "core/retention.hpp"
#include "core/scheduler.hpp"
#include "core/vss.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace aoni {

namespace fs = std::filesystem;

static void verify_files(
    const TaskConfig& task, const AoniRepo& repo, const std::string& id, std::atomic<bool>* cancel_flag) {
    if (task.verify_files.empty()) return;
    if (task.sources.size() != 1) throw std::runtime_error("La verificación requiere un único origen");
    const fs::path source = utf8_to_wide(task.sources.front());
    const auto snapshot = repo.load_snapshot(id);
    for (const auto& file : task.verify_files) {
        const fs::path relative = utf8_to_wide(file);
        if (relative.empty() || relative.has_root_path() ||
            std::find(relative.begin(), relative.end(), fs::path("..")) != relative.end()) {
            throw std::runtime_error("Ruta de verificación inválida");
        }
        const auto path = source / relative;
        if (source.root_name().wstring().size() != 2 || !source.is_absolute()) {
            throw std::runtime_error("La verificación requiere una ruta local absoluta");
        }
        auto internal = wide_to_utf8(source.root_name().wstring().substr(0, 1)) + "/" +
                        wide_to_utf8(path.relative_path().generic_wstring());
        const auto it = std::find_if(snapshot.entries.begin(), snapshot.entries.end(),
            [&](const FileEntry& entry) { return !entry.is_dir && entry.path == internal; });
        std::ifstream input(path, std::ios::binary);
        if (it == snapshot.entries.end() || !input || it->size != fs::file_size(path) || !it->size) {
            throw std::runtime_error("Archivo ausente o incompleto: " + file);
        }
        std::vector<uint8_t> buffer;
        const bool same = repo.stream_file_bytes(id, internal, 0, it->size, [&](const uint8_t* data, size_t len) {
            if (cancel_flag && cancel_flag->load()) return false;
            buffer.resize(len);
            input.read(reinterpret_cast<char*>(buffer.data()), len);
            return input && std::equal(buffer.begin(), buffer.end(), data);
        });
        if (cancel_flag && cancel_flag->load()) throw BackupCancelledError();
        if (!same) throw std::runtime_error("Contenido diferente: " + file);
    }
}

/// Snapshots that lack some file but could not be tagged as partial: retention must know.
static std::string untagged_partial_key(const std::string& task_id) {
    return "untagged_partial:" + task_id;
}

/// An open repository to share chunk boundaries with, so later copies between destinations
/// take no extra space. Local ones first: an unreachable share takes long to fail.
static std::unique_ptr<AoniRepo> find_chunk_reference(const Store& store, CredentialStore& creds) {
    auto repos = store.list_repositories();
    std::stable_partition(repos.begin(), repos.end(), [](const RepositoryConfig& r) { return !share_root(r.path); });
    for (const auto& cfg : repos) {
        try {
            return open_repo_for_config(cfg, creds);
        } catch (const std::exception&) {
            // Not available now: try the next one.
        }
    }
    return nullptr;
}

std::pair<RepositoryConfig, std::string> register_repository(
    Store& store,
    CredentialStore& creds,
    const std::string& name,
    const std::string& path,
    int zstd_level,
    std::optional<uint64_t> min_free_bytes,
    std::optional<std::string> existing_recovery_key,
    const std::string& net_user,
    const std::string& net_password) {
    if (!net_user.empty()) connect_share(path, net_user, net_password);
    auto pre = check_destination(path, min_free_bytes, false);
    std::string repo_id = generate_uuid_v4();
    std::string key = (existing_recovery_key && !existing_recovery_key->empty())
        ? *existing_recovery_key
        : generate_recovery_key();

    if (!pre.repo_initialized) {
        AoniRepo::init(path, key, zstd_level, find_chunk_reference(store, creds).get());
    } else {
        // Verify key unlocks existing repo
        auto opened = AoniRepo::open(path, key);
        (void)opened;
    }

    creds.set_repo_key(repo_id, key);
    if (!net_user.empty()) creds.set_repo_key(net_password_id(repo_id), net_password);

    RepositoryConfig cfg;
    cfg.id = repo_id;
    cfg.name = name;
    cfg.path = path;
    cfg.zstd_level = zstd_level;
    cfg.min_free_bytes = min_free_bytes;
    cfg.created_at = now_utc_iso();
    cfg.net_user = net_user;
    store.upsert_repository(cfg);

    return {cfg, key};
}

std::unique_ptr<AoniRepo> open_repo_for_config(
    const RepositoryConfig& cfg,
    CredentialStore& creds) {
    ensure_destination_access(cfg, creds);
    std::string key = creds.get_repo_key(cfg.id);
    return AoniRepo::open(cfg.path, key, cfg.zstd_level);
}

TaskRunRecord run_task(
    Store& store,
    CredentialStore& creds,
    const std::string& task_id_or_name,
    const ProgressCallback& on_progress,
    std::atomic<bool>* cancel_flag) {
    auto opt_task = store.get_task(task_id_or_name);
    if (!opt_task) throw std::runtime_error("Task '" + task_id_or_name + "' not found");
    const TaskConfig& task = *opt_task;

    KeepAwake keep_awake;

    TaskRunRecord run;
    run.id = generate_uuid_v4();
    run.task_id = task.id;
    run.task_name = task.name;
    run.started_at = now_utc_iso();
    run.started_unix = now_unix_secs();
    run.status = RunStatus::Running;
    store.create_run(run);

    // A log line that cannot be saved must not stop a backup, but it is not hidden either.
    size_t lost_logs = 0;
    auto log = [&](const std::string& level, const std::string& message) {
        try {
            store.append_log(run.id, level, message);
        } catch (const std::exception&) {
            ++lost_logs;
        }
    };
    auto cancelled = [&]() { return cancel_flag && cancel_flag->load(); };
    auto finish_cancelled = [&]() {
        run.status = RunStatus::Cancelled;
        run.finished_at = now_utc_iso();
        run.summary = "Cancelado por el usuario";
        store.update_run(run);
        return run;
    };
    auto report_phase = [&](const std::string& destination, const std::string& what) {
        if (!on_progress) return;
        BackupProgress p;
        p.destination_name = destination;
        p.current_file = what;
        on_progress(p);
    };
    log(
        "INFO",
        "Starting task '" + task.name + "' (" + std::to_string(task.sources.size()) +
        " source(s), " + std::to_string(task.repository_ids.size()) + " destination(s))");

    HookContext hctx{task.id, task.name, run.id, "running"};
    bool is_partial = false;

    // Destinations that missed earlier runs get them before this one is added.
    try {
        if (const size_t n = sync_pending_destinations(store, creds, task.id, cancel_flag)) {
            log("INFO", "Sincronizados " + std::to_string(n) + " snapshot(s) pendientes");
        }
    } catch (const std::exception& ex) {
        log("WARN", std::string("No se pudieron sincronizar pendientes: ") + ex.what());
    }

    // 1. Pre-hooks
    for (const auto& hook : task.pre_hooks) {
        try {
            auto out = run_hook(hook, hctx, cancel_flag);
            if (out.status == HookStatus::Cancelled) {
                log("WARN", "Pre-hook '" + hook.command + "' cancelado");
                return finish_cancelled();
            }
            if (out.status == HookStatus::Ok) {
                log("INFO", "Pre-hook '" + hook.command + "' OK (" + std::to_string(out.duration_ms) + " ms)");
            } else if (out.status == HookStatus::Partial) {
                is_partial = true;
                log("WARN", "Pre-hook '" + hook.command + "' returned partial exit code; skipping rotation");
            } else {
                std::string msg = "Pre-hook '" + hook.command + "' failed";
                log("ERROR", msg);
                if (hook.cancel_on_error) {
                    run.status = RunStatus::Failed;
                    run.finished_at = now_utc_iso();
                    run.summary = msg;
                    store.update_run(run);
                    dispatch_run_notifications(store, run);
                    return run;
                }
                is_partial = true;
            }
        } catch (const std::exception& ex) {
            std::string msg = std::string("Pre-hook error: ") + ex.what();
            log("ERROR", msg);
            if (hook.cancel_on_error) {
                run.status = RunStatus::Failed;
                run.finished_at = now_utc_iso();
                run.summary = msg;
                store.update_run(run);
                dispatch_run_notifications(store, run);
                return run;
            }
            is_partial = true;
        }
    }

    // 2. Validate sources
    std::vector<std::string> existing_sources;
    for (const auto& s : task.sources) {
        std::error_code ec;
        if (fs::exists(fs::path(utf8_to_wide(s)), ec)) existing_sources.push_back(s);
    }
    if (existing_sources.empty()) {
        std::string msg = "None of the configured source paths exist or are accessible";
        log("ERROR", msg);
        run.status = RunStatus::Failed;
        run.finished_at = now_utc_iso();
        run.summary = msg;
        store.update_run(run);
        dispatch_run_notifications(store, run);
        return run;
    }
    if (existing_sources.size() < task.sources.size()) {
        is_partial = true;
        log("WARN", "Some source paths were missing; marking run as partial");
    }

    // 2.5. Optional Windows VSS shadow copy (handled natively by the engine when elevated)
    bool use_vss_flag = false;
    if (task.use_vss) {
        if (is_process_elevated()) {
            use_vss_flag = true;
            log("INFO", "VSS activo: usando instantanea de volumen (shadow copy).");
        } else {
            is_partial = true;
            log(
                "WARN",
                "VSS solicitado, pero el proceso no tiene privilegios de Administrador; "
                "continuando sin instantanea VSS.");
        }
    }

    // 3. Multi-destination backup with fault isolation
    std::vector<std::string> tags = {"task:" + task.id, "run:" + run.id};
    const bool source_partial = is_partial; // affects every destination
    if (source_partial) tags.push_back("partial");
    // Until its hooks and file checks pass. Each destination stands on its own.
    const bool needs_confirmation = !task.post_hooks.empty() || !task.verify_files.empty();
    if (needs_confirmation) tags.push_back("pending");

    size_t succeeded = 0, failed = 0;
    for (const auto& repo_id : task.repository_ids) {
        DestinationRunResult dres;
        dres.repository_id = repo_id;

        auto opt_repo = store.get_repository(repo_id);
        if (!opt_repo) {
            failed++;
            dres.repository_name = "<missing>";
            dres.status = RunStatus::Failed;
            dres.error_message = "Destination repository '" + repo_id + "' not found";
            log("ERROR", *dres.error_message);
            run.destination_results.push_back(std::move(dres));
            continue;
        }
        const auto& rcfg = *opt_repo;
        dres.repository_name = rcfg.name;
        dres.repository_path = rcfg.path;

        try {
            if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
                throw BackupCancelledError();
            }
            // Opening the repository establishes the SMB session for the service account.
            auto repo = open_repo_for_config(rcfg, creds);
            check_destination(rcfg.path, rcfg.min_free_bytes, true);
            auto brep = repo->backup(
                existing_sources, task.excludes, tags, task.id, task.name,
                on_progress, cancel_flag, rcfg.name, use_vss_flag);

            bool dest_partial = source_partial;
            if (brep.files_failed > 0) {
                dest_partial = true;
                is_partial = true;
                std::string sample;
                for (size_t i = 0; i < brep.failed_files.size() && i < 3; ++i) {
                    if (i > 0) sample += ", ";
                    sample += brep.failed_files[i];
                }
                log(
                    "WARN",
                    "Destination '" + rcfg.name + "': " + std::to_string(brep.files_failed) +
                    " archivo(s) bloqueado(s) o ilegible(s) (ej: " + sample + "); marcando como parcial.");
            }
            if (!brep.tag_error.empty()) {
                const auto key = untagged_partial_key(task.id);
                store.set_setting(key, store.get_setting(key).value_or("") + " " + brep.snapshot_id);
                log("WARN", "Destination '" + rcfg.name + "': no se pudo etiquetar el snapshot como parcial: " + brep.tag_error);
            }

            succeeded++;
            dres.status = dest_partial ? RunStatus::Partial : RunStatus::Success;
            dres.snapshot_id = brep.snapshot_id;
            dres.tree_id = brep.tree_id;
            dres.files_new = brep.files_new;
            dres.files_changed = brep.files_changed;
            dres.files_unmodified = brep.files_unmodified;
            dres.total_files = brep.total_files_processed;
            dres.total_bytes = brep.total_bytes_processed;
            dres.data_added_packed_bytes = brep.data_added_packed_bytes;
            dres.duration_ms = brep.duration_ms;

            log(
                "INFO",
                "Destination '" + rcfg.name + "' OK: snapshot " + brep.snapshot_id.substr(0, 8) +
                " in " + std::to_string(brep.duration_ms) + " ms (new=" + std::to_string(brep.files_new) +
                ", changed=" + std::to_string(brep.files_changed) + ", unmodified=" + std::to_string(brep.files_unmodified) + ")");

            if (dres.status == RunStatus::Success && brep.tree_id.empty()) {
                is_partial = true;
                dres.status = RunStatus::Partial;
                dres.error_message = "No se pudo verificar la identidad del snapshot";
            }
        } catch (const BackupCancelledError&) {
            dres.status = RunStatus::Cancelled;
            dres.error_message = "Cancelado por el usuario";
            log("WARN", "Destination '" + rcfg.name + "' cancelled by user");
            run.destination_results.push_back(std::move(dres));
            return finish_cancelled();
        } catch (const std::exception& ex) {
            failed++;
            dres.status = RunStatus::Failed;
            dres.error_message = ex.what();
            log("ERROR", "Destination '" + rcfg.name + "' failed: " + ex.what());
        }
        run.destination_results.push_back(std::move(dres));
    }

    run.status = (succeeded == 0)
        ? RunStatus::Failed
        : ((failed > 0 || is_partial) ? RunStatus::Partial : RunStatus::Success);

    // Every destination is verified, confirmed and pruned on its own: one that is offline, or a file
    // that is always locked, must not stop the others from being checked nor let them fill up.
    struct Maintenance {
        std::unique_ptr<AoniRepo> repo;
        std::vector<std::string> expired;
        bool verified = false; // its snapshot, its files and the repository: required to delete anything
    };
    std::vector<Maintenance> maintenance(run.destination_results.size());
    bool maintenance_cancelled = false;
    auto degrade = [&](DestinationRunResult& dest, const std::string& error) {
        dest.status = RunStatus::Partial;
        dest.error_message = error;
        if (run.status == RunStatus::Success) run.status = RunStatus::Partial;
    };
    const std::string untagged_partial = store.get_setting(untagged_partial_key(task.id)).value_or("");

    for (size_t i = 0; i < maintenance.size() && !maintenance_cancelled; ++i) {
        auto& dest = run.destination_results[i];
        auto& work = maintenance[i];
        if (!dest.snapshot_id || !dest.tree_id || dest.tree_id->empty()) continue;
        try {
            if (cancelled()) throw BackupCancelledError();
            auto cfg = store.get_repository(dest.repository_id);
            if (!cfg) throw std::runtime_error("Destino eliminado durante el respaldo");
            work.repo = open_repo_for_config(*cfg, creds);
            std::vector<RetentionCandidate> candidates;
            bool found = false;
            for (const auto& s : work.repo->list_snapshots(task.id)) {
                auto has_tag = [&s](const char* tag) { return std::find(s.tags.begin(), s.tags.end(), tag) != s.tags.end(); };
                const bool partial = has_tag("partial") || untagged_partial.find(s.id) != std::string::npos;
                const bool current = s.id == *dest.snapshot_id;
                if (current && s.tree_id == *dest.tree_id && partial == (dest.status == RunStatus::Partial)) found = true;
                const bool unconfirmed = needs_confirmation && has_tag("pending") && !current;
                candidates.push_back({s.id, s.tree_id, s.time_unix, year_month_local(s.time_unix),
                                      partial || unconfirmed, has_tag("parked")});
            }
            if (!found) throw std::runtime_error("Snapshot ausente o con identidad distinta");
            verify_files(task, *work.repo, *dest.snapshot_id, cancel_flag);

            std::vector<std::string> expired;
            if (task.retention.auto_prune && !work.repo->is_append_only()) {
                expired = plan_retention(candidates, task.retention, now_unix_secs(), true,
                    [&](const RetentionCandidate& a, const RetentionCandidate& b) {
                        if (cancelled()) throw BackupCancelledError();
                        return work.repo->snapshots_have_same_content(a.id, b.id);
                    }).delete_ids;
            }

            // Integrity: structure before every purge; one part of the data each week.
            const std::string key = "data_check:" + dest.repository_id;
            const auto data = plan_data_check(store.get_setting(key), now_unix_secs());
            if (data.due || !expired.empty()) {
                report_phase(dest.repository_name, data.due
                    ? "verificando datos (parte " + std::to_string(data.part) + " de " + std::to_string(DATA_CHECK_PARTS) + ")"
                    : "verificando integridad");
                const auto report = data.due ? work.repo->check_data_part(data.part, DATA_CHECK_PARTS, cancel_flag)
                                             : work.repo->check(false, 100, cancel_flag);
                if (report.locked) throw std::runtime_error("el destino está en uso por otro proceso o equipo; se reintentará en la próxima corrida");
                if (!report.ok) throw std::runtime_error("Integridad del repositorio. " + report.details);
                if (data.due) store.set_setting(key, data.record);
            }
            work.expired = std::move(expired);
            work.verified = true;
        } catch (const BackupCancelledError&) {
            maintenance_cancelled = true;
        } catch (const std::exception& ex) {
            degrade(dest, std::string("Verificación fallida: ") + ex.what());
            log("WARN", "Se suspendió la retención de '" + dest.repository_name + "': " + *dest.error_message);
        }
    }

    bool hooks_ok = true;     // none failed
    bool hooks_passed = true; // and all of them ran
    for (const auto& hook : task.post_hooks) {
        if (maintenance_cancelled || cancelled()) {
            maintenance_cancelled = true;
            hooks_ok = hooks_passed = false;
            if (run.status == RunStatus::Success) run.status = RunStatus::Partial;
            log("WARN", "Post-hook '" + hook.command + "' no se ejecutó: la tarea fue cancelada");
            continue;
        }
        if (hook.skip_on_error && run.status != RunStatus::Success) {
            hooks_passed = false;
            continue;
        }
        hctx.status = run_status_str(run.status);
        try {
            auto out = run_hook(hook, hctx, cancel_flag);
            if (out.status == HookStatus::Ok) {
                log("INFO", "Post-hook '" + hook.command + "' OK");
                continue;
            }
            if (out.status == HookStatus::Cancelled) maintenance_cancelled = true;
            log("ERROR", "Post-hook '" + hook.command + (out.status == HookStatus::Cancelled ? "' cancelado"
                : "' falló (código " + std::to_string(out.exit_code.value_or(-1)) + ")"));
        } catch (const std::exception& ex) {
            log("ERROR", std::string("Post-hook error: ") + ex.what());
        }
        hooks_ok = hooks_passed = false;
        if (run.status == RunStatus::Success) run.status = RunStatus::Partial;
    }

    // A failed hook may be the user's own verification: it holds back every destination.
    for (size_t i = 0; i < maintenance.size() && hooks_ok && !maintenance_cancelled; ++i) {
        auto& dest = run.destination_results[i];
        auto& work = maintenance[i];
        if (!work.verified) continue;
        if (needs_confirmation && hooks_passed && dest.status == RunStatus::Success) {
            try {
                dest.snapshot_id = work.repo->change_snapshot_tag(*dest.snapshot_id, "pending", false);
            } catch (const std::exception& ex) {
                degrade(dest, ex.what());
                log("ERROR", *dest.error_message);
                continue;
            }
        }
        if (work.expired.empty()) continue;
        try {
            if (cancelled()) throw BackupCancelledError();
            report_phase(dest.repository_name, "eliminando " + std::to_string(work.expired.size()) + " snapshots vencidos");
            dest.pruned_snapshots = work.repo->delete_snapshots_and_prune(work.expired, cancel_flag);
            log("INFO", "Purga de " + dest.repository_name + ": " + std::to_string(dest.pruned_snapshots) + " snapshots");
        } catch (const BackupCancelledError&) {
            maintenance_cancelled = true;
        } catch (const std::exception& ex) {
            degrade(dest, std::string("Purga fallida: ") + ex.what());
            log("WARN", *dest.error_message);
        }
    }
    if (maintenance_cancelled) log("WARN", "Verificación o purga cancelada: se retoma en la próxima corrida");

    // Remember what the unavailable destinations missed. Runs with hooks or file verification
    // are copied too, but stay "pending" because those checks never ran for them.
    if (succeeded > 0) {
        const bool confirm = !is_partial && task.post_hooks.empty() && task.verify_files.empty();
        for (const auto& dest : run.destination_results) {
            if (dest.status != RunStatus::Failed) continue;
            try {
                add_pending_sync(store, task.id, {run.id, dest.repository_id, confirm});
                log("WARN", "Pendiente de sincronizar: " + dest.repository_name);
            } catch (const std::exception& ex) {
                log("ERROR", "No se pudo anotar la copia pendiente a " + dest.repository_name + ": " + ex.what());
            }
        }
    }
    run.finished_at = now_utc_iso();
    run.summary = std::to_string(succeeded) + "/" + std::to_string(task.repository_ids.size()) +
        " destination(s) succeeded (" + run_status_str(run.status) + ")";
    if (maintenance_cancelled) *run.summary += "; verificación o purga cancelada";
    if (lost_logs > 0) *run.summary += "; no se pudieron guardar " + std::to_string(lost_logs) + " líneas del registro";
    store.update_run(run);
    dispatch_run_notifications(store, run);
    return run;
}

SchedulePass find_due_tasks(Store& store, int64_t now_unix) {
    SchedulePass pass;
    std::vector<BrokenTask> broken;
    for (const auto& t : store.list_tasks(&broken)) {
        if (!t.enabled) continue;
        try {
            const auto runs = store.list_runs(t.id, 10);
            const auto last = runs.empty() ? std::nullopt : std::optional<int64_t>(runs[0].started_unix);
            if (schedule_is_due(t.schedule, last, 0, now_unix) || retry_is_due(t.schedule, runs, now_unix)) {
                pass.due.push_back(t.id);
            }
        } catch (const std::exception& ex) {
            pass.problems.push_back({t.name, std::string("No se pudo programar la tarea: ") + ex.what()});
        }
    }
    for (const auto& b : broken) {
        if (!b.enabled) continue;
        // Recorded as a failed run, once a day, so it shows and notifies like any other failure.
        const auto runs = store.list_runs(b.id, 1);
        if (!runs.empty() && runs[0].status == RunStatus::Failed && now_unix - runs[0].started_unix < 24 * 3600) continue;
        TaskRunRecord run;
        run.id = generate_uuid_v4();
        run.task_id = b.id;
        run.task_name = b.name;
        run.started_at = now_utc_iso();
        run.finished_at = run.started_at;
        run.started_unix = now_unix;
        run.status = RunStatus::Failed;
        run.summary = "La configuración guardada de esta tarea está dañada y no se puede ejecutar: volvé a crearla";
        store.create_run(run);
        store.append_log(run.id, "ERROR", b.error);
        dispatch_run_notifications(store, run);
        pass.problems.push_back({b.name, *run.summary});
    }
    return pass;
}

} // namespace aoni
