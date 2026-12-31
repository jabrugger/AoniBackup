#include "core/modeswitch.hpp"

#include "core/netshare.hpp"

#include <algorithm>
#include <set>

namespace aoni {

namespace fs = std::filesystem;

namespace {

constexpr const char* HANDED_TO = "mode_handed_to";
constexpr const char* RECEIVED_FROM = "mode_received_from";

/// True when `next` holds what `previous` handed over in its last mode change.
bool succeeded_by(const Store& previous, const Store& next) {
    const auto handed = previous.get_setting(HANDED_TO);
    return handed && !handed->empty() && handed == next.get_setting(RECEIVED_FROM);
}

std::string unique_name(const std::string& name, const std::set<std::string>& used) {
    std::string out = name;
    for (int n = 2; used.count(out); ++n) out = name + " (" + std::to_string(n) + ")";
    return out;
}

void merge(Store& to, const Store& from, const fs::path& from_db, bool from_is_older) {
    std::set<std::string> names;
    const auto own_repos = to.list_repositories();
    for (auto repo : from.list_repositories()) {
        names.clear();
        bool present = false;
        for (const auto& own : own_repos) {
            if (own.id == repo.id) present = true;
            else names.insert(own.name);
        }
        if (present && from_is_older) continue;
        repo.name = unique_name(repo.name, names);
        to.upsert_repository(repo);
    }
    const auto own_tasks = to.list_tasks();
    for (auto task : from.list_tasks()) {
        names.clear();
        bool keep_own = false;
        for (const auto& own : own_tasks) {
            if (own.id != task.id) names.insert(own.name);
            else keep_own = own.updated_at > task.updated_at || (own.updated_at == task.updated_at && from_is_older);
        }
        if (keep_own) continue;
        task.name = unique_name(task.name, names);
        to.upsert_task(task);
    }
    to.import_history(from_db, !from_is_older);
}

bool has_key(CredentialStore& creds, const std::string& id) {
    try {
        return !creds.get_repo_key(id).empty();
    } catch (const std::exception&) {
        return false;
    }
}

/// Returns false when neither side has the secret.
bool copy_secret(CredentialStore& from, CredentialStore& to, const std::string& id, bool keep_existing) {
    if (keep_existing && has_key(to, id)) return true;
    std::string secret;
    try {
        secret = from.get_repo_key(id);
    } catch (const std::exception&) {
        return has_key(to, id);
    }
    to.set_repo_key(id, secret);
    return true;
}

} // namespace

CarryOverReport carry_over_config(
    const fs::path& from_db, CredentialStore& from_creds, const fs::path& to_db, CredentialStore& to_creds) {
    CarryOverReport report;
    if (!fs::exists(from_db)) return report;

    Store from(from_db);
    Store to(to_db);
    const auto repos = from.list_repositories();
    const bool from_empty = repos.empty() && from.list_tasks().empty();
    const bool to_empty = to.list_repositories().empty() && to.list_tasks().empty();
    const bool from_is_newer = succeeded_by(to, from);
    const bool from_is_older = succeeded_by(from, to);
    if (from_empty && !from_is_newer) return report;

    // Keys first: a configuration without its keys cannot run.
    for (const auto& repo : repos) {
        bool ok = copy_secret(from_creds, to_creds, repo.id, from_is_older);
        if (!repo.net_user.empty()) ok = copy_secret(from_creds, to_creds, net_password_id(repo.id), from_is_older) && ok;
        if (!ok) report.missing_keys.push_back(repo.name);
    }

    if (from_is_newer || to_empty) {
        to.replace_with(from);
        report.result = CarryOver::Copied;
    } else {
        to.transaction([&]() { merge(to, from, from_db, from_is_older); });
        report.result = CarryOver::Merged;
    }

    const std::string token = generate_uuid_v4();
    to.set_setting(RECEIVED_FROM, token);
    to.set_setting(HANDED_TO, "");
    from.set_setting(HANDED_TO, token);
    return report;
}

void add_mode_notice(Store& store, const std::string& text) {
    if (text.empty()) return;
    const auto previous = store.get_setting(MODE_NOTICE_SETTING).value_or("");
    store.set_setting(MODE_NOTICE_SETTING, previous.empty() ? text : previous + "\n\n" + text);
}

std::string describe_carry_over(const CarryOverReport& report) {
    std::string out;
    if (report.result == CarryOver::Merged) {
        out = "Los dos modos tenían cambios propios, así que se combinaron sin borrar nada. "
              "Revisá la lista de tareas: puede reaparecer alguna que habías eliminado.";
    }
    if (!report.missing_keys.empty()) {
        if (!out.empty()) out += "\n\n";
        out += "No se encontró la clave o la contraseña de red de estos destinos:";
        for (const auto& name : report.missing_keys) out += "\n- " + name;
        out += "\nVolvé a agregarlos con su Recovery Key para que sigan respaldando.";
    }
    return out;
}

} // namespace aoni
