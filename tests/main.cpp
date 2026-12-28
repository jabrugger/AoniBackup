#include "core/crypto.hpp"
#include "core/hooks.hpp"
#include "core/importers.hpp"
#include "core/models.hpp"
#include "core/notify.hpp"
#include "core/preflight.hpp"
#include "core/repo.hpp"
#include "core/retention.hpp"
#include "core/runner.hpp"
#include "core/scheduler.hpp"
#include "core/service.hpp"
#include "core/store.hpp"
#include "core/vss.hpp"
#include "core/webdav.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;

#define REQUIRE(cond) do { if (!(cond)) { throw std::runtime_error(std::string("ASSERT FAILED: ") + #cond + " at line " + std::to_string(__LINE__)); } } while(0)

static fs::path make_temp_dir(const std::string& tag) {
    fs::path p = fs::temp_directory_path() / aoni::utf8_to_wide("aoni_test_" + tag + "_" + aoni::generate_uuid_v4().substr(0, 8));
    fs::create_directories(p);
    return p;
}

static void test_crypto_and_recovery_key() {
    auto k1 = aoni::generate_recovery_key();
    auto k2 = aoni::generate_recovery_key();
    REQUIRE(k1 != k2);
    REQUIRE(k1.rfind("AONI-", 0) == 0);
    std::string body = k1.substr(5);
    REQUIRE(body.find('0') == std::string::npos);
    REQUIRE(body.find('1') == std::string::npos);
    REQUIRE(body.find('O') == std::string::npos);
    REQUIRE(body.find('I') == std::string::npos);

    auto salt = aoni::random_bytes(32);
    auto key = aoni::pbkdf2_sha256(k1, salt, 10000);
    std::string msg = "Hello AES-256-GCM via Windows CNG!";
    auto enc = aoni::aes_gcm_encrypt(key, reinterpret_cast<const uint8_t*>(msg.data()), msg.size(), "aad-1");
    auto dec = aoni::aes_gcm_decrypt(key, enc.data(), enc.size(), "aad-1");
    REQUIRE(std::string(dec.begin(), dec.end()) == msg);

    // Tampering must fail authentication
    enc.back() ^= 0xFF;
    bool threw = false;
    try {
        (void)aoni::aes_gcm_decrypt(key, enc.data(), enc.size(), "aad-1");
    } catch (...) {
        threw = true;
    }
    REQUIRE(threw);
    std::cout << "  [OK] crypto_and_recovery_key\n";
}

static void test_service_security_acls_and_integrity() {
    // 1. Service Mode ACLs must strictly grant access to SY and BA only (no AU/WD/BU/IU).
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

    // 2. Regression test: exclusive-locked file + byte-range locked file (LockFileEx)
    //    must yield RunStatus::Partial AND stamp the snapshot with tag "partial".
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

    // Set a historical mtime on ok.txt (2024-06-15 12:00:00 UTC) to verify restore preserves timestamps.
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

    // Hold exclusive share-mode lock AND middle 1 MiB byte-range lock during backup.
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

    // 3. Verify restore preserves content and historical modification timestamp (mtime).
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
    REQUIRE(diff_100ns <= 20000000ULL); // within 2 seconds

    // 4. Verify restore overwrite modes: Never preserves existing file, IfChanged restores changed file.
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
    std::cout << "  [OK] service_security_acls_and_integrity\n";
}

static void test_store_crud_and_export() {
    auto store = aoni::Store::open_in_memory();
    aoni::RepositoryConfig r;
    r.id = "r1";
    r.name = "LocalE";
    r.path = R"(E:\AoniBackup)";
    r.zstd_level = 3;
    r.min_free_bytes = 1024 * 1024;
    r.created_at = aoni::now_utc_iso();
    store.upsert_repository(r);
    auto got = store.get_repository("LocalE");
    REQUIRE(got.has_value() && got->id == "r1");

    aoni::TaskConfig t;
    t.id = "t1";
    t.name = "Sistemas";
    t.sources = {R"(C:\sistemas)"};
    t.repository_ids = {"r1"};
    t.created_at = r.created_at;
    t.updated_at = r.created_at;
    store.upsert_task(t);
    REQUIRE(store.get_task("Sistemas").has_value());

    auto bundle = store.export_config();
    REQUIRE(bundle.repositories.size() == 1);
    REQUIRE(bundle.tasks.size() == 1);
    REQUIRE(bundle.sha256.size() == 64);
    std::cout << "  [OK] store_crud_and_export\n";
}

static void test_preflight_and_hooks() {
    auto tmp = make_temp_dir("pre");
    std::string p = aoni::wide_to_utf8(tmp.wstring());

    bool missing_cfg_failed = false;
    try { (void)aoni::check_destination(p, std::nullopt, true); } catch (...) { missing_cfg_failed = true; }
    REQUIRE(missing_cfg_failed);

    auto ok = aoni::check_destination(p, 1024, false);
    REQUIRE(ok.reachable && ok.writable && !ok.repo_initialized);

    aoni::HookContext ctx{"t1", "Demo", "r1", "running"};
    aoni::HookConfig h;
    h.command = "cmd.exe";
    h.args = {"/C", "exit /B 0"};
    REQUIRE(aoni::run_hook(h, ctx).status == aoni::HookStatus::Ok);
    h.args = {"/C", "exit /B 2"};
    REQUIRE(aoni::run_hook(h, ctx).status == aoni::HookStatus::Partial);
    h.args = {"/C", "exit /B 1"};
    REQUIRE(aoni::run_hook(h, ctx).status == aoni::HookStatus::Failed);

    std::error_code ec;
    fs::remove_all(tmp, ec);
    std::cout << "  [OK] preflight_and_hooks\n";
}

