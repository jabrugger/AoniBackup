#include "core/runner.hpp"
#include "core/hooks.hpp"
#include "core/notify.hpp"
#include "core/power.hpp"
#include "core/preflight.hpp"
#include "core/retention.hpp"
#include "core/vss.hpp"

#include <algorithm>
#include <filesystem>
#include <stdexcept>

namespace aoni {

namespace fs = std::filesystem;

std::pair<RepositoryConfig, std::string> register_repository(
    Store& store,
    CredentialStore& creds,
    const std::string& name,
    const std::string& path,
    int zstd_level,
    std::optional<uint64_t> min_free_bytes,
    std::optional<std::string> existing_recovery_key) {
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

    RepositoryConfig cfg;
    cfg.id = repo_id;
    cfg.name = name;
    cfg.path = path;
    cfg.zstd_level = zstd_level;
    cfg.min_free_bytes = min_free_bytes;
    cfg.created_at = now_utc_iso();
    store.upsert_repository(cfg);

    return {cfg, key};
}

std::unique_ptr<AoniRepo> open_repo_for_config(
    const RepositoryConfig& cfg,
    CredentialStore& creds) {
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
            store.append_log(
                run.id, "WARN",
                "VSS solicitado, pero el proceso no tiene privilegios de Administrador; "
                "continuando sin instantanea VSS.");
        }
    }

    // 3. Multi-destination backup with fault isolation
    std::vector<std::string> tags = {"task:" + task.id};
    if (is_partial) tags.push_back("partial");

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
                existing_sources, task.excludes, tags, task.id, task.name, task.follow_symlinks,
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

            if (dres.status == RunStatus::Success && task.retention.auto_prune) {
                try {
                    auto snaps = repo->list_snapshots(task.id);
                    std::vector<RetentionCandidate> cands;
                    cands.reserve(snaps.size());
                    for (const auto& s : snaps) {
                        RetentionCandidate rc;
                        rc.id = s.id;
                        rc.tree_id = s.tree_id;
                        rc.time_unix = s.time_unix;
                        rc.year_month = year_month_local(s.time_unix);
                        rc.is_partial = std::find(s.tags.begin(), s.tags.end(), "partial") != s.tags.end();
                        rc.is_parked = std::find(s.tags.begin(), s.tags.end(), "parked") != s.tags.end();
                        cands.push_back(std::move(rc));
                    }
                    auto plan = plan_retention(
                        cands, task.retention, now_unix_secs(), true,
                        [&repo](const RetentionCandidate& a, const RetentionCandidate& b) {
                            return repo->snapshots_have_same_content(a.id, b.id);
                        });
                    if (!plan.delete_ids.empty()) {
                        if (repo->is_append_only()) {
                            store.append_log(
                                run.id, "INFO",
                                "Destination '" + rcfg.name + "' is append-only: skipping auto-prune of " +
                                std::to_string(plan.delete_ids.size()) + " snapshot(s)");
                        } else {
                            dres.pruned_snapshots = repo->delete_snapshots_and_prune(plan.delete_ids);
                            store.append_log(
                                run.id, "INFO",
                                "Destination '" + rcfg.name + "': pruned " + std::to_string(dres.pruned_snapshots) + " expired snapshot(s)");
                        }
                    }
                } catch (const std::exception& prune_ex) {
                    is_partial = true;
                    dres.status = RunStatus::Partial;
                    dres.error_message = std::string("Purga fallida: ") + prune_ex.what();
                    store.append_log(
                        run.id, "WARN",
                        "Destination '" + rcfg.name + "': respaldo OK, pero falló la retención/purga: " + prune_ex.what());
                }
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
    hctx.status = run_status_str(run.status);

    // 4. Post-hooks
    for (const auto& hook : task.post_hooks) {
        if (hook.skip_on_error && run.status == RunStatus::Failed) continue;
        try {
            auto out = run_hook(hook, hctx);
            store.append_log(run.id, out.status == HookStatus::Ok ? "INFO" : "WARN",
                "Post-hook '" + hook.command + "' finished (" + std::to_string(out.duration_ms) + " ms)");
        } catch (const std::exception& ex) {
            store.append_log(run.id, "ERROR", std::string("Post-hook error: ") + ex.what());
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
