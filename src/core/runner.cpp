#include "core/destsync.hpp"
#include "core/netshare.hpp"
#include "core/runner.hpp"
#include "core/hooks.hpp"
#include "core/notify.hpp"
#include "core/power.hpp"
#include "core/preflight.hpp"
#include "core/retention.hpp"
#include "core/vss.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace aoni {

namespace fs = std::filesystem;

static void verify_files(const TaskConfig& task, const AoniRepo& repo, const std::string& id) {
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
        if (!repo.stream_file_bytes(id, internal, 0, it->size, [&](const uint8_t* data, size_t len) {
            buffer.resize(len);
            input.read(reinterpret_cast<char*>(buffer.data()), len);
            return input && std::equal(buffer.begin(), buffer.end(), data);
        })) throw std::runtime_error("Contenido diferente: " + file);
    }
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
        AoniRepo::init(path, key, zstd_level);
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
    store.append_log(
        run.id, "INFO",
        "Starting task '" + task.name + "' (" + std::to_string(task.sources.size()) +
        " source(s), " + std::to_string(task.repository_ids.size()) + " destination(s))");

    HookContext hctx{task.id, task.name, run.id, "running"};
    bool is_partial = false;

    // Destinations that missed earlier runs get them before this one is added.
    try {
        if (const size_t n = sync_pending_destinations(store, creds, task.id, cancel_flag)) {
            store.append_log(run.id, "INFO", "Sincronizados " + std::to_string(n) + " snapshot(s) pendientes");
        }
    } catch (const std::exception& ex) {
        store.append_log(run.id, "WARN", std::string("No se pudieron sincronizar pendientes: ") + ex.what());
    }

    // 1. Pre-hooks
    for (const auto& hook : task.pre_hooks) {
        try {
            auto out = run_hook(hook, hctx);
            if (out.status == HookStatus::Ok) {
                store.append_log(run.id, "INFO", "Pre-hook '" + hook.command + "' OK (" + std::to_string(out.duration_ms) + " ms)");
            } else if (out.status == HookStatus::Partial) {
                is_partial = true;
                store.append_log(run.id, "WARN", "Pre-hook '" + hook.command + "' returned partial exit code; skipping rotation");
            } else {
                std::string msg = "Pre-hook '" + hook.command + "' failed";
                store.append_log(run.id, "ERROR", msg);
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
            store.append_log(run.id, "ERROR", msg);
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
        store.append_log(run.id, "ERROR", msg);
        run.status = RunStatus::Failed;
        run.finished_at = now_utc_iso();
        run.summary = msg;
        store.update_run(run);
        dispatch_run_notifications(store, run);
        return run;
    }
    if (existing_sources.size() < task.sources.size()) {
        is_partial = true;
        store.append_log(run.id, "WARN", "Some source paths were missing; marking run as partial");
    }

    // 2.5. Optional Windows VSS shadow copy (handled natively by the engine when elevated)
    bool use_vss_flag = false;
    if (task.use_vss) {
        if (is_process_elevated()) {
            use_vss_flag = true;
            store.append_log(run.id, "INFO", "VSS activo: usando instantanea de volumen (shadow copy).");
        } else {
            is_partial = true;
            store.append_log(
                run.id, "WARN",
                "VSS solicitado, pero el proceso no tiene privilegios de Administrador; "
                "continuando sin instantanea VSS.");
        }
    }

    // 3. Multi-destination backup with fault isolation
    std::vector<std::string> tags = {"task:" + task.id, "run:" + run.id};
    if (is_partial) tags.push_back("partial");
    const bool needs_confirmation = task.repository_ids.size() > 1 || !task.post_hooks.empty() || !task.verify_files.empty();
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
            store.append_log(run.id, "ERROR", *dres.error_message);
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
            check_destination(rcfg.path, rcfg.min_free_bytes, true);
            auto repo = open_repo_for_config(rcfg, creds);
            auto brep = repo->backup(
                existing_sources, task.excludes, tags, task.id, task.name,
                on_progress, cancel_flag, rcfg.name, use_vss_flag);

            bool dest_partial = is_partial;
            if (brep.files_failed > 0) {
                dest_partial = true;
                is_partial = true;
                std::string sample;
                for (size_t i = 0; i < brep.failed_files.size() && i < 3; ++i) {
                    if (i > 0) sample += ", ";
                    sample += brep.failed_files[i];
                }
                store.append_log(
                    run.id, "WARN",
                    "Destination '" + rcfg.name + "': " + std::to_string(brep.files_failed) +
                    " archivo(s) bloqueado(s) o ilegible(s) (ej: " + sample + "); marcando como parcial y omitiendo rotacion.");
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

            store.append_log(
                run.id, "INFO",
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
            store.append_log(run.id, "WARN", "Destination '" + rcfg.name + "' cancelled by user");
            run.destination_results.push_back(std::move(dres));
            run.status = RunStatus::Cancelled;
            run.finished_at = now_utc_iso();
            run.summary = "Cancelado por el usuario";
            store.update_run(run);
            return run;
        } catch (const std::exception& ex) {
            failed++;
            dres.status = RunStatus::Failed;
            dres.error_message = ex.what();
            store.append_log(run.id, "ERROR", "Destination '" + rcfg.name + "' failed: " + ex.what());
        }
        run.destination_results.push_back(std::move(dres));
    }

    run.status = (succeeded == 0)
        ? RunStatus::Failed
        : ((failed > 0 || is_partial) ? RunStatus::Partial : RunStatus::Success);
    // Plan every destination before allowing any destructive operation.
    struct PlannedRotation {
        std::unique_ptr<AoniRepo> repo;
        std::vector<std::string> expired;
    };
    std::vector<PlannedRotation> rotations;
    if (run.status == RunStatus::Success) {
        for (auto& dest : run.destination_results) {
            try {
                auto cfg = store.get_repository(dest.repository_id);
                if (!cfg) throw std::runtime_error("Destino eliminado durante el respaldo");
                auto repo = open_repo_for_config(*cfg, creds);
                auto snaps = repo->list_snapshots(task.id);
                std::vector<RetentionCandidate> candidates;
                bool found = false;
                for (const auto& s : snaps) {
                    const bool partial = std::find(s.tags.begin(), s.tags.end(), "partial") != s.tags.end();
                    const bool parked = std::find(s.tags.begin(), s.tags.end(), "parked") != s.tags.end();
                    if (s.id == dest.snapshot_id && s.tree_id == dest.tree_id && !partial) found = true;
                    const bool pending = std::find(s.tags.begin(), s.tags.end(), "pending") != s.tags.end();
                    candidates.push_back({s.id, s.tree_id, s.time_unix, year_month_local(s.time_unix),
                                          partial || (pending && s.id != dest.snapshot_id), parked});
                }
                if (!found) throw std::runtime_error("Snapshot ausente, parcial o con identidad distinta");
                verify_files(task, *repo, *dest.snapshot_id);
                RetentionPlan plan;
                if (task.retention.auto_prune && !repo->is_append_only()) {
                    plan = plan_retention(candidates, task.retention, now_unix_secs(), true,
                        [&repo](const RetentionCandidate& a, const RetentionCandidate& b) {
                            return repo->snapshots_have_same_content(a.id, b.id);
                        });
                }
                rotations.push_back({std::move(repo), std::move(plan.delete_ids)});
            } catch (const std::exception& ex) {
                dest.status = run.status = RunStatus::Partial;
                dest.error_message = std::string("Verificación fallida: ") + ex.what();
                store.append_log(run.id, "WARN", "Se suspendió la retención: " + *dest.error_message);
                break;
            }
        }
    }
    const bool pruning = std::any_of(rotations.begin(), rotations.end(),
        [](const PlannedRotation& r) { return !r.expired.empty(); });
    // Integrity: structure before every purge; one part of the data per destination each week.
    if (run.status == RunStatus::Success) {
        for (size_t i = 0; i < rotations.size(); ++i) {
            try {
                const std::string key = "data_check:" + run.destination_results[i].repository_id;
                const auto data = plan_data_check(store.get_setting(key), now_unix_secs());
                if (!data.due && !pruning) continue;
                const auto report = data.due ? rotations[i].repo->check_data_part(data.part, DATA_CHECK_PARTS)
                                             : rotations[i].repo->check(false);
                if (report.locked) throw std::runtime_error("el destino está en uso por otro proceso o equipo; se reintentará en la próxima corrida");
                if (!report.ok) throw std::runtime_error("Integridad del repositorio. " + report.details);
                if (data.due) store.set_setting(key, data.record);
            } catch (const std::exception& ex) {
                auto& dest = run.destination_results[i];
                dest.status = run.status = RunStatus::Partial;
                dest.error_message = std::string("Verificación fallida: ") + ex.what();
                store.append_log(run.id, "WARN", "Se suspendió la retención: " + *dest.error_message);
                break;
            }
        }
    }

    for (const auto& hook : task.post_hooks) {
        if (hook.skip_on_error && run.status != RunStatus::Success) continue;
        hctx.status = run_status_str(run.status);
        try {
            auto out = run_hook(hook, hctx);
            if (out.status != HookStatus::Ok) {
                if (run.status == RunStatus::Success) run.status = RunStatus::Partial;
                store.append_log(run.id, "ERROR", "Post-hook '" + hook.command + "' falló (código " +
                    std::to_string(out.exit_code.value_or(-1)) + ")");
            } else {
                store.append_log(run.id, "INFO", "Post-hook '" + hook.command + "' OK");
            }
        } catch (const std::exception& ex) {
            if (run.status == RunStatus::Success) run.status = RunStatus::Partial;
            store.append_log(run.id, "ERROR", std::string("Post-hook error: ") + ex.what());
        }
    }

    if (run.status == RunStatus::Success && needs_confirmation) {
        for (size_t i = 0; i < rotations.size(); ++i) {
            auto& dest = run.destination_results[i];
            try {
                const auto original = *dest.snapshot_id;
                dest.snapshot_id = rotations[i].repo->change_snapshot_tag(original, "pending", false);
                auto& expired = rotations[i].expired;
                expired.erase(std::remove(expired.begin(), expired.end(), original), expired.end());
            } catch (const std::exception& ex) {
                dest.status = run.status = RunStatus::Partial;
                dest.error_message = ex.what();
                store.append_log(run.id, "ERROR", *dest.error_message);
                break;
            }
        }
    }
    if (run.status == RunStatus::Success && pruning) {
        for (size_t i = 0; i < rotations.size(); ++i) {
            auto& rotation = rotations[i];
            if (rotation.expired.empty()) continue;
            auto& dest = run.destination_results[i];
            try {
                if (cancel_flag && cancel_flag->load()) throw BackupCancelledError();
                dest.pruned_snapshots = rotation.repo->delete_snapshots_and_prune(rotation.expired);
                store.append_log(run.id, "INFO", "Purga de " + dest.repository_name + ": " +
                    std::to_string(dest.pruned_snapshots) + " snapshots");
            } catch (const std::exception& ex) {
                dest.status = run.status = RunStatus::Partial;
                dest.error_message = std::string("Purga fallida: ") + ex.what();
                store.append_log(run.id, "WARN", *dest.error_message);
                break;
            }
        }
    }
    // Remember what the unavailable destinations missed. Runs with hooks or file verification
    // are copied too, but stay "pending" because those checks never ran for them.
    if (succeeded > 0) {
        const bool confirm = !is_partial && task.post_hooks.empty() && task.verify_files.empty();
        for (const auto& dest : run.destination_results) {
            if (dest.status != RunStatus::Failed) continue;
            add_pending_sync(store, task.id, {run.id, dest.repository_id, confirm});
            store.append_log(run.id, "WARN", "Pendiente de sincronizar: " + dest.repository_name);
        }
    }
    run.finished_at = now_utc_iso();
    run.summary = std::to_string(succeeded) + "/" + std::to_string(task.repository_ids.size()) +
        " destination(s) succeeded (" + run_status_str(run.status) + ")";
    store.update_run(run);
    dispatch_run_notifications(store, run);
    return run;
}

} // namespace aoni