static void test_retention_policy() {
    int64_t now = 1796126400; // 2026-12-01
    auto mk = [](const char* id, const char* tree, const char* ym, int64_t ts, bool partial) {
        return aoni::RetentionCandidate{id, tree, ts, ym, partial, false};
    };

    std::vector<aoni::RetentionCandidate> snaps = {
        mk("m1", "tree-A", "2026-01", now - 310 * 86400, false),
        mk("m2", "tree-B", "2026-02", now - 280 * 86400, false),
        mk("m3", "tree-C", "2026-03", now - 250 * 86400, false),
        mk("m4", "tree-C", "2026-04", now - 220 * 86400, false),
        mk("m5", "tree-C", "2026-05", now - 190 * 86400, false),
        mk("partial_old", "tree-X", "2026-06", now - 160 * 86400, true),
        mk("recent", "tree-C", "2026-11", now - 3 * 86400, false),
    };

    aoni::RetentionPolicy pol{35, 3, true};

    // Partial run must delete NOTHING
    auto p_fail = aoni::plan_retention(snaps, pol, now, false);
    REQUIRE(p_fail.delete_ids.empty());

    // Clean run keeps m1, m2, m3 (3 distinct months) + recent; prunes m4, m5, partial_old
    auto p_ok = aoni::plan_retention(snaps, pol, now, true);
    REQUIRE(p_ok.monthly_distinct_ids.size() == 3);
    REQUIRE(p_ok.monthly_distinct_ids[0] == "m1");
    REQUIRE(p_ok.monthly_distinct_ids[1] == "m2");
    REQUIRE(p_ok.monthly_distinct_ids[2] == "m3");
    REQUIRE(p_ok.delete_ids.size() == 3);
    std::cout << "  [OK] retention_policy\n";
}

static void test_scheduler() {
    aoni::ScheduleConfig s;
    s.kind = aoni::ScheduleKind::Interval;
    s.interval_minutes = 60;
    int64_t created = 1000000;
    REQUIRE(!aoni::schedule_is_due(s, created, created, created + 3599));
    REQUIRE(aoni::schedule_is_due(s, created, created, created + 3600));

    aoni::ScheduleConfig m;
    m.kind = aoni::ScheduleKind::Manual;
    REQUIRE(!aoni::schedule_is_due(m, std::nullopt, created, created + 9999999));
    std::cout << "  [OK] scheduler\n";
}

static void test_multi_destination_e2e() {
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
    aoni::MemoryCredentialStore creds;

    auto [repo_a, key_a] = aoni::register_repository(store, creds, "DestA", aoni::wide_to_utf8(repo_a_dir.wstring()), 3, 1024);
    auto [repo_b, key_b] = aoni::register_repository(store, creds, "DestB", aoni::wide_to_utf8(repo_b_dir.wstring()), 3, 1024);
    REQUIRE(key_a.rfind("AONI-", 0) == 0);

    aoni::TaskConfig task;
    task.id = "task-e2e";
    task.name = "DemoE2E";
    task.sources = {aoni::wide_to_utf8(src.wstring())};
    task.excludes = {"*.tmp"};
    task.repository_ids = {repo_a.id, repo_b.id};
    task.created_at = aoni::now_utc_iso();
    task.updated_at = task.created_at;
    store.upsert_task(task);

    // 1. Both destinations succeed
    auto run1 = aoni::run_task(store, creds, "DemoE2E");
    REQUIRE(run1.status == aoni::RunStatus::Success);
    REQUIRE(run1.destination_results.size() == 2);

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

    // Streaming in-memory read + ephemeral read-only extraction + restore + full integrity check
    auto [bytes, total, ms] = opened_a->read_file_bytes(sid, hello_path, 0, 1024);
    REQUIRE(total == 23);
    REQUIRE(std::string(bytes.begin(), bytes.end()) == "Hello AoniBackup C++20!");

    auto [eph, esize, ems] = opened_a->extract_file_ephemeral(sid, hello_path);
    REQUIRE(esize == 23);
    SetFileAttributesW(eph.c_str(), FILE_ATTRIBUTE_NORMAL);
    std::error_code ec;
    fs::remove(eph, ec);

    auto rrep = opened_a->restore(sid, hello_path, restore_dir);
    REQUIRE(rrep.files_restored >= 1);

    auto chk = opened_a->check(true);
    REQUIRE(chk.ok && chk.chunks_checked >= 1);

    // 2. Simulate DestB offline: DestA still succeeds, DestB fails without auto-creating
    fs::remove_all(repo_b_dir, ec);
    auto run2 = aoni::run_task(store, creds, "DemoE2E");
    REQUIRE(run2.status == aoni::RunStatus::Partial);
    REQUIRE(run2.destination_results[0].status == aoni::RunStatus::Success);
    REQUIRE(run2.destination_results[1].status == aoni::RunStatus::Failed);
    REQUIRE(!fs::exists(repo_b_dir));

    fs::remove_all(tmp, ec);
    std::cout << "  [OK] multi_destination_e2e\n";
}

