#include "test_helpers.hpp"

#include "core/destsync.hpp"
#include "core/hooks.hpp"
#include "core/repo.hpp"
#include "core/runner.hpp"
#include "core/service.hpp"

#include <sqlite3.h>
#include <tlhelp32.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

namespace fs = std::filesystem;

namespace {

void write_random(const fs::path& p, size_t mib) {
    std::ofstream os(p, std::ios::binary);
    for (size_t i = 0; i < mib; ++i) {
        const auto data = aoni::random_bytes(1024 * 1024);
        os.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    }
}

std::string u8(const fs::path& p) { return aoni::wide_to_utf8(p.wstring()); }

aoni::TaskConfig make_task(const std::string& id, const fs::path& src, std::vector<std::string> repos) {
    aoni::TaskConfig t;
    t.id = t.name = id;
    t.sources = {u8(src)};
    t.repository_ids = std::move(repos);
    t.created_at = t.updated_at = aoni::now_utc_iso();
    return t;
}

void run_sql(const fs::path& db_path, const char* sql) {
    sqlite3* db = nullptr;
    REQUIRE(sqlite3_open(u8(db_path).c_str(), &db) == SQLITE_OK);
    CHECK(sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(db);
}

bool wait_until(const std::function<bool()>& ready, int seconds) {
    for (int i = 0; i < seconds * 50; ++i) {
        if (ready()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

/// A lock file under its final name, which the engine gives it once it is completely written.
bool has_written_lock(const fs::path& locks) {
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(locks, ec)) {
        if (e.path().filename().wstring().size() == 64) return true;
    }
    return false;
}

HANDLE open_child_process(const wchar_t* exe_name) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return nullptr;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    HANDLE found = nullptr;
    for (BOOL more = Process32FirstW(snap, &entry); more && !found; more = Process32NextW(snap, &entry)) {
        if (entry.th32ParentProcessID == GetCurrentProcessId() && _wcsicmp(entry.szExeFile, exe_name) == 0) {
            found = OpenProcess(SYNCHRONIZE, FALSE, entry.th32ProcessID);
        }
    }
    CloseHandle(snap);
    return found;
}

} // namespace

TEST_CASE("a snapshot copied between destinations shares its data with the ones already there") {
    const auto tmp = make_temp_dir("copy_space");
    fs::create_directories(tmp / L"src");
    write_random(tmp / L"src" / L"datos.bin", 24);

    auto store = aoni::Store::open_in_memory();
    aoni::MemoryCredentialStore creds;
    auto [a, ka] = aoni::register_repository(store, creds, "A", u8(tmp / L"a"), 1);
    auto [b, kb] = aoni::register_repository(store, creds, "B", u8(tmp / L"b"), 1);
    auto repo_a = aoni::open_repo_for_config(a, creds);
    auto repo_b = aoni::open_repo_for_config(b, creds);
    CHECK(repo_a->shares_chunks_with(*repo_b));

    const std::vector<std::string> src = {u8(tmp / L"src")};
    const auto in_a = repo_a->backup(src, {}, {}, "T", "T");
    (void)repo_b->backup(src, {}, {}, "T", "T");
    const auto before = aoni::AoniRepo::dir_size_bytes(tmp / L"b" / L"data");
    repo_b->copy_snapshot_from(*repo_a, in_a.snapshot_id);
    CHECK(repo_b->list_snapshots("T").size() == 2);
    CHECK(aoni::AoniRepo::dir_size_bytes(tmp / L"b" / L"data") < before + 1024 * 1024);

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("purging more snapshots than a command line can hold") {
    const auto tmp = make_temp_dir("purge_many");
    fs::create_directories(tmp / L"src");
    std::ofstream(tmp / L"src" / L"a.txt") << "a";
    const auto key = aoni::generate_recovery_key();
    aoni::AoniRepo::init(u8(tmp / L"repo"), key, 1);
    auto repo = aoni::AoniRepo::open(u8(tmp / L"repo"), key, 1);
    const std::vector<std::string> src = {u8(tmp / L"src")};
    // Three snapshots, each repeated to fill a batch: 600 ids need about 39,000 characters.
    std::vector<std::string> ids;
    for (int i = 0; i < 3; ++i) ids.insert(ids.end(), 200, repo->backup(src, {}, {}, "T", "T").snapshot_id);
    const auto kept = repo->backup(src, {}, {}, "T", "T");
    CHECK_NOTHROW((void)repo->delete_snapshots_and_prune(ids));
    const auto left = repo->list_snapshots("T");
    REQUIRE(left.size() == 1);
    CHECK(left[0].id == kept.snapshot_id);

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("verification and hooks can be cancelled, and leave no lock behind") {
    const auto tmp = make_temp_dir("cancel_check");
    fs::create_directories(tmp / L"src");
    write_random(tmp / L"src" / L"datos.bin", 64);
    const auto key = aoni::generate_recovery_key();
    aoni::AoniRepo::init(u8(tmp / L"repo"), key, 1);
    auto repo = aoni::AoniRepo::open(u8(tmp / L"repo"), key, 1);
    (void)repo->backup({u8(tmp / L"src")}, {}, {}, "T", "T");

    std::atomic<bool> cancel{false}, done{false};
    std::thread canceller([&]() {
        wait_until([&]() { return done.load() || !fs::is_empty(tmp / L"repo" / L"locks"); }, 20);
        cancel = true;
    });
    CHECK_THROWS_AS((void)repo->check_data_part(1, 1, &cancel), aoni::BackupCancelledError);
    done = true;
    canceller.join();
    CHECK(fs::is_empty(tmp / L"repo" / L"locks"));

    aoni::HookConfig hook;
    hook.command = "C:\\Windows\\System32\\ping.exe";
    hook.args = {"-n", "30", "127.0.0.1"};
    const auto out = aoni::run_hook(hook, {}, &cancel);
    CHECK(out.status == aoni::HookStatus::Cancelled);
    CHECK(out.duration_ms < 5000);

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("cancelling removes the lock even while the engine's process still looks alive") {
    const auto tmp = make_temp_dir("cancel_held");
    fs::create_directories(tmp / L"src");
    write_random(tmp / L"src" / L"datos.bin", 64);
    const auto key = aoni::generate_recovery_key();
    aoni::AoniRepo::init(u8(tmp / L"repo"), key, 1);
    auto repo = aoni::AoniRepo::open(u8(tmp / L"repo"), key, 1);
    (void)repo->backup({u8(tmp / L"src")}, {}, {}, "T", "T");

    // What a kill in the middle of writing a lock leaves behind.
    const auto half_written = tmp / L"repo" / L"locks" / (std::string(64, '0') + "-tmp-1");

    // An open handle keeps the killed process and its id around, as an antivirus may do. The engine
    // then takes its lock for a live one.
    HANDLE process = nullptr;
    std::atomic<bool> cancel{false}, done{false};
    std::thread canceller([&]() {
        wait_until([&]() {
            if (done.load()) return true;
            if (!has_written_lock(tmp / L"repo" / L"locks")) return false;
            process = open_child_process(L"restic.exe");
            return process != nullptr;
        }, 20);
        std::ofstream(half_written) << "a medias";
        cancel = true;
    });
    CHECK_THROWS_AS((void)repo->check_data_part(1, 1, &cancel), aoni::BackupCancelledError);
    done = true;
    canceller.join();
    CHECK(process != nullptr);
    CHECK(fs::is_empty(tmp / L"repo" / L"locks"));
    if (process) CloseHandle(process);

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("a file that is always locked does not stop verification nor retention") {
    const auto tmp = make_temp_dir("locked_rotation");
    const auto src = tmp / L"src";
    fs::create_directories(src);
    std::ofstream(src / L"ok.txt") << "contenido";
    std::ofstream(src / L"bloqueado.txt") << "en uso";

    auto store = aoni::Store::open_in_memory();
    disable_test_notifications(store);
    aoni::MemoryCredentialStore creds;
    auto [cfg, key] = aoni::register_repository(store, creds, "R", u8(tmp / L"repo"), 1);
    auto task = make_task("bloqueada", src, {cfg.id});
    task.retention.daily_min_days = 0;
    task.retention.monthly_distinct_keep = 0;
    store.upsert_task(task);

    const auto clean = aoni::run_task(store, creds, task.id);
    REQUIRE(clean.status == aoni::RunStatus::Success);

    std::ofstream(src / L"bloqueado.txt") << "cambiado"; // the engine only reads what changed
    HANDLE h = CreateFileW((src / L"bloqueado.txt").c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    store.set_setting("data_check:" + cfg.id, ""); // the weekly verification is due
    const auto p1 = aoni::run_task(store, creds, task.id);
    CHECK_FALSE(store.get_setting("data_check:" + cfg.id)->empty());
    const auto p2 = aoni::run_task(store, creds, task.id);
    CloseHandle(h);
    CHECK(p1.status == aoni::RunStatus::Partial);
    CHECK(p2.status == aoni::RunStatus::Partial);
    CHECK(p2.destination_results[0].pruned_snapshots == 1); // the previous partial one

    // The last complete version survives next to the newest one.
    const auto left = aoni::open_repo_for_config(cfg, creds)->list_snapshots(task.id);
    REQUIRE(left.size() == 2);
    CHECK(left[0].id == *p2.destination_results[0].snapshot_id);
    CHECK(left[1].id == *clean.destination_results[0].snapshot_id);

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("a copy that retention made unnecessary stops being pending") {
    const auto tmp = make_temp_dir("sync_gone");
    const auto src = tmp / L"src";
    fs::create_directories(src);
    std::ofstream(src / L"a.txt") << "contenido";
    auto store = aoni::Store::open_in_memory();
    disable_test_notifications(store);
    aoni::MemoryCredentialStore creds;
    auto [a, ka] = aoni::register_repository(store, creds, "A", u8(tmp / L"a"), 1);
    auto [b, kb] = aoni::register_repository(store, creds, "B", u8(tmp / L"b"), 1);
    auto task = make_task("rotada", src, {a.id, b.id});
    task.retention.daily_min_days = 0;
    task.retention.monthly_distinct_keep = 0;
    store.upsert_task(task);

    fs::rename(tmp / L"b", tmp / L"b-afuera");
    const auto r1 = aoni::run_task(store, creds, task.id);
    const auto r2 = aoni::run_task(store, creds, task.id); // retention removes r1 from A
    CHECK(r2.destination_results[0].pruned_snapshots == 1);
    REQUIRE(aoni::pending_syncs(store, task.id).size() == 2);
    const auto logs = store.list_logs(r1.id);
    CHECK(logs.back().message.find("'B' sigue sin estar disponible") != std::string::npos);

    fs::rename(tmp / L"b-afuera", tmp / L"b");
    CHECK(aoni::sync_pending_destinations(store, creds, task.id) == 1);
    CHECK(aoni::pending_syncs(store, task.id).empty());
    CHECK(store.list_logs(r2.id).back().message == "Copiado a 'B' desde 'A'");

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("one damaged task is reported and does not stop the others") {
    const auto tmp = make_temp_dir("broken_task");
    const auto db = tmp / L"aoni.db";
    aoni::Store store(db);
    disable_test_notifications(store);
    for (const char* id : {"buena", "rota", "rota-apagada"}) {
        auto t = make_task(id, tmp, {"r"});
        t.schedule.kind = aoni::ScheduleKind::Interval;
        store.upsert_task(t);
    }
    run_sql(db, "UPDATE tasks SET config_json='{no es json' WHERE id LIKE 'rota%';"
                "UPDATE tasks SET enabled=0 WHERE id='rota-apagada';");

    const auto now = aoni::now_unix_secs();
    auto pass = aoni::find_due_tasks(store, now);
    CHECK(pass.due == std::vector<std::string>{"buena"});
    REQUIRE(pass.problems.size() == 1);
    CHECK(pass.problems[0].task == "rota");
    const auto runs = store.list_runs("rota");
    REQUIRE(runs.size() == 1);
    CHECK(runs[0].status == aoni::RunStatus::Failed);
    CHECK(store.list_logs(runs[0].id).size() == 1);

    CHECK(aoni::find_due_tasks(store, now + 60).problems.empty()); // once a day
    CHECK(aoni::find_due_tasks(store, now + 25 * 3600).problems.size() == 1);

    // Writes that cannot be saved are no longer ignored.
    run_sql(db, "DROP TABLE app_settings;");
    CHECK_THROWS(store.set_setting("k", "v"));

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("stopping the service ends the running backup and leaves it to be retried") {
    const auto tmp = make_temp_dir("svc_stop");
    const auto db = tmp / L"svc.db";
    fs::create_directories(tmp / L"src");
    write_random(tmp / L"src" / L"datos.bin", 300);
    std::string repo_id;
    {
        aoni::Store store(db);
        disable_test_notifications(store);
        aoni::MachineDpapiCredentialStore creds(tmp / L"keys");
        auto [cfg, key] = aoni::register_repository(store, creds, "R", u8(tmp / L"repo"), 1);
        repo_id = cfg.id;
        auto task = make_task("larga", tmp / L"src", {cfg.id});
        task.schedule.kind = aoni::ScheduleKind::Interval;
        task.schedule.interval_minutes = 1440;
        store.upsert_task(task);
        store.upsert_task(make_task("en-cola", tmp / L"src", {cfg.id}));
        aoni::TaskRunRecord cut; // left by a power cut
        cut.id = "cortada";
        cut.task_id = cut.task_name = "otra";
        cut.started_at = aoni::now_utc_iso();
        cut.status = aoni::RunStatus::Running;
        store.create_run(cut);
    }

    const std::wstring pipe = L"\\\\.\\pipe\\AoniBackupTest_" + aoni::utf8_to_wide(aoni::generate_uuid_v4().substr(0, 8));
    auto engine = std::make_unique<aoni::ServiceEngine>(
        db, std::make_unique<aoni::MachineDpapiCredentialStore>(tmp / L"keys"), pipe, false);
    engine->start();
    CHECK(aoni::Store(db).list_runs("otra")[0].status == aoni::RunStatus::Failed);

    aoni::ServiceIpcClient client(pipe);
    std::string err;
    REQUIRE(wait_until([&]() { return client.trigger_run("larga", err, 500); }, 10));
    REQUIRE(wait_until([&]() { return !fs::is_empty(tmp / L"repo" / L"locks"); }, 20));
    REQUIRE(client.trigger_run("en-cola", err)); // queued behind it: must not start while stopping

    const auto t0 = std::chrono::steady_clock::now();
    engine->stop();
    engine.reset();
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(15));

    aoni::Store store(db);
    const auto runs = store.list_runs("larga");
    REQUIRE(runs.size() == 1);
    CHECK(runs[0].status == aoni::RunStatus::Failed);
    CHECK(runs[0].summary == std::string(aoni::INTERRUPTED_BY_STOP));
    CHECK(runs[0].finished_at.has_value());
    CHECK(fs::is_empty(tmp / L"repo" / L"locks"));
    for (const auto& r : store.list_runs()) CHECK(r.status != aoni::RunStatus::Running);
    CHECK(aoni::find_due_tasks(store, runs[0].started_unix + 60).due.empty());
    CHECK(aoni::find_due_tasks(store, runs[0].started_unix + 5 * 60).due == std::vector<std::string>{"larga"});

    std::error_code ec;
    fs::remove_all(tmp, ec);
}
