#include "test_helpers.hpp"

#include "core/netshare.hpp"
#include "core/destsync.hpp"
#include "core/crypto.hpp"
#include "core/models.hpp"
#include "core/preflight.hpp"
#include "core/repo.hpp"
#include "core/retention.hpp"
#include "core/runner.hpp"
#include "core/service.hpp"
#include "core/store.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

static size_t count_regular_files(const fs::path& dir) {
    size_t count = 0;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return 0;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code fec;
        if (it->is_regular_file(fec)) ++count;
    }
    return count;
}

TEST_CASE("service_security_acls_and_integrity") {
    const std::wstring dir_sddl = aoni::Store::service_data_dir_sddl();
    const std::wstring pipe_sddl = aoni::service_pipe_sddl();
    for (const auto& s : {dir_sddl, pipe_sddl}) {
        REQUIRE(s.find(L";;;SY)") != std::wstring::npos);
        REQUIRE(s.find(L";;;BA)") != std::wstring::npos);
        REQUIRE(s.find(L";;;AU)") == std::wstring::npos);
        REQUIRE(s.find(L";;;WD)") == std::wstring::npos);
        REQUIRE(s.find(L";;;BU)") == std::wstring::npos);
        REQUIRE(s.find(L";;;IU)") == std::wstring::npos);
    }

    auto tmp = make_temp_dir("integrity_lock");
    fs::path src = tmp / L"src";
    fs::path repo_dir = tmp / L"repo";
    fs::path restore_dir = tmp / L"restored";
    fs::create_directories(src);

    fs::path ok_file = src / L"ok.txt";
    fs::path locked_full = src / L"locked_full.txt";
    fs::path locked_range = src / L"locked_range.bin";
    {
        std::ofstream(ok_file, std::ios::binary) << "readable payload with timestamp";
        std::ofstream(locked_full, std::ios::binary) << "exclusive lock target";
        std::vector<char> big(3 * 1024 * 1024, 'R');
        std::ofstream(locked_range, std::ios::binary).write(big.data(), static_cast<std::streamsize>(big.size()));
    }

    FILETIME orig_ft{};
    {
        SYSTEMTIME st{};
        st.wYear = 2024; st.wMonth = 6; st.wDay = 15;
        st.wHour = 12; st.wMinute = 0; st.wSecond = 0;
        REQUIRE(SystemTimeToFileTime(&st, &orig_ft));
        HANDLE h = CreateFileW(ok_file.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        REQUIRE(h != INVALID_HANDLE_VALUE);
        REQUIRE(SetFileTime(h, nullptr, nullptr, &orig_ft));
        CloseHandle(h);
    }

    auto store = aoni::Store::open_in_memory();
    disable_test_notifications(store);
    aoni::MemoryCredentialStore creds;
    auto [rcfg, _] = aoni::register_repository(store, creds, "IntRepo", aoni::wide_to_utf8(repo_dir.wstring()), 3);

    aoni::TaskConfig task;
    task.id = "task-lock-reg";
    task.name = "LockRegression";
    task.sources = {aoni::wide_to_utf8(src.wstring())};
    task.repository_ids = {rcfg.id};
    task.created_at = aoni::now_utc_iso();
    task.updated_at = task.created_at;
    store.upsert_task(task);

    HANDLE h_full = CreateFileW(locked_full.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(h_full != INVALID_HANDLE_VALUE);

    HANDLE h_rng = CreateFileW(locked_range.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(h_rng != INVALID_HANDLE_VALUE);
    OVERLAPPED ov{};
    ov.Offset = 1 * 1024 * 1024;
    REQUIRE(LockFileEx(h_rng, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1 * 1024 * 1024, 0, &ov));

    auto run_partial = aoni::run_task(store, creds, "LockRegression");

    UnlockFileEx(h_rng, 0, 1 * 1024 * 1024, 0, &ov);
    CloseHandle(h_rng);
    CloseHandle(h_full);

    REQUIRE(run_partial.status == aoni::RunStatus::Partial);
    REQUIRE(run_partial.destination_results.size() == 1);
    REQUIRE(run_partial.destination_results[0].snapshot_id.has_value());

    auto repo = aoni::open_repo_for_config(rcfg, creds);
    auto snaps = repo->list_snapshots(task.id);
    REQUIRE(snaps.size() == 1);
    REQUIRE(std::find(snaps[0].tags.begin(), snaps[0].tags.end(), "partial") != snaps[0].tags.end());

    auto snap_full = repo->load_snapshot(snaps[0].id);
    std::string ok_snap_path;
    for (const auto& e : snap_full.entries) {
        if (e.path.ends_with("ok.txt")) ok_snap_path = e.path;
    }
    REQUIRE(!ok_snap_path.empty());

    auto rrep = repo->restore(snaps[0].id, ok_snap_path, restore_dir, aoni::RestoreOverwrite::Always);
    REQUIRE(rrep.files_restored >= 1);
    fs::path restored_ok = restore_dir / aoni::utf8_to_wide(ok_snap_path);
    REQUIRE(fs::is_regular_file(restored_ok));
    {
        std::ifstream is(restored_ok, std::ios::binary);
        std::string content((std::istreambuf_iterator<char>(is)), std::istreambuf_iterator<char>());
        REQUIRE(content == "readable payload with timestamp");
    }
    FILETIME rest_ft{};
    {
        HANDLE h = CreateFileW(restored_ok.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        REQUIRE(h != INVALID_HANDLE_VALUE);
        REQUIRE(GetFileTime(h, nullptr, nullptr, &rest_ft));
        CloseHandle(h);
    }
    ULARGE_INTEGER u_orig{}, u_rest{};
    u_orig.LowPart = orig_ft.dwLowDateTime; u_orig.HighPart = orig_ft.dwHighDateTime;
    u_rest.LowPart = rest_ft.dwLowDateTime; u_rest.HighPart = rest_ft.dwHighDateTime;
    uint64_t diff_100ns = (u_orig.QuadPart > u_rest.QuadPart) ? (u_orig.QuadPart - u_rest.QuadPart) : (u_rest.QuadPart - u_orig.QuadPart);
    REQUIRE(diff_100ns <= 20000000ULL);

    {
        std::ofstream os(restored_ok, std::ios::binary | std::ios::trunc);
        os << "local newer content";
    }
    (void)repo->restore(snaps[0].id, ok_snap_path, restore_dir, aoni::RestoreOverwrite::Never);
    {
        std::ifstream is(restored_ok, std::ios::binary);
        std::string content((std::istreambuf_iterator<char>(is)), std::istreambuf_iterator<char>());
        REQUIRE(content == "local newer content");
    }
    (void)repo->restore(snaps[0].id, ok_snap_path, restore_dir, aoni::RestoreOverwrite::IfChanged);
    {
        std::ifstream is(restored_ok, std::ios::binary);
        std::string content((std::istreambuf_iterator<char>(is)), std::istreambuf_iterator<char>());
        REQUIRE(content == "readable payload with timestamp");
    }

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("multi_destination_e2e") {
    auto tmp = make_temp_dir("e2e");
    fs::path src = tmp / L"src";
    fs::path repo_a_dir = tmp / L"repo-a";
    fs::path repo_b_dir = tmp / L"repo-b";
    fs::path restore_dir = tmp / L"restored";
    fs::create_directories(src);

    {
        std::ofstream(src / L"hello.txt", std::ios::binary) << "Hello AoniBackup C++20!";
        std::ofstream(src / L"skip.tmp", std::ios::binary) << "should be excluded";
    }

    auto store = aoni::Store::open_in_memory();
    disable_test_notifications(store);
    aoni::MemoryCredentialStore creds;

    auto [repo_a, key_a] = aoni::register_repository(store, creds, "DestA", aoni::wide_to_utf8(repo_a_dir.wstring()), 3, 1024);
    auto [repo_b, key_b] = aoni::register_repository(store, creds, "DestB", aoni::wide_to_utf8(repo_b_dir.wstring()), 3, 1024);
    REQUIRE(key_a.rfind("AONI-", 0) == 0);
    (void)key_b;

    aoni::TaskConfig task;
    task.id = "task-e2e";
    task.name = "DemoE2E";
    task.sources = {aoni::wide_to_utf8(src.wstring())};
    task.excludes = {"*.tmp"};
    task.repository_ids = {repo_a.id, repo_b.id};
    task.created_at = aoni::now_utc_iso();
    task.updated_at = task.created_at;
    store.upsert_task(task);

    auto run1 = aoni::run_task(store, creds, "DemoE2E");
    REQUIRE(run1.status == aoni::RunStatus::Success);
    REQUIRE(run1.destination_results.size() == 2);
    // The first run reads back part 1 of each destination and records it.
    for (const auto& dest : run1.destination_results) {
        const auto saved = store.get_setting("data_check:" + dest.repository_id);
        REQUIRE(saved.has_value());
        CHECK(saved->ends_with(" 1"));
    }
    task.retention.daily_min_days = 0;
    task.retention.monthly_distinct_keep = 0;
    task.verify_files = {"hello.txt"};
    store.upsert_task(task);

    auto opened_a = aoni::open_repo_for_config(repo_a, creds);
    std::string sid = *run1.destination_results[0].snapshot_id;
    auto full = opened_a->load_snapshot(sid);
    std::string hello_path;
    bool found_tmp = false;
    for (const auto& e : full.entries) {
        if (e.path.ends_with("hello.txt")) hello_path = e.path;
        if (e.path.ends_with("skip.tmp")) found_tmp = true;
    }
    REQUIRE(!hello_path.empty());
    REQUIRE(!found_tmp);

    auto [bytes, total, ms] = opened_a->read_file_bytes(sid, hello_path, 0, 1024);
    (void)ms;
    REQUIRE(total == 23);
    REQUIRE(std::string(bytes.begin(), bytes.end()) == "Hello AoniBackup C++20!");

    auto [eph, esize, ems] = opened_a->extract_file_ephemeral(sid, hello_path);
    (void)ems;
    REQUIRE(esize == 23);
    SetFileAttributesW(eph.c_str(), FILE_ATTRIBUTE_NORMAL);
    std::error_code ec;
    fs::remove(eph, ec);

    auto rrep = opened_a->restore(sid, hello_path, restore_dir);
    REQUIRE(rrep.files_restored >= 1);

    auto chk = opened_a->check(true);
    REQUIRE(chk.ok);
    REQUIRE(chk.chunks_checked >= 1);

    fs::remove_all(repo_b_dir, ec);
    auto run2 = aoni::run_task(store, creds, "DemoE2E");
    REQUIRE(run2.status == aoni::RunStatus::Partial);
    REQUIRE(run2.destination_results[0].status == aoni::RunStatus::Success);
    REQUIRE(run2.destination_results[1].status == aoni::RunStatus::Failed);
    REQUIRE(!fs::exists(repo_b_dir));
    // The destination that did work is verified and pruned on its own.
    CHECK(run2.destination_results[0].pruned_snapshots == 1);
    REQUIRE(aoni::pending_syncs(store, task.id).size() == 1);
    CHECK(aoni::pending_syncs(store, task.id)[0].dest_id == repo_b.id);
    auto after_failure = opened_a->list_snapshots(task.id);
    REQUIRE(after_failure.size() == 1);
    CHECK(after_failure[0].id == *run2.destination_results[0].snapshot_id);
    task.repository_ids = {repo_a.id};
    aoni::HookConfig hook;
    hook.command = "C:\\Windows\\System32\\cmd.exe";
    hook.args = {"/c", "exit", "2"};
    task.post_hooks = {hook};
    store.upsert_task(task);
    const auto run3 = aoni::run_task(store, creds, task.id);
    CHECK(run3.status == aoni::RunStatus::Partial);
    CHECK(run3.destination_results[0].pruned_snapshots == 0);
    CHECK(opened_a->list_snapshots(task.id).size() == 2);
    task.post_hooks.clear();
    task.verify_files = {"not-present.txt"};
    store.upsert_task(task);
    const auto run4 = aoni::run_task(store, creds, task.id);
    CHECK(run4.status == aoni::RunStatus::Partial);
    CHECK(run4.destination_results[0].pruned_snapshots == 0);

    fs::remove_all(tmp, ec);
}

TEST_CASE("repo_locks_compact_and_sample_check") {
    fs::path tmp = make_temp_dir("repo_health");
    fs::path src = tmp / "src";
    fs::path repo_dir = tmp / "repo";
    fs::create_directories(src);

    std::string key = aoni::generate_recovery_key();
    std::string repo_u8 = aoni::wide_to_utf8(repo_dir.wstring());
    aoni::AoniRepo::init(repo_u8, key, 1);
    auto repo = aoni::AoniRepo::open(repo_u8, key, 1);

    REQUIRE(repo->list_active_locks().empty());
    repo->unlock_stale_locks();

    auto bytes_a = aoni::random_bytes(120 * 1024);
    auto bytes_b = aoni::random_bytes(120 * 1024);
    {
        std::ofstream(src / "a.bin", std::ios::binary).write(reinterpret_cast<const char*>(bytes_a.data()), static_cast<std::streamsize>(bytes_a.size()));
        std::ofstream(src / "b.bin", std::ios::binary).write(reinterpret_cast<const char*>(bytes_b.data()), static_cast<std::streamsize>(bytes_b.size()));
    }

    auto b1 = repo->backup({aoni::wide_to_utf8(src.wstring())}, {}, {}, "T", "HealthTask");
    std::error_code ec;
    fs::remove(src / "a.bin", ec);
    auto b2 = repo->backup({aoni::wide_to_utf8(src.wstring())}, {}, {}, "T", "HealthTask");

    REQUIRE(repo->delete_snapshots_and_prune({b1.snapshot_id}) == 1);
    (void)repo->compact(0.05);

    auto snap2 = repo->load_snapshot(b2.snapshot_id);
    std::string b_path;
    for (const auto& e : snap2.entries) {
        if (e.path.ends_with("b.bin")) b_path = e.path;
    }
    REQUIRE(!b_path.empty());
    auto [got_b, total_b, ms_b] = repo->read_file_bytes(b2.snapshot_id, b_path, 0, bytes_b.size() + 10);
    (void)ms_b;
    REQUIRE(total_b == bytes_b.size());
    REQUIRE(got_b == bytes_b);

    REQUIRE(repo->check(true, 25).ok);
    REQUIRE(repo->check(true, 100).ok);

    repo->set_append_only(true);
    auto repo_ao = aoni::AoniRepo::open(repo_u8, key, 1);
    REQUIRE(repo_ao->is_append_only());
    CHECK_THROWS((void)repo_ao->delete_snapshots_and_prune({b2.snapshot_id}));
    CHECK_THROWS((void)repo_ao->compact(0.01));

    fs::path any_pack;
    for (const auto& e : fs::recursive_directory_iterator(repo_dir / L"data")) {
        if (e.is_regular_file()) {
            any_pack = e.path();
            break;
        }
    }
    REQUIRE(!any_pack.empty());
    {
        std::fstream fs_corrupt(any_pack, std::ios::binary | std::ios::in | std::ios::out);
        fs_corrupt.seekp(20, std::ios::beg);
        char c = 0;
        fs_corrupt.read(&c, 1);
        c ^= 0x5A;
        fs_corrupt.seekp(20, std::ios::beg);
        fs_corrupt.write(&c, 1);
    }
    REQUIRE(!repo_ao->check(true, 100).ok);

    fs::remove_all(tmp, ec);
}

TEST_CASE("diff_aoniignore_and_presets") {
    auto presets = aoni::default_windows_exclude_presets();
    REQUIRE(presets.size() >= 5);

    fs::path tmp = make_temp_dir("diff_ignore");
    fs::path src = tmp / "src";
    fs::path sub = src / "sub";
    fs::path repo_dir = tmp / "repo";
    fs::create_directories(sub);

    {
        std::ofstream(src / ".aoniignore", std::ios::binary) << "# Ignore logs\n*.log\n";
        std::ofstream(src / "keep.txt", std::ios::binary) << "v1-content";
        std::ofstream(src / "remove_me.txt", std::ios::binary) << "to-be-removed";
        std::ofstream(src / "skip.log", std::ios::binary) << "ignored-log";
        std::ofstream(sub / ".aoniignore", std::ios::binary) << "*.bak\n";
        std::ofstream(sub / "data.txt", std::ios::binary) << "sub-data";
        std::ofstream(sub / "old.bak", std::ios::binary) << "ignored-bak";
    }

    std::string key = aoni::generate_recovery_key();
    std::string repo_u8 = aoni::wide_to_utf8(repo_dir.wstring());
    aoni::AoniRepo::init(repo_u8, key, 1);
    auto repo = aoni::AoniRepo::open(repo_u8, key);

    auto b1 = repo->backup({aoni::wide_to_utf8(src.wstring())}, {}, {}, "T", "DiffTask");
    auto s1 = repo->load_snapshot(b1.snapshot_id);
    bool saw_keep = false, saw_log = false, saw_bak = false;
    for (const auto& e : s1.entries) {
        if (e.path.ends_with("keep.txt")) saw_keep = true;
        if (e.path.ends_with("skip.log")) saw_log = true;
        if (e.path.ends_with("old.bak")) saw_bak = true;
    }
    REQUIRE(saw_keep);
    REQUIRE(!saw_log);
    REQUIRE(!saw_bak);

    std::error_code ec;
    fs::remove(src / "remove_me.txt", ec);
    {
        std::ofstream(src / "keep.txt", std::ios::binary | std::ios::trunc) << "v2-modified-content!";
        std::ofstream(src / "added.txt", std::ios::binary) << "brand-new";
    }
    auto b2 = repo->backup({aoni::wide_to_utf8(src.wstring())}, {}, {}, "T", "DiffTask");

    auto diff = repo->diff_snapshots(b1.snapshot_id, b2.snapshot_id);
    REQUIRE(diff.added == 1);
    REQUIRE(diff.modified == 1);
    REQUIRE(diff.removed == 1);
    REQUIRE(diff.entries.size() == 3);

    fs::remove_all(tmp, ec);
}

TEST_CASE("restore brackets folder and file byte-for-byte and fail on missing subpath") {
    fs::path tmp = make_temp_dir("restore_brackets");
    fs::path src = tmp / L"src";
    fs::path br_dir = src / L"Fotos [2024]";
    fs::path repo_dir = tmp / L"repo";
    fs::create_directories(br_dir);

    const std::string expected = "contenido-exacto-con-corchetes-0123456789";
    {
        std::ofstream(br_dir / L"foto [1].txt", std::ios::binary) << expected;
    }

    std::string key = aoni::generate_recovery_key();
    std::string repo_u8 = aoni::wide_to_utf8(repo_dir.wstring());
    aoni::AoniRepo::init(repo_u8, key, 1);
    auto repo = aoni::AoniRepo::open(repo_u8, key);

    auto b = repo->backup({aoni::wide_to_utf8(src.wstring())}, {}, {}, "T1", "BracketTask");
    auto snap = repo->load_snapshot(b.snapshot_id);
    std::string dir_snap_path, file_snap_path;
    for (const auto& e : snap.entries) {
        if (e.is_dir && e.path.ends_with("Fotos [2024]")) dir_snap_path = e.path;
        if (!e.is_dir && e.path.ends_with("foto [1].txt")) file_snap_path = e.path;
    }
    REQUIRE(!dir_snap_path.empty());
    REQUIRE(!file_snap_path.empty());

    // Restore folder with brackets
    fs::path dst_dir = tmp / L"dst_dir";
    auto r1 = repo->restore(b.snapshot_id, dir_snap_path, dst_dir, aoni::RestoreOverwrite::Always);
    CHECK(r1.files_restored >= 1);
    fs::path restored_from_dir = dst_dir / aoni::utf8_to_wide(file_snap_path);
    CHECK(fs::is_regular_file(restored_from_dir));
    if (fs::is_regular_file(restored_from_dir)) {
        std::ifstream is(restored_from_dir, std::ios::binary);
        std::string got((std::istreambuf_iterator<char>(is)), std::istreambuf_iterator<char>());
        CHECK(got == expected);
    }

    // Restore single file with brackets
    fs::path dst_file = tmp / L"dst_file";
    auto r2 = repo->restore(b.snapshot_id, file_snap_path, dst_file, aoni::RestoreOverwrite::Always);
    CHECK(r2.files_restored >= 1);
    fs::path restored_single = dst_file / aoni::utf8_to_wide(file_snap_path);
    CHECK(fs::is_regular_file(restored_single));
    if (fs::is_regular_file(restored_single)) {
        std::ifstream is(restored_single, std::ios::binary);
        std::string got((std::istreambuf_iterator<char>(is)), std::istreambuf_iterator<char>());
        CHECK(got == expected);
    }

    // Unmatched subpath must throw an error instead of silently restoring 0 files
    CHECK_THROWS((void)repo->restore(b.snapshot_id, "no/existe/archivo.txt", tmp / L"dst_missing"));

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("cancelled backup unlocks stale lock before prune") {
    fs::path tmp = make_temp_dir("cancel_unlock");
    fs::path src_base = tmp / L"src_base";
    fs::path src_big = tmp / L"src_big";
    fs::path repo_dir = tmp / L"repo";
    fs::create_directories(src_base);
    fs::create_directories(src_big);

    {
        std::ofstream(src_base / L"base.txt", std::ios::binary) << "baseline";
        for (int i = 0; i < 4; ++i) {
            auto big_data = aoni::random_bytes(16 * 1024 * 1024);
            fs::path big_file = src_big / (L"big_" + std::to_wstring(i) + L".bin");
            std::ofstream(big_file, std::ios::binary)
                .write(reinterpret_cast<const char*>(big_data.data()), static_cast<std::streamsize>(big_data.size()));
        }
    }

    std::string key = aoni::generate_recovery_key();
    std::string repo_u8 = aoni::wide_to_utf8(repo_dir.wstring());
    aoni::AoniRepo::init(repo_u8, key, 1);
    auto repo = aoni::AoniRepo::open(repo_u8, key, 1);

    auto b1 = repo->backup({aoni::wide_to_utf8(src_base.wstring())}, {}, {}, "T2", "BaseTask");

    const size_t before_data = count_regular_files(repo_dir / L"data");
    std::atomic<bool> cancel{false};
    std::atomic<bool> stop_watcher{false};
    std::thread watcher([&]() {
        while (!stop_watcher.load() && !cancel.load()) {
            if (count_regular_files(repo_dir / L"locks") > 0 &&
                count_regular_files(repo_dir / L"data") > before_data) {
                cancel.store(true);
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });

    bool was_cancelled = false;
    try {
        (void)repo->backup(
            {aoni::wide_to_utf8(src_big.wstring())}, {}, {}, "T2", "BigTask",
            [&](const aoni::BackupProgress&) { cancel.store(true); },
            &cancel);
    } catch (const aoni::BackupCancelledError&) {
        was_cancelled = true;
    }
    stop_watcher.store(true);
    watcher.join();
    REQUIRE(was_cancelled);

    // Must succeed immediately without failing on the leftover lock from the cancelled backup
    size_t pruned = 0;
    CHECK_NOTHROW(pruned = repo->delete_snapshots_and_prune({b1.snapshot_id}));
    CHECK(pruned == 1);

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("partial backup updates snapshot_id and tree_id after tagging") {
    auto tmp = make_temp_dir("partial_sid");
    fs::path src = tmp / L"src";
    fs::path repo_dir = tmp / L"repo";
    fs::create_directories(src);

    fs::path ok_file = src / L"ok.txt";
    fs::path locked_range = src / L"locked_range.bin";
    {
        std::ofstream(ok_file, std::ios::binary) << "readable";
        std::vector<char> big(3 * 1024 * 1024, 'L');
        std::ofstream(locked_range, std::ios::binary).write(big.data(), static_cast<std::streamsize>(big.size()));
    }

    auto store = aoni::Store::open_in_memory();
    disable_test_notifications(store);
    aoni::MemoryCredentialStore creds;
    auto [rcfg, _] = aoni::register_repository(store, creds, "PartialRepo", aoni::wide_to_utf8(repo_dir.wstring()), 3);

    aoni::TaskConfig task;
    task.id = "task-partial-sid";
    task.name = "PartialSidTask";
    task.sources = {aoni::wide_to_utf8(src.wstring())};
    task.repository_ids = {rcfg.id};
    task.created_at = aoni::now_utc_iso();
    task.updated_at = task.created_at;
    store.upsert_task(task);

    HANDLE h_rng = CreateFileW(locked_range.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(h_rng != INVALID_HANDLE_VALUE);
    OVERLAPPED ov{};
    ov.Offset = 1 * 1024 * 1024;
    REQUIRE(LockFileEx(h_rng, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1 * 1024 * 1024, 0, &ov));

    auto run = aoni::run_task(store, creds, "PartialSidTask");

    UnlockFileEx(h_rng, 0, 1 * 1024 * 1024, 0, &ov);
    CloseHandle(h_rng);

    REQUIRE(run.status == aoni::RunStatus::Partial);
    REQUIRE(run.destination_results.size() == 1);
    REQUIRE(run.destination_results[0].snapshot_id.has_value());

    auto repo = aoni::open_repo_for_config(rcfg, creds);
    auto snaps = repo->list_snapshots(task.id);
    REQUIRE(snaps.size() == 1);

    const std::string stored_sid = *run.destination_results[0].snapshot_id;
    CHECK(stored_sid == snaps[0].id);
    CHECK(run.destination_results[0].tree_id.has_value());
    CHECK((run.destination_results[0].tree_id.has_value() && !run.destination_results[0].tree_id->empty()));
    CHECK_NOTHROW((void)repo->load_snapshot(stored_sid));

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("retention monthly distinct ignores mtime-only change") {
    fs::path tmp = make_temp_dir("ret_mtime");
    fs::path src = tmp / L"src";
    fs::path repo_dir = tmp / L"repo";
    fs::create_directories(src);
    fs::path doc = src / L"doc.txt";
    {
        std::ofstream(doc, std::ios::binary) << "identical content bytes";
    }

    std::string key = aoni::generate_recovery_key();
    std::string repo_u8 = aoni::wide_to_utf8(repo_dir.wstring());
    aoni::AoniRepo::init(repo_u8, key, 1);
    auto repo = aoni::AoniRepo::open(repo_u8, key, 1);

    // Snapshot 1: initial content
    auto b1 = repo->backup({aoni::wide_to_utf8(src.wstring())}, {}, {}, "T4", "RetTask");

    // Snapshot 2: change ONLY mtime (identical content bytes)
    {
        SYSTEMTIME st{};
        st.wYear = 2025; st.wMonth = 1; st.wDay = 10; st.wHour = 12;
        FILETIME ft{};
        REQUIRE(SystemTimeToFileTime(&st, &ft));
        HANDLE h = CreateFileW(doc.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        REQUIRE(h != INVALID_HANDLE_VALUE);
        REQUIRE(SetFileTime(h, nullptr, nullptr, &ft));
        CloseHandle(h);
    }
    auto b2 = repo->backup({aoni::wide_to_utf8(src.wstring())}, {}, {}, "T4", "RetTask");

    // Snapshot 3: actual content change
    {
        std::ofstream(doc, std::ios::binary | std::ios::trunc) << "NEW different content bytes!";
    }
    auto b3 = repo->backup({aoni::wide_to_utf8(src.wstring())}, {}, {}, "T4", "RetTask");

    // Confirm restic changes tree_id on mtime-only change
    CHECK(b1.tree_id != b2.tree_id);

    std::vector<aoni::RetentionCandidate> cands = {
        {b1.snapshot_id, b1.tree_id, 1768000000, "2026-01", false, false},
        {b2.snapshot_id, b2.tree_id, 1770700000, "2026-02", false, false},
        {b3.snapshot_id, b3.tree_id, 1773100000, "2026-03", false, false},
    };
    aoni::RetentionPolicy pol{0, 2, true};
    auto plan = aoni::plan_retention(
        cands, pol, 1790000000, true,
        [&repo](const aoni::RetentionCandidate& a, const aoni::RetentionCandidate& b) {
            return repo->snapshots_have_same_content(a.id, b.id);
        });
    REQUIRE(plan.monthly_distinct_ids.size() == 2);
    CHECK(plan.monthly_distinct_ids[0] == b1.snapshot_id);
    CHECK(plan.monthly_distinct_ids[1] == b3.snapshot_id);

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("backup succeeds when auto_prune fails without double counting") {
    fs::path tmp = make_temp_dir("prune_iso");
    fs::path p_src = tmp / L"src";
    fs::path p_repo = tmp / L"repo";
    fs::create_directories(p_src);
    {
        auto big = aoni::random_bytes(4 * 1024 * 1024);
        std::ofstream(p_src / L"keep.bin", std::ios::binary)
            .write(reinterpret_cast<const char*>(big.data()), static_cast<std::streamsize>(big.size()));
    }

    auto pstore = aoni::Store::open_in_memory();
    disable_test_notifications(pstore);
    aoni::MemoryCredentialStore pcreds;
    auto [prcfg, pkey] = aoni::register_repository(pstore, pcreds, "PruneRepo", aoni::wide_to_utf8(p_repo.wstring()), 3);
    (void)pkey;

    aoni::TaskConfig pt;
    pt.id = "task-prune-iso";
    pt.name = "PruneIso";
    pt.sources = {aoni::wide_to_utf8(p_src.wstring())};
    pt.repository_ids = {prcfg.id};
    pt.retention.auto_prune = true;
    pt.retention.daily_min_days = 0;
    pt.retention.monthly_distinct_keep = 0;
    pt.created_at = aoni::now_utc_iso();
    pt.updated_at = pt.created_at;
    pstore.upsert_task(pt);

    auto first_repo = aoni::open_repo_for_config(prcfg, pcreds);
    auto snap_old = first_repo->backup({aoni::wide_to_utf8(p_src.wstring())}, {}, {"task:" + pt.id}, pt.id, pt.name);
    (void)snap_old;

    // Add new incompressible data so run #2 writes pack files after loading parent snapshots.
    {
        for (int i = 0; i < 4; ++i) {
            auto extra = aoni::random_bytes(16 * 1024 * 1024);
            fs::path extra_file = p_src / (L"extra_" + std::to_wstring(i) + L".bin");
            std::ofstream(extra_file, std::ios::binary)
                .write(reinterpret_cast<const char*>(extra.data()), static_cast<std::streamsize>(extra.size()));
        }
    }

    // Write a corrupt snapshot file once pack writes begin (or on first progress tick) so
    // backup succeeds immediately and auto-prune fails fast (<1s) instead of waiting on
    // Windows share-lock backoff retries.
    const size_t before_data = count_regular_files(p_repo / L"data");
    std::atomic<bool> injected{false};
    std::atomic<bool> stop_watcher{false};
    auto trigger_corrupt_snap = [&]() {
        if (injected.exchange(true)) return;
        fs::path bad_snap = p_repo / L"snapshots" / L"1111111111111111111111111111111111111111111111111111111111111111";
        std::ofstream(bad_snap, std::ios::binary) << "BAD-BYTES";
    };

    std::thread watcher([&]() {
        while (!stop_watcher.load() && !injected.load()) {
            if (count_regular_files(p_repo / L"data") > before_data) {
                trigger_corrupt_snap();
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });

    auto run_prune_err = aoni::run_task(
        pstore, pcreds, "PruneIso",
        [&](const aoni::BackupProgress&) { trigger_corrupt_snap(); });
    stop_watcher.store(true);
    watcher.join();
    REQUIRE(injected.load());

    REQUIRE(run_prune_err.destination_results.size() == 1);
    INFO("injected=" << injected.load() << " err=" << run_prune_err.destination_results[0].error_message.value_or(""));
    CHECK(run_prune_err.destination_results[0].snapshot_id.has_value());
    CHECK(run_prune_err.destination_results[0].status == aoni::RunStatus::Partial);
    CHECK(run_prune_err.status == aoni::RunStatus::Partial);
    CHECK(run_prune_err.summary.has_value());
    if (run_prune_err.summary) {
        CHECK(*run_prune_err.summary == "1/1 destination(s) succeeded (partial)");
    }

    auto logs = pstore.list_logs(run_prune_err.id);
    bool saw_prune_warn = false;
    for (const auto& lg : logs) {
        if (lg.level == "WARN" && (lg.message.find("purga") != std::string::npos || lg.message.find("retención") != std::string::npos)) {
            saw_prune_warn = true;
            break;
        }
    }
    CHECK(saw_prune_warn);

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("partial backup captures failed file names from stderr JSON") {
    fs::path tmp = make_temp_dir("stderr_failed");
    fs::path src = tmp / L"src";
    fs::path repo_dir = tmp / L"repo";
    fs::create_directories(src);

    fs::path ok_file = src / L"ok.txt";
    fs::path locked_range = src / L"locked_range.bin";
    {
        std::ofstream(ok_file, std::ios::binary) << "readable";
        std::vector<char> big(3 * 1024 * 1024, 'E');
        std::ofstream(locked_range, std::ios::binary).write(big.data(), static_cast<std::streamsize>(big.size()));
    }

    std::string key = aoni::generate_recovery_key();
    std::string repo_u8 = aoni::wide_to_utf8(repo_dir.wstring());
    aoni::AoniRepo::init(repo_u8, key, 1);
    auto repo = aoni::AoniRepo::open(repo_u8, key, 1);

    HANDLE h_rng = CreateFileW(locked_range.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(h_rng != INVALID_HANDLE_VALUE);
    OVERLAPPED ov{};
    ov.Offset = 1 * 1024 * 1024;
    REQUIRE(LockFileEx(h_rng, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1 * 1024 * 1024, 0, &ov));

    auto brep = repo->backup({aoni::wide_to_utf8(src.wstring())}, {}, {}, "T6", "StderrTask");

    UnlockFileEx(h_rng, 0, 1 * 1024 * 1024, 0, &ov);
    CloseHandle(h_rng);

    CHECK(brep.files_failed >= 1);
    CHECK(!brep.failed_files.empty());
    bool found_name = false;
    for (const auto& f : brep.failed_files) {
        if (f.find("locked_range.bin") != std::string::npos) found_name = true;
    }
    CHECK(found_name);

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("fetch_engine.ps1 pins restic 0.20.0 and SHA-256 checksum") {
    fs::path script_path = fs::path(AONI_SOURCE_DIR) / "scripts" / "fetch_engine.ps1";
    REQUIRE(fs::is_regular_file(script_path));
    std::ifstream is(script_path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(is)), std::istreambuf_iterator<char>());
    CHECK(text.find("$Version = \"0.20.0\"") != std::string::npos);
    CHECK(text.find("bba9061c3dce081701ab353ec8cb73a78be73b71a538aad560f2d1067602b7fe") != std::string::npos);
}

TEST_CASE("engine process spawning restricts inherited handles and binds child to kill-on-close Job Object") {
    auto iso = aoni::AoniRepo::process_isolation_info();
    CHECK(iso.uses_handle_list);
    CHECK(iso.uses_kill_on_close_job);

    // 1. Verify ProcessJobGuard terminates child immediately when job handle closes
    {
        aoni::ProcessJobGuard job;
        REQUIRE(job.valid());
        std::wstring cmd = L"cmd.exe /C ping -n 20 127.0.0.1 >nul";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        REQUIRE(CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                               CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi));
        REQUIRE(job.assign(pi.hProcess));
        REQUIRE(ResumeThread(pi.hThread) != static_cast<DWORD>(-1));
        CloseHandle(pi.hThread);

        DWORD exit_before = 0;
        REQUIRE(GetExitCodeProcess(pi.hProcess, &exit_before));
        CHECK(exit_before == STILL_ACTIVE);

        job.close();
        CHECK(WaitForSingleObject(pi.hProcess, 3000) == WAIT_OBJECT_0);
        CloseHandle(pi.hProcess);
    }

    // 2. Real handle-leak check: hold an unrelated inheritable file handle open while restic spawns.
    //    After parent closes its handle mid-backup, exclusive open must succeed immediately (not ERROR_SHARING_VIOLATION).
    {
        fs::path tmp = make_temp_dir("handle_leak");
        fs::path src = tmp / L"src";
        fs::path repo_dir = tmp / L"repo";
        fs::path leak_file = tmp / L"leak.txt";
        fs::create_directories(src);
        {
            auto big = aoni::random_bytes(20 * 1024 * 1024);
            std::ofstream(src / L"big.bin", std::ios::binary)
                .write(reinterpret_cast<const char*>(big.data()), static_cast<std::streamsize>(big.size()));
            std::ofstream(leak_file, std::ios::binary) << "do-not-inherit";
        }

        std::string key = aoni::generate_recovery_key();
        std::string repo_u8 = aoni::wide_to_utf8(repo_dir.wstring());
        aoni::AoniRepo::init(repo_u8, key, 1);
        auto repo = aoni::AoniRepo::open(repo_u8, key, 1);

        SECURITY_ATTRIBUTES inh_sa{};
        inh_sa.nLength = sizeof(inh_sa);
        inh_sa.bInheritHandle = TRUE;
        HANDLE h_leak = CreateFileW(
            leak_file.c_str(), GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, &inh_sa, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        REQUIRE(h_leak != INVALID_HANDLE_VALUE);

        bool checked = false;
        DWORD open_err = 0;
        bool exclusive_ok = false;
        (void)repo->backup(
            {aoni::wide_to_utf8(src.wstring())}, {}, {}, "T10", "LeakTask",
            [&](const aoni::BackupProgress&) {
                if (!checked) {
                    checked = true;
                    CloseHandle(h_leak);
                    h_leak = INVALID_HANDLE_VALUE;
                    HANDLE h_ex = CreateFileW(
                        leak_file.c_str(), GENERIC_READ | GENERIC_WRITE,
                        0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (h_ex != INVALID_HANDLE_VALUE) {
                        exclusive_ok = true;
                        CloseHandle(h_ex);
                    } else {
                        open_err = GetLastError();
                    }
                }
            });
        if (h_leak != INVALID_HANDLE_VALUE) CloseHandle(h_leak);
        if (checked) {
            INFO("open_err=" << open_err);
            CHECK(exclusive_ok);
        }

        std::error_code ec;
        fs::remove_all(tmp, ec);
    }
}

TEST_CASE("round-trip byte-for-byte unicode, brackets, long path >260, empty, and large file") {
    fs::path tmp = make_temp_dir("rt_matrix");
    fs::path src = tmp / L"src";
    fs::path repo_dir = tmp / L"repo";
    fs::path restore_dir = tmp / L"restored";
    fs::create_directories(src);

    auto write_file_raw = [](const fs::path& p, const std::vector<uint8_t>& data) {
        fs::create_directories(p.parent_path());
        std::ofstream os(p, std::ios::binary | std::ios::trunc);
        REQUIRE(static_cast<bool>(os));
        if (!data.empty()) {
            os.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        }
        os.flush();
        REQUIRE(static_cast<bool>(os));
    };

    auto read_file_raw = [](const fs::path& p) -> std::vector<uint8_t> {
        std::ifstream is(p, std::ios::binary);
        REQUIRE(static_cast<bool>(is));
        return std::vector<uint8_t>((std::istreambuf_iterator<char>(is)), std::istreambuf_iterator<char>());
    };

    // 1. Accented/Unicode filename
    fs::path f_unicode = src / L"Canción_ñandú_árbol.txt";
    std::string u_str = "Texto con tildes: áéíóú ñ Ñ ü ¡!";
    std::vector<uint8_t> d_unicode(u_str.begin(), u_str.end());
    write_file_raw(f_unicode, d_unicode);

    // 2. Brackets path
    fs::path f_brackets = src / L"Fotos [2024]" / L"verano [01].dat";
    std::vector<uint8_t> d_brackets = {'B', 'R', 'K', 0, 1, 2, 3, 255};
    write_file_raw(f_brackets, d_brackets);

    // 3. Empty file (0 bytes)
    fs::path f_empty = src / L"vacio.bin";
    std::vector<uint8_t> d_empty;
    write_file_raw(f_empty, d_empty);

    // 4. Large file (12 MiB deterministic pattern)
    fs::path f_large = src / L"grande_12m.bin";
    std::vector<uint8_t> d_large(12 * 1024 * 1024);
    for (size_t i = 0; i < d_large.size(); ++i) {
        d_large[i] = static_cast<uint8_t>((i * 31u + 17u) ^ (i >> 8));
    }
    write_file_raw(f_large, d_large);

    // 5. Long path > 260 characters using Windows extended-length prefix (\\?\)
    std::wstring long_rel;
    for (int i = 0; i < 6; ++i) {
        long_rel += L"carpeta_larga_de_prueba_segmento_" + std::to_wstring(i) + L"\\";
    }
    long_rel += L"archivo_profundo_largo_final.txt";
    fs::path f_long_ext(L"\\\\?\\" + (src / long_rel).wstring());
    REQUIRE(f_long_ext.wstring().size() > 265);
    std::string l_str = "Contenido en ruta mayor a 260 caracteres";
    std::vector<uint8_t> d_long(l_str.begin(), l_str.end());
    write_file_raw(f_long_ext, d_long);

    std::string key = aoni::generate_recovery_key();
    std::string repo_u8 = aoni::wide_to_utf8(repo_dir.wstring());
    aoni::AoniRepo::init(repo_u8, key, 1);
    auto repo = aoni::AoniRepo::open(repo_u8, key, 1);

    auto b = repo->backup({aoni::wide_to_utf8(src.wstring())}, {}, {}, "T-RT", "RoundTrip");
    auto snap = repo->load_snapshot(b.snapshot_id);

    auto find_entry_path = [&](const std::string& suffix) -> std::string {
        for (const auto& e : snap.entries) {
            if (!e.is_dir && e.path.ends_with(suffix)) return e.path;
        }
        return {};
    };

    std::string p_uni = find_entry_path(aoni::wide_to_utf8(L"Canción_ñandú_árbol.txt"));
    std::string p_brk = find_entry_path("verano [01].dat");
    std::string p_emp = find_entry_path("vacio.bin");
    std::string p_lrg = find_entry_path("grande_12m.bin");
    std::string p_lng = find_entry_path("archivo_profundo_largo_final.txt");
    REQUIRE(!p_uni.empty());
    REQUIRE(!p_brk.empty());
    REQUIRE(!p_emp.empty());
    REQUIRE(!p_lrg.empty());
    REQUIRE(!p_lng.empty());

    auto rep = repo->restore(b.snapshot_id, "", restore_dir, aoni::RestoreOverwrite::Always);
    REQUIRE(rep.files_restored >= 5);

    auto ext_path = [](const fs::path& p) {
        std::wstring w = p.wstring();
        std::replace(w.begin(), w.end(), L'/', L'\\');
        return fs::path(L"\\\\?\\" + w);
    };
    CHECK(read_file_raw(ext_path(restore_dir / aoni::utf8_to_wide(p_uni))) == d_unicode);
    CHECK(read_file_raw(ext_path(restore_dir / aoni::utf8_to_wide(p_brk))) == d_brackets);
    CHECK(read_file_raw(ext_path(restore_dir / aoni::utf8_to_wide(p_emp))) == d_empty);
    CHECK(read_file_raw(ext_path(restore_dir / aoni::utf8_to_wide(p_lrg))) == d_large);
    CHECK(read_file_raw(ext_path(restore_dir / aoni::utf8_to_wide(p_lng))) == d_long);

    std::error_code ec;
    fs::remove_all(ext_path(tmp), ec);
}

TEST_CASE("error matrix: full disk, wrong password, missing engine, missing destination") {
    fs::path tmp = make_temp_dir("err_matrix");
    fs::path src = tmp / L"src";
    fs::path repo_dir = tmp / L"repo";
    fs::create_directories(src);
    {
        std::ofstream(src / L"f.txt", std::ios::binary) << "data";
    }

    // 1. Simulated full disk (min_free_bytes > available space)
    CHECK_THROWS((void)aoni::check_destination(
        aoni::wide_to_utf8(repo_dir.wstring()),
        UINT64_MAX / 2,
        false));

    // 2. Wrong password
    std::string key = aoni::generate_recovery_key();
    std::string repo_u8 = aoni::wide_to_utf8(repo_dir.wstring());
    aoni::AoniRepo::init(repo_u8, key, 1);
    CHECK_THROWS((void)aoni::AoniRepo::open(repo_u8, "AONI-WRONG-KEY-00000"));

    // 3. Missing restic.exe via explicit AONI_ENGINE_PATH override
    {
        struct EnvGuard {
            std::wstring prev;
            bool had = false;
            EnvGuard() {
                DWORD n = GetEnvironmentVariableW(L"AONI_ENGINE_PATH", nullptr, 0);
                if (n > 0) {
                    prev.resize(n);
                    DWORD got = GetEnvironmentVariableW(L"AONI_ENGINE_PATH", prev.data(), n);
                    prev.resize(got);
                    had = true;
                }
            }
            ~EnvGuard() {
                SetEnvironmentVariableW(L"AONI_ENGINE_PATH", had ? prev.c_str() : nullptr);
            }
        } guard;

        fs::path bogus = tmp / L"does_not_exist_restic.exe";
        REQUIRE(SetEnvironmentVariableW(L"AONI_ENGINE_PATH", bogus.c_str()));
        CHECK_THROWS((void)aoni::AoniRepo::engine_exe_path());
    }

    // 4. Missing/removed destination fails cleanly without recreating repo
    fs::path gone_dir = tmp / L"disappeared_dest";
    CHECK_THROWS((void)aoni::check_destination(aoni::wide_to_utf8(gone_dir.wstring()), std::nullopt, true));
    CHECK(!fs::exists(gone_dir));

    // 5. Destination becomes unavailable mid-backup (local NTFS blocks deleting an open
    //    pack file in data/, so replace snapshots/ with a regular file once pack writes
    //    begin or on the first progress tick, failing the commit phase deterministically).
    {
        fs::path big_src = tmp / L"big_src";
        fs::create_directories(big_src);
        for (int i = 0; i < 4; ++i) {
            auto buf = aoni::random_bytes(16 * 1024 * 1024);
            fs::path big_file = big_src / (L"payload_" + std::to_wstring(i) + L".bin");
            std::ofstream os(big_file, std::ios::binary | std::ios::trunc);
            REQUIRE(static_cast<bool>(os));
            os.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        }

        fs::path mid_repo = tmp / L"mid_repo";
        std::string mid_u8 = aoni::wide_to_utf8(mid_repo.wstring());
        aoni::AoniRepo::init(mid_u8, key, 1);
        auto repo = aoni::AoniRepo::open(mid_u8, key, 1);

        std::atomic<bool> removed_mid{false};
        std::atomic<bool> stop_watcher{false};
        std::mutex rm_mu;
        std::error_code rm_ec;

        auto trigger_unavailable = [&]() {
            if (removed_mid.exchange(true)) return;
            std::lock_guard<std::mutex> lk(rm_mu);
            fs::remove_all(mid_repo / L"snapshots", rm_ec);
            if (!rm_ec) {
                std::ofstream(mid_repo / L"snapshots", std::ios::binary) << "unavailable";
            }
        };

        std::thread watcher([&]() {
            while (!stop_watcher.load() && !removed_mid.load()) {
                std::error_code it_ec;
                fs::path data_dir = mid_repo / L"data";
                if (fs::is_directory(data_dir, it_ec)) {
                    for (fs::recursive_directory_iterator it(data_dir, it_ec), end;
                         !it_ec && it != end;
                         it.increment(it_ec)) {
                        std::error_code f_ec;
                        if (it->is_regular_file(f_ec)) {
                            trigger_unavailable();
                            return;
                        }
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        });

        bool threw = false;
        std::string err_msg;
        try {
            (void)repo->backup(
                {aoni::wide_to_utf8(big_src.wstring())}, {}, {}, "T-MID", "MidDisappear",
                [&](const aoni::BackupProgress&) { trigger_unavailable(); });
        } catch (const std::exception& ex) {
            threw = true;
            err_msg = ex.what();
        }
        stop_watcher.store(true);
        watcher.join();

        std::error_code ec_copy;
        {
            std::lock_guard<std::mutex> lk(rm_mu);
            ec_copy = rm_ec;
        }
        INFO("removed_mid=" << removed_mid.load() << " rm_ec=" << ec_copy.message() << " err_msg=" << err_msg);
        REQUIRE(removed_mid.load());
        REQUIRE(!ec_copy);
        CHECK(threw);
    }

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("aoniignore works inside source paths with brackets and dollar env vars") {
    CHECK(aoni::escape_restic_glob_literal("C:\\a[1]\\b*c?d\\$USER") == "C:\\a[[]1]\\b[*]c[?]d\\$USER");
    CHECK(aoni::escape_restic_exclude_file_dollars("~$*.docx") == "~$$*.docx");
    CHECK(aoni::escape_restic_exclude_file_literal("C:\\a[1]\\b*c?d\\$USER") == "C:\\a[[]1]\\b[*]c[?]d\\$$USER");

    fs::path tmp = make_temp_dir("aoniignore_esc");
    fs::path src = tmp / L"Fotos [2024] $USERNAME";
    fs::path sub = src / L"sub";
    fs::path repo_dir = tmp / L"repo";
    fs::path restore_dir = tmp / L"restored";
    fs::create_directories(sub);

    {
        std::ofstream ig(src / L".aoniignore", std::ios::binary | std::ios::trunc);
        ig << "*.tmp\n";
        ig << "secreto.txt\n";
        ig << "~$*.docx\n";
    }
    auto write_txt = [](const fs::path& p, const std::string& content) {
        std::ofstream os(p, std::ios::binary | std::ios::trunc);
        REQUIRE(static_cast<bool>(os));
        os << content;
    };
    write_txt(src / L"keep.txt", "keep-root");
    write_txt(src / L"skip.tmp", "skip-tmp");
    write_txt(src / L"secreto.txt", "skip-exact");
    write_txt(src / L"~$temp.docx", "skip-word-lock");
    write_txt(sub / L"deep.tmp", "skip-deep-tmp");
    write_txt(sub / L"ok.txt", "keep-sub");

    std::string key = aoni::generate_recovery_key();
    std::string repo_u8 = aoni::wide_to_utf8(repo_dir.wstring());
    aoni::AoniRepo::init(repo_u8, key, 1);
    auto repo = aoni::AoniRepo::open(repo_u8, key, 1);

    auto b = repo->backup({aoni::wide_to_utf8(src.wstring())}, {}, {}, "T-IGN", "IgnoreEsc");
    auto snap = repo->load_snapshot(b.snapshot_id);

    auto has_file = [&](const std::string& name) {
        for (const auto& e : snap.entries) {
            if (!e.is_dir && e.path.ends_with("/" + name)) return true;
        }
        return false;
    };

    CHECK(has_file("keep.txt"));
    CHECK(has_file("ok.txt"));
    CHECK(!has_file("skip.tmp"));
    CHECK(!has_file("secreto.txt"));
    CHECK(!has_file("~$temp.docx"));
    CHECK(!has_file("deep.tmp"));

    std::string dir_snap_path;
    for (const auto& e : snap.entries) {
        if (e.is_dir && e.path.ends_with("/Fotos [2024] $USERNAME")) {
            dir_snap_path = e.path;
            break;
        }
    }
    REQUIRE(!dir_snap_path.empty());
    auto rep = repo->restore(b.snapshot_id, dir_snap_path, restore_dir, aoni::RestoreOverwrite::Always);
    CHECK(rep.files_restored >= 2);

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("list_directory returns direct children lazily including brackets paths") {
    fs::path tmp = make_temp_dir("list_dir_lazy");
    fs::path src = tmp / L"src";
    fs::path brk = src / L"Fotos [2024]";
    fs::path sub = brk / L"sub";
    fs::path repo_dir = tmp / L"repo";
    fs::create_directories(sub);

    auto write_txt = [](const fs::path& p, const std::string& content) {
        std::ofstream os(p, std::ios::binary | std::ios::trunc);
        REQUIRE(static_cast<bool>(os));
        os << content;
    };
    write_txt(src / L"root.txt", "root");
    write_txt(brk / L"foto.txt", "foto");
    write_txt(sub / L"deep.txt", "deep");

    std::string key = aoni::generate_recovery_key();
    std::string repo_u8 = aoni::wide_to_utf8(repo_dir.wstring());
    aoni::AoniRepo::init(repo_u8, key, 1);
    auto repo = aoni::AoniRepo::open(repo_u8, key, 1);
    auto b = repo->backup({aoni::wide_to_utf8(src.wstring())}, {}, {}, "T-LAZY", "LazyDir");

    // 1. Root level returns ONLY top-level segments (no '/')
    auto roots = repo->list_directory(b.snapshot_id, "");
    REQUIRE(!roots.empty());
    for (const auto& e : roots) {
        CHECK(e.path.find('/') == std::string::npos);
        CHECK(e.is_dir);
    }

    // 2. Drill down via list_directory until we reach "Fotos [2024]"
    std::string cur_dir = roots[0].path;
    bool found_brk = false;
    for (int depth = 0; depth < 12 && !found_brk; ++depth) {
        auto children = repo->list_directory(b.snapshot_id, cur_dir);
        std::string next_dir;
        for (const auto& c : children) {
            if (c.is_dir && c.path.ends_with("/Fotos [2024]")) {
                cur_dir = c.path;
                found_brk = true;
                break;
            }
            if (c.is_dir && next_dir.empty()) {
                next_dir = c.path;
            }
        }
        if (!found_brk) {
            REQUIRE(!next_dir.empty());
            cur_dir = next_dir;
        }
    }
    REQUIRE(found_brk);

    // 3. Inside "Fotos [2024]": ONLY direct children — "sub" (dir first), then "foto.txt" (file)
    auto brk_children = repo->list_directory(b.snapshot_id, cur_dir);
    REQUIRE(brk_children.size() == 2);
    CHECK(brk_children[0].is_dir);
    CHECK(brk_children[0].path.ends_with("/Fotos [2024]/sub"));
    CHECK(!brk_children[1].is_dir);
    CHECK(brk_children[1].path.ends_with("/Fotos [2024]/foto.txt"));

    // 4. Single-process load_snapshot still populates summary + all entries
    auto full = repo->load_snapshot(b.snapshot_id);
    CHECK(full.summary.id == b.snapshot_id);
    CHECK(!full.summary.tree_id.empty());
    CHECK(full.summary.task_name == "LazyDir");
    CHECK(full.entries.size() >= 6);

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("a destination that was unavailable gets the missed run copied and confirmed") {
    fs::path tmp = make_temp_dir("destsync");
    fs::path src = tmp / "src";
    fs::create_directories(src);
    std::ofstream(src / "a.txt") << "contenido";

    aoni::Store store(tmp / "db.sqlite");
    disable_test_notifications(store);
    aoni::MemoryCredentialStore creds;
    auto [a, ka] = aoni::register_repository(store, creds, "A", aoni::wide_to_utf8((tmp / "a").wstring()), 1);
    auto [b, kb] = aoni::register_repository(store, creds, "B", aoni::wide_to_utf8((tmp / "b").wstring()), 1);

    aoni::TaskConfig task;
    task.id = "sync-task";
    task.name = "Sync";
    task.sources = {aoni::wide_to_utf8(src.wstring())};
    task.repository_ids = {a.id, b.id};
    task.created_at = task.updated_at = aoni::now_utc_iso();
    store.upsert_task(task);

    fs::rename(tmp / "b", tmp / "b-offline");
    const auto run = aoni::run_task(store, creds, task.id);
    CHECK(run.status == aoni::RunStatus::Partial);
    REQUIRE(aoni::pending_syncs(store, task.id).size() == 1);

    // Still offline: nothing is copied and it stays pending.
    CHECK(aoni::sync_pending_destinations(store, creds, task.id) == 0);
    CHECK(aoni::pending_syncs(store, task.id).size() == 1);

    fs::rename(tmp / "b-offline", tmp / "b");
    CHECK(aoni::sync_pending_destinations(store, creds, task.id) == 1);
    CHECK(aoni::pending_syncs(store, task.id).empty());

    auto in_a = aoni::open_repo_for_config(a, creds)->list_snapshots(task.id);
    auto in_b = aoni::open_repo_for_config(b, creds)->list_snapshots(task.id);
    REQUIRE(in_a.size() == 1);
    REQUIRE(in_b.size() == 1);
    CHECK(in_a[0].tree_id == in_b[0].tree_id);
    for (const auto* list : {&in_a, &in_b}) {
        const auto& tags = (*list)[0].tags;
        CHECK(std::find(tags.begin(), tags.end(), "pending") == tags.end());
        CHECK(std::find(tags.begin(), tags.end(), "run:" + run.id) != tags.end());
    }
    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("network share credentials: only UNC paths, account saved with the destination") {
    CHECK(aoni::share_root("\\\\fileserver\\backups\\AoniBackup") == std::optional<std::string>("\\\\fileserver\\backups"));
    CHECK(aoni::share_root("//nas/share") == std::optional<std::string>("\\\\nas\\share"));
    CHECK_FALSE(aoni::share_root("D:\\Backups"));
    CHECK_FALSE(aoni::share_root("\\\\fileserver"));
    CHECK_FALSE(aoni::share_root("\\\\fileserver\\"));
    CHECK_FALSE(aoni::share_root("\\\\?\\C:\\x"));

    fs::path tmp = make_temp_dir("netcfg");
    {
        aoni::Store store(tmp / "db.sqlite");
        aoni::RepositoryConfig cfg;
        cfg.id = "r1";
        cfg.name = "N";
        cfg.path = "\\\\server\\share";
        cfg.created_at = aoni::now_utc_iso();
        cfg.net_user = "DOMINIO\\usuario";
        store.upsert_repository(cfg);
        CHECK(store.get_repository("r1")->net_user == cfg.net_user);
        CHECK(store.list_repositories()[0].net_user == cfg.net_user);
    }
    std::error_code ec;
    fs::remove_all(tmp, ec);
}

// Copies the lock files that appear while `op` runs. Once `op` ends its process is gone, so
// putting them back reproduces what a power cut or a killed service leaves behind.
template <typename Op>
static std::vector<fs::path> capture_locks(const fs::path& repo_dir, const fs::path& keep_dir, Op op) {
    fs::create_directories(keep_dir);
    std::atomic<bool> stop{false};
    std::thread watcher([&]() {
        while (!stop.load()) {
            std::error_code ec;
            for (fs::directory_iterator it(repo_dir / L"locks", ec), end; !ec && it != end; it.increment(ec)) {
                const auto name = it->path().filename();
                std::error_code cec;
                if (name.wstring().size() == 64) fs::copy_file(it->path(), keep_dir / name, fs::copy_options::skip_existing, cec);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });
    op();
    stop.store(true);
    watcher.join();
    std::vector<fs::path> out;
    for (const auto& e : fs::directory_iterator(keep_dir)) {
        if (e.file_size() > 0) out.push_back(e.path());
    }
    return out;
}

TEST_CASE("a lock left by a killed process does not stop later runs") {
    fs::path tmp = make_temp_dir("stale_lock");
    fs::path src = tmp / L"src";
    fs::path repo_dir = tmp / L"repo";
    fs::create_directories(src);
    std::ofstream(src / L"a.txt", std::ios::binary) << "contenido";

    auto store = aoni::Store::open_in_memory();
    disable_test_notifications(store);
    aoni::MemoryCredentialStore creds;
    auto [cfg, key] = aoni::register_repository(store, creds, "Locks", aoni::wide_to_utf8(repo_dir.wstring()), 1);
    aoni::TaskConfig task;
    task.id = "task-locks";
    task.name = "Locks";
    task.sources = {aoni::wide_to_utf8(src.wstring())};
    task.repository_ids = {cfg.id};
    task.created_at = task.updated_at = aoni::now_utc_iso();
    store.upsert_task(task);
    REQUIRE(aoni::run_task(store, creds, task.id).status == aoni::RunStatus::Success);

    auto repo = aoni::open_repo_for_config(cfg, creds);
    const auto shared = capture_locks(repo_dir, tmp / L"shared", [&]() {
        (void)repo->backup(task.sources, {}, {}, "other", "Other");
    });
    const auto exclusive = capture_locks(repo_dir, tmp / L"exclusive", [&]() { REQUIRE(repo->check(true).ok); });
    REQUIRE(!shared.empty());
    REQUIRE(!exclusive.empty());

    auto leave_lock = [&](const fs::path& lock) {
        fs::copy_file(lock, repo_dir / L"locks" / lock.filename(), fs::copy_options::overwrite_existing);
    };

    for (const auto* locks : {&shared, &exclusive}) {
        leave_lock(locks->front());
        CAPTURE(locks == &exclusive);
        CHECK(repo->check(false).ok);

        leave_lock(locks->front());
        store.set_setting("data_check:" + cfg.id, ""); // the weekly verification is due
        const auto run = aoni::run_task(store, creds, task.id);
        INFO("error: " << (run.destination_results.empty() ? "" : run.destination_results[0].error_message.value_or("")));
        CHECK(run.status == aoni::RunStatus::Success);
        std::error_code ec;
        for (const auto& l : *locks) fs::remove(repo_dir / L"locks" / l.filename(), ec);
    }

    std::error_code ec;
    fs::remove_all(tmp, ec);
}

TEST_CASE("backup loads network credentials before probing the destination") {
    auto store = aoni::Store::open_in_memory();
    disable_test_notifications(store);
    aoni::MemoryCredentialStore creds;
    aoni::RepositoryConfig cfg;
    cfg.id = "remote";
    cfg.name = "Remote";
    cfg.path = R"(\\missing.invalid\backups)";
    cfg.net_user = "user";
    cfg.created_at = aoni::now_utc_iso();
    store.upsert_repository(cfg);
    const auto source = make_temp_dir("net_preflight");
    aoni::TaskConfig task;
    task.id = "network-test";
    task.name = "Network";
    task.sources = {aoni::wide_to_utf8(source.wstring())};
    task.repository_ids = {cfg.id};
    task.created_at = task.updated_at = cfg.created_at;
    store.upsert_task(task);
    const auto run = aoni::run_task(store, creds, task.id);
    REQUIRE(run.status == aoni::RunStatus::Failed);
    REQUIRE(run.destination_results.size() == 1);
    CHECK(run.destination_results[0].error_message.value_or("").find(aoni::net_password_id(cfg.id)) != std::string::npos);
    fs::remove(source);
}
