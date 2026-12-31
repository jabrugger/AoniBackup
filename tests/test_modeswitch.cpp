#include "test_helpers.hpp"

#include "core/modeswitch.hpp"
#include "core/netshare.hpp"
#include "core/vss.hpp"

#include <aclapi.h>
#include <sddl.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

namespace {

aoni::RepositoryConfig make_repo(const std::string& id, const std::string& name, const std::string& net_user = "") {
    aoni::RepositoryConfig r;
    r.id = id;
    r.name = name;
    r.path = "E:\\" + id;
    r.created_at = "2026-01-01T00:00:00Z";
    r.net_user = net_user;
    return r;
}

aoni::TaskConfig make_task(const std::string& id, const std::string& name, const std::string& updated) {
    aoni::TaskConfig t;
    t.id = id;
    t.name = name;
    t.sources = {"C:\\datos"};
    t.repository_ids = {"r1"};
    t.created_at = "2026-01-01T00:00:00Z";
    t.updated_at = updated;
    return t;
}

void add_run(aoni::Store& store, const std::string& id, const std::string& task_id) {
    aoni::TaskRunRecord run;
    run.id = id;
    run.task_id = task_id;
    run.task_name = task_id;
    run.started_at = "2026-01-02T00:00:00Z";
    run.started_unix = 1767312000;
    run.status = aoni::RunStatus::Success;
    store.create_run(run);
    store.append_log(id, "INFO", "log de " + id);
}

std::string owner_and_dacl(const fs::path& p) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    LPWSTR text = nullptr;
    REQUIRE(GetNamedSecurityInfoW(p.c_str(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                                  nullptr, nullptr, nullptr, nullptr, &sd) == ERROR_SUCCESS);
    REQUIRE(ConvertSecurityDescriptorToStringSecurityDescriptorW(
        sd, SDDL_REVISION_1, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &text, nullptr));
    std::string out = aoni::wide_to_utf8(text);
    LocalFree(text);
    LocalFree(sd);
    return out;
}

bool is_locked_down(const fs::path& p) {
    const auto s = owner_and_dacl(p);
    INFO(s);
    return s.starts_with("O:BAD:P") && s.find(";;;BU)") == std::string::npos && s.find(";;;AU)") == std::string::npos;
}

/// Makes the built-in Users group the owner, as if a standard user had created it.
void give_to_users(const fs::path& p) {
    const std::wstring cmd = L"icacls \"" + p.wstring() + L"\" /setowner *S-1-5-32-545 >nul 2>&1";
    REQUIRE(_wsystem(cmd.c_str()) == 0);
}

void write_file(const fs::path& p, const std::string& text) {
    std::ofstream(p, std::ios::binary) << text;
}

std::string read_file(const fs::path& p) {
    std::ifstream is(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(is), std::istreambuf_iterator<char>()};
}

} // namespace