static void test_vss_mapping_and_fallback() {
    // Volume root extraction
    REQUIRE(aoni::extract_local_fixed_volume_root("C:\\Windows") == L"C:\\");
    REQUIRE(aoni::extract_local_fixed_volume_root("c:/Windows/System32") == L"C:\\");
    REQUIRE(aoni::extract_local_fixed_volume_root("\\\\server\\share\\docs").empty());
    REQUIRE(aoni::extract_local_fixed_volume_root("relative\\folder").empty());

    // Synthetic mapping translation + round-trip untranslate
    aoni::VssSnapshotSet vss;
    vss.add_mapping_for_test(L"C:\\", L"\\\\?\\GLOBALROOT\\Device\\HarddiskVolumeShadowCopy9");
    REQUIRE(vss.active());
    REQUIRE(vss.volume_count() == 1);

    fs::path shadow = vss.translate_path(fs::path(L"c:/Users/Demo/AppData/file.db"));
    REQUIRE(shadow.wstring() == L"\\\\?\\GLOBALROOT\\Device\\HarddiskVolumeShadowCopy9\\Users\\Demo\\AppData\\file.db");

    fs::path logical = vss.untranslate_path(shadow);
    REQUIRE(logical.wstring() == L"C:\\Users\\Demo\\AppData\\file.db");

    // UNC and unmapped drives pass through unchanged
    fs::path unc(L"\\\\fileserver\\share\\doc.txt");
    REQUIRE(vss.translate_path(unc) == unc);
    REQUIRE(vss.untranslate_path(unc) == unc);

    fs::path unmapped(L"Z:\\Archive\\data.bin");
    REQUIRE(vss.translate_path(unmapped) == unmapped);

    // UNC-only sources: no shadow copy needed, no warnings
    aoni::VssSnapshotSet vss_unc;
    std::vector<std::string> warnings;
    REQUIRE(!vss_unc.create_for_sources({"\\\\fileserver\\share\\docs"}, warnings));
    REQUIRE(warnings.empty());

    // Non-elevated fallback produces a clear warning and never throws
    if (!aoni::is_process_elevated()) {
        aoni::VssSnapshotSet vss_local;
        std::vector<std::string> w2;
        REQUIRE(!vss_local.create_for_sources({"C:\\Windows"}, w2));
        REQUIRE(!w2.empty());
    }

    std::cout << "  [OK] vss_mapping_and_fallback\n";
}

static std::string http_request(uint16_t port, const std::string& raw_req) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    REQUIRE(s != INVALID_SOCKET);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    REQUIRE(connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);

    size_t sent = 0;
    while (sent < raw_req.size()) {
        int n = send(s, raw_req.data() + sent, static_cast<int>(raw_req.size() - sent), 0);
        REQUIRE(n > 0);
        sent += static_cast<size_t>(n);
    }

    std::string resp;
    char buf[4096];
    for (;;) {
        int n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        resp.append(buf, buf + n);
    }
    closesocket(s);
    return resp;
}

