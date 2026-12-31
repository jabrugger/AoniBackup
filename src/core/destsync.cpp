#include "core/destsync.hpp"

#include "core/repo.hpp"
#include "core/runner.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <map>
#include <mutex>
#include <set>

namespace aoni {

namespace {

std::recursive_mutex sync_mu; // the pending list is read, modified and written back

std::string key_for(const std::string& task_id) {
    return "pending_sync:" + task_id;
}

void save(Store& store, const std::string& task_id, const std::vector<PendingSync>& items) {
    auto arr = nlohmann::json::array();
    for (const auto& i : items) arr.push_back({{"run", i.run_id}, {"dest", i.dest_id}, {"confirm", i.confirm}});
    store.set_setting(key_for(task_id), arr.dump());
}

bool has_tag(const SnapshotSummary& s, const std::string& tag) {
    return std::find(s.tags.begin(), s.tags.end(), tag) != s.tags.end();
}

/// Adds a line to the run's log. Copies are retried every few minutes: the same line is not repeated.
void note(Store& store, const std::string& run_id, const std::string& level, const std::string& message) {
    try {
        const auto logs = store.list_logs(run_id);
        if (logs.empty() || logs.back().message != message) store.append_log(run_id, level, message);
    } catch (const std::exception&) {
        // The run may be gone from the history; the copy itself does not depend on it.
    }
}

} // namespace

std::vector<PendingSync> pending_syncs(const Store& store, const std::string& task_id) {
    std::vector<PendingSync> out;
    const auto raw = store.get_setting(key_for(task_id));
    if (!raw) return out;
    auto arr = nlohmann::json::parse(*raw, nullptr, false);
    if (!arr.is_array()) return out;
    for (const auto& j : arr) {
        out.push_back({j.value("run", ""), j.value("dest", ""), j.value("confirm", false)});
    }
    return out;
}

void add_pending_sync(Store& store, const std::string& task_id, const PendingSync& item) {
    std::lock_guard<std::recursive_mutex> lock(sync_mu);
    auto items = pending_syncs(store, task_id);
    items.push_back(item);
    save(store, task_id, items);
}

size_t sync_pending_destinations(
    Store& store, CredentialStore& creds, const std::string& task_id, std::atomic<bool>* cancel_flag) {
    std::lock_guard<std::recursive_mutex> lock(sync_mu);
    auto items = pending_syncs(store, task_id);
    if (items.empty()) return 0;
    const auto task = store.get_task(task_id);
    if (!task) return 0;

    std::map<std::string, std::unique_ptr<AoniRepo>> repos; // only the reachable ones
    std::map<std::string, std::string> names, open_errors;
    for (const auto& id : task->repository_ids) {
        names[id] = id;
        try {
            if (auto cfg = store.get_repository(id)) {
                names[id] = cfg->name;
                repos[id] = open_repo_for_config(*cfg, creds);
            }
        } catch (const std::exception& ex) {
            open_errors[id] = ex.what();
        }
    }
    const bool all_reachable = repos.size() == task->repository_ids.size();
    auto cancelled = [&]() { return cancel_flag && cancel_flag->load(); };
    auto find_run = [&](const std::string& repo_id, const std::string& run_tag) {
        for (const auto& s : repos.at(repo_id)->list_snapshots(task_id)) {
            if (has_tag(s, run_tag)) return std::optional<SnapshotSummary>(s);
        }
        return std::optional<SnapshotSummary>();
    };

    size_t copied = 0;
    std::set<size_t> done;
    std::set<std::string> blocked_runs; // runs still missing somewhere
    for (size_t i = 0; i < items.size(); ++i) {
        const auto& item = items[i];
        const std::string tag = "run:" + item.run_id;
        const auto& ids = task->repository_ids;
        if (std::find(ids.begin(), ids.end(), item.dest_id) == ids.end()) {
            done.insert(i); // the task no longer uses that destination
            continue;
        }
        bool ok = false;
        const std::string& dest_name = names[item.dest_id];
        if (const auto err = open_errors.find(item.dest_id); err != open_errors.end()) {
            note(store, item.run_id, "WARN", "'" + dest_name + "' sigue sin estar disponible: " + err->second);
        }
        if (repos.count(item.dest_id) && !cancelled()) {
            try {
                ok = find_run(item.dest_id, tag).has_value();
                for (const auto& [source_id, source] : repos) {
                    if (ok || source_id == item.dest_id) continue;
                    if (const auto snap = find_run(source_id, tag)) {
                        auto& dest = *repos.at(item.dest_id);
                        dest.copy_snapshot_from(*source, snap->id, cancel_flag);
                        ++copied;
                        ok = true;
                        note(store, item.run_id, "INFO", "Copiado a '" + dest_name + "' desde '" + names[source_id] + "'" +
                            (dest.shares_chunks_with(*source) ? "" :
                             ". Estos destinos se crearon por separado, así que lo copiado puede ocupar hasta el doble; "
                             "para evitarlo hay que volver a crear uno de los dos"));
                    }
                }
                if (!ok && all_reachable && !cancelled()) {
                    // Retention already removed it from every destination: there is nothing left to copy.
                    done.insert(i);
                    note(store, item.run_id, "INFO", "Ya no hace falta copiarlo a '" + dest_name + "': la retención lo eliminó");
                    continue;
                }
            } catch (const std::exception& ex) {
                ok = false;
                if (!cancelled()) {
                    note(store, item.run_id, "ERROR", "No se pudo copiar a '" + dest_name + "': " + ex.what());
                }
            }
        }
        if (ok) done.insert(i);
        else blocked_runs.insert(item.run_id);
    }

    // Once every destination holds a run it stops being "pending" and retention may count it.
    for (size_t i = 0; i < items.size(); ++i) {
        const auto& item = items[i];
        if (!done.count(i) || !item.confirm || blocked_runs.count(item.run_id)) continue;
        try {
            for (const auto& id : task->repository_ids) {
                const auto snap = find_run(id, "run:" + item.run_id); // throws if unreachable
                if (snap && has_tag(*snap, "pending")) repos.at(id)->change_snapshot_tag(snap->id, "pending", false);
            }
        } catch (const std::exception&) {
            done.erase(i); // retry later
        }
    }

    std::vector<PendingSync> left;
    for (size_t i = 0; i < items.size(); ++i) {
        const bool waiting_confirm = items[i].confirm && blocked_runs.count(items[i].run_id);
        if (!done.count(i) || waiting_confirm) left.push_back(items[i]);
    }
    save(store, task_id, left);
    return copied;
}

size_t sync_all_pending(Store& store, CredentialStore& creds, std::atomic<bool>* cancel_flag) {
    size_t copied = 0;
    std::string errors;
    for (const auto& t : store.list_tasks()) {
        try {
            copied += sync_pending_destinations(store, creds, t.id, cancel_flag);
        } catch (const std::exception& ex) {
            errors += (errors.empty() ? "" : "; ") + t.name + ": " + ex.what();
        }
    }
    if (!errors.empty()) throw std::runtime_error("No se pudieron sincronizar destinos: " + errors);
    return copied;
}

} // namespace aoni