TEST_CASE("switching modes back and forth keeps configuration, history and keys") {
    const auto tmp = make_temp_dir("modeswitch");
    const auto app_db = tmp / L"app" / L"aoni.db";
    const auto svc_db = tmp / L"svc" / L"aoni.db";
    aoni::MemoryCredentialStore app_keys, svc_keys;
    {
        aoni::Store app(app_db);
        app.upsert_repository(make_repo("r1", "Disco", "NAS\\backup"));
        app.upsert_task(make_task("t1", "Documentos", "2026-01-01T00:00:00Z"));
        app.upsert_task(make_task("t2", "Fotos", "2026-01-01T00:00:00Z"));
        app.set_setting("notifications", "avisos");
        add_run(app, "run-app", "t1");
    }
    app_keys.set_repo_key("r1", "clave-r1");
    app_keys.set_repo_key(aoni::net_password_id("r1"), "red");

    // Nothing to bring: the first installation starts clean.
    CHECK(aoni::carry_over_config(tmp / L"nada.db", app_keys, svc_db, svc_keys).result == aoni::CarryOver::Nothing);

    // Application -> service.
    auto rep = aoni::carry_over_config(app_db, app_keys, svc_db, svc_keys);
    CHECK(rep.result == aoni::CarryOver::Copied);
    CHECK(rep.missing_keys.empty());
    CHECK(aoni::describe_carry_over(rep).empty());
    CHECK(svc_keys.get_repo_key("r1") == "clave-r1");
    CHECK(svc_keys.get_repo_key(aoni::net_password_id("r1")) == "red");
    {
        aoni::Store svc(svc_db);
        CHECK(svc.list_tasks().size() == 2);
        CHECK(svc.get_setting("notifications") == "avisos");
        CHECK(svc.list_runs("t1").size() == 1);
        CHECK(svc.list_logs("run-app").size() == 1);
        // Changes made while the service is in charge.
        svc.delete_task("t2");
        svc.upsert_task(make_task("t1", "Documentos y mails", "2026-02-01T00:00:00Z"));
        svc.upsert_task(make_task("t3", "Base de datos", "2026-02-01T00:00:00Z"));
        svc.upsert_repository(make_repo("r2", "Nuevo"));
        add_run(svc, "run-svc", "t3");
    }
    svc_keys.set_repo_key("r2", "clave-r2");

    // Service -> application: exactly what the service had, so the deleted task stays deleted.
    rep = aoni::carry_over_config(svc_db, svc_keys, app_db, app_keys);
    CHECK(rep.result == aoni::CarryOver::Copied);
    CHECK(app_keys.get_repo_key("r2") == "clave-r2");
    {
        aoni::Store app(app_db);
        CHECK(app.get_task("t1")->name == "Documentos y mails");
        CHECK_FALSE(app.get_task("t2").has_value());
        CHECK(app.get_task("t3").has_value());
        CHECK(app.list_runs().size() == 2);
        app.delete_task("t3");
    }

    // And to the service again.
    CHECK(aoni::carry_over_config(app_db, app_keys, svc_db, svc_keys).result == aoni::CarryOver::Copied);
    CHECK_FALSE(aoni::Store(svc_db).get_task("t3").has_value());

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("databases that changed on their own are merged without losing anything") {
    // What versions up to 0.1.3 left behind: both modes with their own changes and no hand-over record.
    const auto tmp = make_temp_dir("modemerge");
    const auto app_db = tmp / L"app.db";
    const auto svc_db = tmp / L"svc.db";
    aoni::MemoryCredentialStore app_keys, svc_keys;
    {
        aoni::Store app(app_db);
        app.upsert_repository(make_repo("r1", "Disco"));
        app.upsert_repository(make_repo("r3", "Sin clave"));
        app.upsert_task(make_task("t1", "Vieja", "2026-01-01T00:00:00Z"));
        app.upsert_task(make_task("t2", "Documentos", "2026-01-01T00:00:00Z"));
        add_run(app, "run-app", "t2");
        aoni::Store svc(svc_db);
        svc.upsert_repository(make_repo("r1", "Disco"));
        svc.upsert_task(make_task("t1", "Nueva", "2026-03-01T00:00:00Z"));
        svc.upsert_task(make_task("t9", "Documentos", "2026-01-01T00:00:00Z")); // same name, another task
        add_run(svc, "run-svc", "t1");
    }
    svc_keys.set_repo_key("r1", "clave-r1"); // only the service has it

    const auto rep = aoni::carry_over_config(app_db, app_keys, svc_db, svc_keys);
    CHECK(rep.result == aoni::CarryOver::Merged);
    REQUIRE(rep.missing_keys.size() == 1);
    CHECK(rep.missing_keys[0] == "Sin clave");
    CHECK(aoni::describe_carry_over(rep).find("Sin clave") != std::string::npos);
    CHECK(svc_keys.get_repo_key("r1") == "clave-r1");
    {
        aoni::Store svc(svc_db);
        CHECK(svc.list_tasks().size() == 3);
        CHECK(svc.get_task("t1")->name == "Nueva");
        CHECK(svc.get_task("t9")->name == "Documentos");
        CHECK(svc.get_task("t2")->name == "Documentos (2)");
        CHECK(svc.list_repositories().size() == 2);
        CHECK(svc.list_runs().size() == 2);
        CHECK(svc.list_logs("run-app").size() == 1);
        CHECK(svc.list_logs("run-svc").size() == 1);
    }

    // The app copy was already handed over: entering the service again must not undo newer changes.
    {
        aoni::Store svc(svc_db);
        auto repo = make_repo("r1", "Disco renombrado");
        svc.upsert_repository(repo);
    }
    CHECK(aoni::carry_over_config(app_db, app_keys, svc_db, svc_keys).result == aoni::CarryOver::Merged);
    CHECK(aoni::Store(svc_db).get_repository("r1")->name == "Disco renombrado");

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("service data folder: legitimate data is kept and locked down") {
    if (!aoni::is_process_elevated()) {
        MESSAGE("skipped: needs administrator rights");
        return;
    }
    const auto tmp = make_temp_dir("svcdir_ok");
    const auto root = tmp / L"AoniBackup";

    // New folder, then a normal restart.
    CHECK(aoni::Store::secure_data_dir(root).empty());
    CHECK(is_locked_down(root));
    CHECK(is_locked_down(root / L"keys"));
    write_file(root / L"aoni.db", "datos");
    write_file(root / L"keys" / L"r1.key", "clave");
    CHECK(aoni::Store::secure_data_dir(root).empty());
    CHECK(is_locked_down(root / L"aoni.db"));
    CHECK(is_locked_down(root / L"keys" / L"r1.key"));
    CHECK(read_file(root / L"keys" / L"r1.key") == "clave");

    // A folder left by an earlier version: made by an admin account, with inherited permissions.
    const auto old = tmp / L"Anterior";
    fs::create_directories(old / L"keys");
    write_file(old / L"aoni.db", "datos");
    CHECK(aoni::Store::secure_data_dir(old).empty());
    CHECK(is_locked_down(old));
    CHECK(read_file(old / L"aoni.db") == "datos");

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("service data folder: whatever a standard user planted is never used") {
    if (!aoni::is_process_elevated()) {
        MESSAGE("skipped: needs administrator rights");
        return;
    }
    const auto tmp = make_temp_dir("svcdir_bad");
    std::error_code ec;

    // The whole folder belongs to a standard user.
    const auto root = tmp / L"AoniBackup";
    fs::create_directories(root / L"keys");
    write_file(root / L"aoni.db", "hook malicioso");
    give_to_users(root);
    auto moved = aoni::Store::secure_data_dir(root);
    REQUIRE(moved.size() == 1);
    CHECK(read_file(moved[0] / L"aoni.db") == "hook malicioso"); // set aside, not deleted
    CHECK_FALSE(fs::exists(root / L"aoni.db"));
    CHECK(is_locked_down(root));

    // An admin's folder that was open, where a standard user dropped the database.
    const auto open = tmp / L"Abierta";
    fs::create_directories(open / L"keys");
    write_file(open / L"aoni.db", "hook malicioso");
    write_file(open / L"keys" / L"buena.key", "clave");
    give_to_users(open / L"aoni.db");
    moved = aoni::Store::secure_data_dir(open);
    CHECK(moved.size() == 1);
    CHECK_FALSE(fs::exists(open / L"aoni.db"));
    CHECK(read_file(open / L"keys" / L"buena.key") == "clave");
    CHECK(aoni::Store::secure_data_dir(open).empty()); // what was set aside is not reported again

    // Links: neither followed nor used, and what they point to is left alone.
    const auto victim = tmp / L"Victima";
    fs::create_directories(victim);
    write_file(victim / L"dato.txt", "ajeno");
    const auto before = owner_and_dacl(victim);
    const auto linked = tmp / L"Enlazada";
    fs::create_directories(linked);
    REQUIRE(_wsystem((L"mklink /J \"" + (linked / L"keys").wstring() + L"\" \"" + victim.wstring() + L"\" >nul").c_str()) == 0);
    CHECK(aoni::Store::secure_data_dir(linked).size() == 1);
    CHECK(owner_and_dacl(victim) == before);
    CHECK(fs::is_empty(linked / L"keys"));
    CHECK(read_file(victim / L"dato.txt") == "ajeno");

    fs::remove_all(tmp, ec);
}