static void test_webdav_readonly_mount() {
    fs::path tmp = make_temp_dir("webdav");
    fs::path src = tmp / "src";
    fs::path repo_dir = tmp / "repo";
    fs::create_directories(src / "sub");
    {
        std::ofstream(src / "sub" / "hello.txt", std::ios::binary) << "Hello WebDAV AoniBackup!";
    }

    std::string key = aoni::generate_recovery_key();
    std::string repo_utf8 = aoni::wide_to_utf8(repo_dir.wstring());
    aoni::AoniRepo::init(repo_utf8, key, 1);
    std::shared_ptr<aoni::AoniRepo> repo = aoni::AoniRepo::open(repo_utf8, key);
    auto br = repo->backup({aoni::wide_to_utf8(src.wstring())}, {}, {}, "T", "WebDavTask");
    auto snap = repo->load_snapshot(br.snapshot_id);
    std::string hello_path;
    for (const auto& e : snap.entries) {
        if (e.path.ends_with("hello.txt")) hello_path = e.path;
    }
    REQUIRE(!hello_path.empty());

    aoni::WebDavMount mount;
    mount.start(repo, br.snapshot_id, 0);
    REQUIRE(mount.is_running());
    REQUIRE(mount.port() > 0);
    REQUIRE(mount.unc_path().find("\\\\localhost@") == 0);

    uint16_t port = mount.port();

    // 1. OPTIONS /aoni/ -> 200 OK + DAV: 1
    std::string r_opt = http_request(port, "OPTIONS /aoni/ HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
    REQUIRE(r_opt.find("200 OK") != std::string::npos);
    REQUIRE(r_opt.find("DAV: 1") != std::string::npos);

    // 2. PROPFIND /aoni/ (Depth: 1) -> 207 Multi-Status
    std::string r_pf = http_request(port, "PROPFIND /aoni/ HTTP/1.1\r\nHost: localhost\r\nDepth: 1\r\nConnection: close\r\n\r\n");
    REQUIRE(r_pf.find("207 Multi-Status") != std::string::npos);
    REQUIRE(r_pf.find("<D:multistatus") != std::string::npos);

    // 3. GET full file -> 200 OK + exact payload
    std::string r_get = http_request(port, "GET /aoni/" + hello_path + " HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
    REQUIRE(r_get.find("200 OK") != std::string::npos);
    auto body_pos = r_get.find("\r\n\r\n");
    REQUIRE(body_pos != std::string::npos);
    REQUIRE(r_get.substr(body_pos + 4) == "Hello WebDAV AoniBackup!");

    // 4. GET with Range: bytes=0-4 -> 206 Partial Content + "Hello"
    std::string r_rng = http_request(port, "GET /aoni/" + hello_path + " HTTP/1.1\r\nHost: localhost\r\nRange: bytes=0-4\r\nConnection: close\r\n\r\n");
    REQUIRE(r_rng.find("206 Partial Content") != std::string::npos);
    auto rbody = r_rng.find("\r\n\r\n");
    REQUIRE(rbody != std::string::npos);
    REQUIRE(r_rng.substr(rbody + 4) == "Hello");

    // 5. PUT -> 403 Forbidden (strictly read-only)
    std::string r_put = http_request(port, "PUT /aoni/" + hello_path + " HTTP/1.1\r\nHost: localhost\r\nContent-Length: 3\r\nConnection: close\r\n\r\nabc");
    REQUIRE(r_put.find("403 Forbidden") != std::string::npos);

    // 6. GET missing -> 404 Not Found
    std::string r_404 = http_request(port, "GET /aoni/does-not-exist.txt HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
    REQUIRE(r_404.find("404 Not Found") != std::string::npos);

    mount.stop();
    REQUIRE(!mount.is_running());

    std::error_code ec;
    fs::remove_all(tmp, ec);
    std::cout << "  [OK] webdav_readonly_mount\n";
}

static void test_importers() {
    const auto& reg = aoni::ImporterRegistry::default_registry();
    REQUIRE(reg.providers().size() >= 3);

    // 1. Cobian Reflector XML .lst (multi-task, UseVSC, weekly schedule, pre/post events)
    {
        const std::string xml =
            "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
            "<Tasks>\n"
            "  <Task>\n"
            "    <Name>Docs Weekly</Name>\n"
            "    <Enabled>true</Enabled>\n"
            "    <UseVSC>true</UseVSC>\n"
            "    <Sources>\n"
            "      <Source>1,\"C:\\Data\\Docs\"</Source>\n"
            "      <Source>2,\"ftp://example.invalid/remote\"</Source>\n"
            "    </Sources>\n"
            "    <Destinations>\n"
            "      <Destination>1,\"D:\\Backups\\Docs\"</Destination>\n"
            "    </Destinations>\n"
            "    <Exclusions>\n"
            "      <Exclusion>*.tmp</Exclusion>\n"
            "      <Exclusion>*/Cache/*</Exclusion>\n"
            "    </Exclusions>\n"
            "    <ScheduleType>Weekly</ScheduleType>\n"
            "    <Time>19:30:00</Time>\n"
            "    <DaysOfTheWeek>Mon,Wed,Fri</DaysOfTheWeek>\n"
            "    <PreBackupEvents>\n"
            "      <Event><Type>ExecuteAndWait</Type><Program>cmd.exe</Program><Parameters>/c echo pre</Parameters></Event>\n"
            "    </PreBackupEvents>\n"
            "    <PostBackupEvents>\n"
            "      <Event><Type>Shutdown</Type></Event>\n"
            "    </PostBackupEvents>\n"
            "  </Task>\n"
            "  <Task>\n"
            "    <Name>Photos Manual</Name>\n"
            "    <Enabled>false</Enabled>\n"
            "    <Source>\"D:\\Photos\"</Source>\n"
            "    <Destination>\"E:\\BackupPhotos\"</Destination>\n"
            "    <ScheduleType>Manually</ScheduleType>\n"
            "  </Task>\n"
            "</Tasks>\n";

        auto res = reg.import_text(xml, "MainList.lst");
        REQUIRE(res.provider_id == "cobian");
        REQUIRE(res.tasks.size() == 2);

        const auto& t1 = res.tasks[0];
        REQUIRE(t1.task.name == "Docs Weekly");
        REQUIRE(t1.task.enabled);
        REQUIRE(t1.task.use_vss);
        REQUIRE(t1.task.sources.size() == 1);
        REQUIRE(t1.task.sources[0] == "C:\\Data\\Docs");
        REQUIRE(t1.original_destinations.size() == 1);
        REQUIRE(t1.original_destinations[0] == "D:\\Backups\\Docs");
        REQUIRE(t1.task.excludes.size() == 2);
        REQUIRE(t1.task.schedule.kind == aoni::ScheduleKind::Weekly);
        REQUIRE(t1.task.schedule.hour == 19 && t1.task.schedule.minute == 30);
        REQUIRE(t1.task.schedule.days == (std::vector<int>{1, 3, 5}));
        REQUIRE(t1.task.pre_hooks.size() == 1);
        REQUIRE(t1.task.pre_hooks[0].command == "cmd.exe");
        REQUIRE(t1.warnings.size() == 2); // FTP source + Shutdown event

        const auto& t2 = res.tasks[1];
        REQUIRE(t2.task.name == "Photos Manual");
        REQUIRE(!t2.task.enabled);
        REQUIRE(t2.task.schedule.kind == aoni::ScheduleKind::Manual);
    }

    // 2. Cobian Backup 11 Gravity UTF-16 LE BOM .lst file on disk
    {
        fs::path tmp = make_temp_dir("imp_cob11");
        fs::path lst_path = tmp / "gravity.lst";
        const std::wstring content =
            L"{11//\r\n"
            L"Name=Trabajo Gravity\r\n"
            L"Enabled=true\r\n"
            L"Use volume shadow copies=true\r\n"
            L"Source=1,\"C:\\Proyectos\"\r\n"
            L"Source=0,\"C:\\Config\\app.ini\"\r\n"
            L"Source=2,\"ftp://example.invalid/old\"\r\n"
            L"Destination=1,\"E:\\Respaldo\"\r\n"
            L"Exclusions=*.log\r\n"
            L"Schedule type=2\r\n"
            L"Time=08:15:00\r\n"
            L"Pre backup events=EXECUTEANDWAIT,\"powershell.exe\",\"-NoProfile -File pre.ps1\"\r\n"
            L"}\r\n";

        {
            std::ofstream os(lst_path, std::ios::binary | std::ios::trunc);
            const unsigned char bom[2] = {0xFF, 0xFE};
            os.write(reinterpret_cast<const char*>(bom), 2);
            os.write(reinterpret_cast<const char*>(content.data()), static_cast<std::streamsize>(content.size() * sizeof(wchar_t)));
        }

        auto res = reg.import_file(lst_path);
        REQUIRE(res.provider_id == "cobian");
        REQUIRE(res.tasks.size() == 1);
        const auto& t = res.tasks[0];
        REQUIRE(t.task.name == "Trabajo Gravity");
        REQUIRE(t.task.use_vss);
        REQUIRE(t.task.sources.size() == 2);
        REQUIRE(t.task.sources[0] == "C:\\Proyectos");
        REQUIRE(t.task.sources[1] == "C:\\Config\\app.ini");
        REQUIRE(t.original_destinations.size() == 1);
        REQUIRE(t.original_destinations[0] == "E:\\Respaldo");
        REQUIRE(t.task.excludes.size() == 1 && t.task.excludes[0] == "*.log");
        REQUIRE(t.task.schedule.kind == aoni::ScheduleKind::Daily);
        REQUIRE(t.task.schedule.hour == 8 && t.task.schedule.minute == 15);
        REQUIRE(t.task.pre_hooks.size() == 1);
        REQUIRE(t.task.pre_hooks[0].command == "powershell.exe");
        REQUIRE(!t.warnings.empty()); // FTP source skipped

        std::error_code ec;
        fs::remove_all(tmp, ec);
    }

    // 3. KLS Backup XML .bkp profile (folder + registry warning, target, filters, interval, hook)
    {
        const std::string kls =
            "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
            "<KLSBackupProfile>\n"
            "  <General>\n"
            "    <Name>Perfil KLS Oficina</Name>\n"
            "    <Enabled>true</Enabled>\n"
            "    <UseVSS>true</UseVSS>\n"
            "  </General>\n"
            "  <BackupItems>\n"
            "    <Item type=\"folder\" path=\"C:\\Oficina\\Planillas\" />\n"
            "    <Item type=\"registry\" path=\"HKCU\\Software\\Demo\" />\n"
            "  </BackupItems>\n"
            "  <Target type=\"local\">\n"
            "    <Path>F:\\KLSBackups</Path>\n"
            "  </Target>\n"
            "  <Filters>\n"
            "    <Exclude>*.bak;*.temp</Exclude>\n"
            "  </Filters>\n"
            "  <Schedule>\n"
            "    <Type>Interval</Type>\n"
            "    <IntervalMinutes>120</IntervalMinutes>\n"
            "  </Schedule>\n"
            "  <BeforeBackup>\n"
            "    <Command>C:\\Scripts\\prep.bat</Command>\n"
            "    <Parameters>/quiet</Parameters>\n"
            "  </BeforeBackup>\n"
            "</KLSBackupProfile>\n";

        auto res = reg.import_text(kls, "oficina.bkp");
        REQUIRE(res.provider_id == "kls");
        REQUIRE(res.tasks.size() == 1);
        const auto& t = res.tasks[0];
        REQUIRE(t.task.name == "Perfil KLS Oficina");
        REQUIRE(t.task.use_vss);
        REQUIRE(t.task.sources.size() == 1);
        REQUIRE(t.task.sources[0] == "C:\\Oficina\\Planillas");
        REQUIRE(t.original_destinations.size() == 1);
        REQUIRE(t.original_destinations[0] == "F:\\KLSBackups");
        REQUIRE(t.task.excludes.size() == 2);
        REQUIRE(t.task.schedule.kind == aoni::ScheduleKind::Interval);
        REQUIRE(t.task.schedule.interval_minutes == 120);
        REQUIRE(t.task.pre_hooks.size() == 1);
        REQUIRE(t.task.pre_hooks[0].command == "C:\\Scripts\\prep.bat");
        REQUIRE(!t.warnings.empty()); // registry item skipped
    }

    // 4. AoniBackup JSON export round-trip import
    {
        aoni::RepositoryConfig r;
        r.id = "repo-1";
        r.name = "DiscoExterno";
        r.path = "E:\\AoniRepo";
        aoni::TaskConfig t;
        t.id = "orig-task-id";
        t.name = "Respaldo Documentos";
        t.sources = {"C:\\Users\\Demo\\Documents"};
        t.repository_ids = {"repo-1"};
        t.use_vss = true;

        nlohmann::json doc = {
            {"schema_version", 1},
            {"repositories", nlohmann::json::array({aoni::to_json_repo(r)})},
            {"tasks", nlohmann::json::array({aoni::to_json_task(t)})},
        };

        auto res = reg.import_text(doc.dump(2), "aonibackup-config.json");
        REQUIRE(res.provider_id == "aoni");
        REQUIRE(res.tasks.size() == 1);
        REQUIRE(res.tasks[0].task.name == "Respaldo Documentos");
        REQUIRE(res.tasks[0].task.id != "orig-task-id");
        REQUIRE(res.tasks[0].task.repository_ids.empty());
        REQUIRE(res.tasks[0].original_destinations.size() == 1);
        REQUIRE(res.tasks[0].original_destinations[0].find("E:\\AoniRepo") != std::string::npos);
    }

    // 5. Default import folder & file discovery
    {
        fs::path tmp = make_temp_dir("import_discover");
        fs::path missing_dir = tmp / "missing";
        fs::path empty_dir = tmp / "empty";
        fs::path populated_dir = tmp / "populated";
        fs::create_directories(empty_dir);
        fs::create_directories(populated_dir);
        { std::ofstream(populated_dir / "notes.txt") << "ignore"; }
        { std::ofstream(populated_dir / "secondary.lst") << "x"; }
        { std::ofstream(populated_dir / "MainList.lst") << "y"; }

        class DiscoveryTestProvider final : public aoni::ImportProvider {
        public:
            std::vector<aoni::DefaultImportLocation> locs;
            std::string id() const override { return "testdisc"; }
            std::string display_name() const override { return "Test Discover"; }
            std::vector<std::string> file_extensions() const override { return {"lst"}; }
            std::vector<aoni::DefaultImportLocation> default_locations() const override { return locs; }
            int detect_confidence(const std::string&, const std::string&) const override { return 0; }
            aoni::ImportResult parse(const std::string&, const std::string&) const override { return {}; }
        };

        auto prov = std::make_unique<DiscoveryTestProvider>();
        prov->locs = {
            {"Missing", missing_dir},
            {"Empty", empty_dir},
            {"Populated", populated_dir},
        };
        aoni::ImporterRegistry test_reg;
        test_reg.register_provider(std::move(prov));

        auto found = test_reg.discover_default_sources();
        REQUIRE(found.size() == 2);
        REQUIRE(found[0].label == "Populated");
        REQUIRE(found[0].files.size() == 2);
        REQUIRE(found[0].files[0].filename() == "MainList.lst");
        REQUIRE(found[0].files[1].filename() == "secondary.lst");
        REQUIRE(found[1].label == "Empty");
        REQUIRE(found[1].files.empty());

        auto best = test_reg.best_default_directory();
        REQUIRE(best.has_value());
        REQUIRE(*best == populated_dir);

        // Verify real machine discovery executes cleanly without throwing.
        (void)reg.discover_default_sources();
    }

    std::cout << "  [OK] importers\n";
}

static void test_service_vault_and_ipc() {
    // 1. Machine-scoped DPAPI credential vault round-trip & no plaintext on disk
    fs::path tmp = make_temp_dir("service_ipc");
    fs::path vault_dir = tmp / "keys";
    {
        aoni::MachineDpapiCredentialStore vault(vault_dir);
        const std::string repo_id = "test-repo-dpapi-01";
        const std::string secret = aoni::generate_recovery_key();
        vault.set_repo_key(repo_id, secret);

        fs::path key_file = vault_dir / L"test-repo-dpapi-01.key";
        REQUIRE(fs::exists(key_file));
        {
            std::ifstream is(key_file, std::ios::binary);
            std::string raw((std::istreambuf_iterator<char>(is)), std::istreambuf_iterator<char>());
            REQUIRE(!raw.empty());
            REQUIRE(raw.find(secret) == std::string::npos);
        }

        REQUIRE(vault.get_repo_key(repo_id) == secret);
        vault.delete_repo_key(repo_id);
        REQUIRE(!fs::exists(key_file));
        bool threw = false;
        try { vault.get_repo_key(repo_id); } catch (...) { threw = true; }
        REQUIRE(threw);
    }

    // 2. ServiceEngine + ServiceIpcClient end-to-end over a unique Windows Named Pipe
    {
        fs::path db_path = tmp / "svc.db";
        fs::path src_dir = tmp / "src";
        fs::path repo_dir = tmp / "repo";
        fs::create_directories(src_dir);
        fs::create_directories(repo_dir);
        {
            std::ofstream(src_dir / "note.txt", std::ios::binary) << "Service IPC backup payload!";
        }

        auto svc_creds_ptr = std::make_unique<aoni::MachineDpapiCredentialStore>(vault_dir);
        std::string task_id;
        {
            aoni::Store store(db_path);
            auto [rcfg, _] = aoni::register_repository(
                store, *svc_creds_ptr, "SvcRepo", aoni::wide_to_utf8(repo_dir.wstring()), 1);
            aoni::TaskConfig t;
            t.id = "svc-task-1";
            t.name = "ServicioE2E";
            t.sources = {aoni::wide_to_utf8(src_dir.wstring())};
            t.repository_ids = {rcfg.id};
            t.created_at = aoni::now_utc_iso();
            t.updated_at = t.created_at;
            store.upsert_task(t);
            task_id = t.id;
        }

        std::wstring pipe_name = L"\\\\.\\pipe\\AoniBackupTest_" + aoni::utf8_to_wide(aoni::generate_uuid_v4().substr(0, 8));
        aoni::ServiceEngine engine(db_path, std::move(svc_creds_ptr), pipe_name, false);
        engine.start();

        aoni::ServiceIpcClient client(pipe_name);
        std::string err;
        std::optional<aoni::ServiceStatusSnapshot> initial;
        for (int i = 0; i < 20 && !initial; ++i) {
            err.clear();
            initial = client.query_status(300, &err);
            if (!initial) Sleep(50);
        }
        if (!initial) {
            std::cerr << "query_status failed: " << err << "\n";
        }
        REQUIRE(initial.has_value() && initial->connected);

        err.clear();
        REQUIRE(client.trigger_run(task_id, err, 2000));

        bool done = false;
        for (int i = 0; i < 300; ++i) {
            auto st = client.query_status(500);
            if (st && st->last_finished_seq >= 1 && st->active_task_ids.empty()) {
                done = true;
                break;
            }
            Sleep(50);
        }
        REQUIRE(done);
        engine.stop();

        aoni::Store store(db_path);
        auto runs = store.list_runs(task_id, 5);
        REQUIRE(!runs.empty());
        REQUIRE(runs[0].status == aoni::RunStatus::Success);
    }

    // 3. Read-only SCM query never throws
    auto scm_state = aoni::query_service_state();
    (void)scm_state;

    std::error_code ec;
    fs::remove_all(tmp, ec);
    std::cout << "  [OK] service_vault_and_ipc\n";
}

static void test_notifications_and_webhook() {
    // 1. Level filtering matrix
    REQUIRE(!aoni::should_notify(aoni::NotifyLevel::Never, aoni::RunStatus::Failed));
    REQUIRE(!aoni::should_notify(aoni::NotifyLevel::ErrorsOnly, aoni::RunStatus::Success));
    REQUIRE(!aoni::should_notify(aoni::NotifyLevel::ErrorsOnly, aoni::RunStatus::Partial));
    REQUIRE(aoni::should_notify(aoni::NotifyLevel::ErrorsOnly, aoni::RunStatus::Failed));
    REQUIRE(!aoni::should_notify(aoni::NotifyLevel::ErrorsAndPartial, aoni::RunStatus::Success));
    REQUIRE(aoni::should_notify(aoni::NotifyLevel::ErrorsAndPartial, aoni::RunStatus::Partial));
    REQUIRE(aoni::should_notify(aoni::NotifyLevel::ErrorsAndPartial, aoni::RunStatus::Failed));
    REQUIRE(aoni::should_notify(aoni::NotifyLevel::Always, aoni::RunStatus::Success));
    REQUIRE(!aoni::should_notify(aoni::NotifyLevel::Always, aoni::RunStatus::Cancelled));
    REQUIRE(!aoni::should_notify(aoni::NotifyLevel::Always, aoni::RunStatus::Running));

    // 2. Settings round-trip in SQLite app_settings & absent from export_config()
    {
        auto store = aoni::Store::open_in_memory();
        aoni::NotificationConfig cfg;
        cfg.desktop_toast = false;
        cfg.level = aoni::NotifyLevel::Always;
        cfg.webhook_enabled = true;
        cfg.webhook_url = "https://hooks.example.invalid/notify";
        cfg.webhook_auth_header = "Bearer super-secret-token";
        cfg.timeout_ms = 5000;
        aoni::save_notification_config(store, cfg);

        auto loaded = aoni::load_notification_config(store);
        REQUIRE(!loaded.desktop_toast);
        REQUIRE(loaded.level == aoni::NotifyLevel::Always);
        REQUIRE(loaded.webhook_enabled);
        REQUIRE(loaded.webhook_url == cfg.webhook_url);
        REQUIRE(loaded.webhook_auth_header == cfg.webhook_auth_header);
        REQUIRE(loaded.timeout_ms == 5000);

        auto bundle = store.export_config();
        REQUIRE(bundle.repositories.empty());
        REQUIRE(bundle.tasks.empty());
    }

    // 3. Real WinHTTP POST JSON webhook against a local loopback server
    {
        WSADATA wsa{};
        REQUIRE(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
        SOCKET srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        REQUIRE(srv != INVALID_SOCKET);

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        addr.sin_port = 0;
        REQUIRE(bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        REQUIRE(listen(srv, 1) == 0);

        int addr_len = sizeof(addr);
        REQUIRE(getsockname(srv, reinterpret_cast<sockaddr*>(&addr), &addr_len) == 0);
        uint16_t port = ntohs(addr.sin_port);

        std::string captured;
        std::thread server_thread([srv, &captured]() {
            SOCKET cli = accept(srv, nullptr, nullptr);
            if (cli != INVALID_SOCKET) {
                char buf[4096];
                size_t content_len = 0;
                size_t header_end = std::string::npos;
                for (;;) {
                    int n = recv(cli, buf, sizeof(buf), 0);
                    if (n <= 0) break;
                    captured.append(buf, buf + n);
                    if (header_end == std::string::npos) {
                        header_end = captured.find("\r\n\r\n");
                        if (header_end != std::string::npos) {
                            std::string hdrs = captured.substr(0, header_end);
                            std::string lower = hdrs;
                            std::transform(lower.begin(), lower.end(), lower.begin(),
                                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                            size_t clp = lower.find("content-length:");
                            if (clp != std::string::npos) {
                                content_len = static_cast<size_t>(std::strtoul(lower.c_str() + clp + 15, nullptr, 10));
                            }
                        }
                    }
                    if (header_end != std::string::npos && captured.size() >= header_end + 4 + content_len) {
                        break;
                    }
                }
                const char* resp = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nOK";
                send(cli, resp, static_cast<int>(strlen(resp)), 0);
                closesocket(cli);
            }
            closesocket(srv);
        });

        aoni::TaskRunRecord run;
        run.id = "run-hook-1";
        run.task_id = "task-hook-1";
        run.task_name = "RespaldoNocturno";
        run.status = aoni::RunStatus::Failed;
        run.summary = "0/1 destination(s) succeeded (failed)";
        run.started_at = aoni::now_utc_iso();
        run.finished_at = run.started_at;
        auto payload = aoni::build_webhook_payload(run, "TEST-PC");

        std::string url = "http://127.0.0.1:" + std::to_string(port) + "/aoni-hook";
        auto res = aoni::send_webhook_json(url, payload, "Bearer test-secret-123", 4000);
        server_thread.join();
        WSACleanup();

        if (!res.ok) {
            std::cerr << "webhook failed: " << res.error << " (status=" << res.http_status << ")\n";
        }
        REQUIRE(res.ok && res.http_status == 200);
        REQUIRE(captured.find("POST /aoni-hook") != std::string::npos);
        REQUIRE(captured.find("Bearer test-secret-123") != std::string::npos);
        REQUIRE(captured.find("application/json") != std::string::npos);
        auto bpos = captured.find("\r\n\r\n");
        REQUIRE(bpos != std::string::npos);
        auto parsed = nlohmann::json::parse(captured.substr(bpos + 4));
        REQUIRE(parsed.value("app", "") == "AoniBackup");
        REQUIRE(parsed.value("status", "") == "failed");
        REQUIRE(parsed.value("task_name", "") == "RespaldoNocturno");
    }

    std::cout << "  [OK] notifications_and_webhook\n";
}

static void test_repo_locks_compact_and_sample_check() {
    fs::path tmp = make_temp_dir("repo_health");
    fs::path src = tmp / "src";
    fs::path repo_dir = tmp / "repo";
    fs::create_directories(src);

    std::string key = aoni::generate_recovery_key();
    std::string repo_u8 = aoni::wide_to_utf8(repo_dir.wstring());
    aoni::AoniRepo::init(repo_u8, key, 1);
    auto repo = aoni::AoniRepo::open(repo_u8, key, 1);

    // 1. Repository locks query & unlock helper
    REQUIRE(repo->list_active_locks().empty());
    repo->unlock_stale_locks();

    // 2. Pack compaction (incompressible random files -> ~50% dead after deleting snap 1)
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
    auto crep = repo->compact(0.05);
    (void)crep;

    // Verify b.bin is intact after prune & compaction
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

    // 3. Partial sample check & full check
    auto chk_sample = repo->check(true, 25);
    REQUIRE(chk_sample.ok);
    auto chk_full = repo->check(true, 100);
    REQUIRE(chk_full.ok);

    // 4. Client-side append-only guard blocks prune & compact (persisted across reopen)
    repo->set_append_only(true);
    auto repo_ao = aoni::AoniRepo::open(repo_u8, key, 1);
    REQUIRE(repo_ao->is_append_only());
    bool del_blocked = false;
    try { repo_ao->delete_snapshots_and_prune({b2.snapshot_id}); } catch (...) { del_blocked = true; }
    REQUIRE(del_blocked);
    bool cmp_blocked = false;
    try { repo_ao->compact(0.01); } catch (...) { cmp_blocked = true; }
    REQUIRE(cmp_blocked);

    // Corrupt 1 byte in a pack file under data/ and verify check(true, 100) catches it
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
    auto chk_bad = repo_ao->check(true, 100);
    REQUIRE(!chk_bad.ok);

    fs::remove_all(tmp, ec);
    std::cout << "  [OK] repo_locks_compact_and_sample_check\n";
}

static void test_diff_aoniignore_and_catchup() {
    // 1. Windows exclusion presets exist
    auto presets = aoni::default_windows_exclude_presets();
    REQUIRE(presets.size() >= 5);

    // 2. .aoniignore + Snapshot Diff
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
    REQUIRE(saw_keep && !saw_log && !saw_bak);

    // Mutate: modify keep.txt, remove remove_me.txt, add added.txt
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

    // 3. Catch-up (run_if_missed) scheduling rule
    // Build a deterministic timestamp 3 hours after 10:00 local time
    std::time_t now_t = std::time(nullptr);
    std::tm loc{};
    localtime_s(&loc, &now_t);
    loc.tm_hour = 10; loc.tm_min = 0; loc.tm_sec = 0; loc.tm_isdst = -1;
    int64_t slot_10 = static_cast<int64_t>(std::mktime(&loc));

    aoni::ScheduleConfig sc;
    sc.kind = aoni::ScheduleKind::Daily;
    sc.hour = 10;
    sc.minute = 0;
    sc.run_if_missed = true;
    REQUIRE(aoni::schedule_is_due(sc, slot_10 - 86400, 0, slot_10 + 3 * 3600));
    sc.run_if_missed = false;
    REQUIRE(!aoni::schedule_is_due(sc, slot_10 - 86400, 0, slot_10 + 3 * 3600));
    REQUIRE(aoni::schedule_is_due(sc, slot_10 - 86400, 0, slot_10 + 120));

    fs::remove_all(tmp, ec);
    std::cout << "  [OK] diff_aoniignore_and_catchup\n";
}

int main() {
    try {
        std::cout << "Running AoniBackup C++20 x64 test suite...\n";
        test_crypto_and_recovery_key();
        test_service_security_acls_and_integrity();
        test_store_crud_and_export();
        test_preflight_and_hooks();
        test_retention_policy();
        test_scheduler();
        test_multi_destination_e2e();
        test_vss_mapping_and_fallback();
        test_webdav_readonly_mount();
        test_importers();
        test_service_vault_and_ipc();
        test_notifications_and_webhook();
        test_repo_locks_compact_and_sample_check();
        test_diff_aoniignore_and_catchup();
        std::cout << "ALL 14 TEST SUITES PASSED!\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "TEST FAILED: " << ex.what() << "\n";
        return 1;
    }
}
