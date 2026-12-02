#include "core/chunker.hpp"
#include "core/crypto.hpp"
#include "core/hooks.hpp"
#include "core/models.hpp"
#include "core/preflight.hpp"
#include "core/repo.hpp"
#include "core/retention.hpp"
#include "core/runner.hpp"
#include "core/scheduler.hpp"
#include "core/store.hpp"
#include "core/vss.hpp"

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

static void test_chunker_and_zstd() {
    std::vector<uint8_t> repetitive(600 * 1024, 'A');
    bool comp = false;
    auto c = aoni::zstd_compress_smart(repetitive.data(), repetitive.size(), 3, comp);
    REQUIRE(comp);
    REQUIRE(c.size() < repetitive.size() / 20);
    auto back = aoni::zstd_decompress_exact(c.data(), c.size(), repetitive.size());
    REQUIRE(back == repetitive);

    // Random incompressible data should skip compression automatically
    auto rnd = aoni::random_bytes(32 * 1024);
    bool comp_rnd = true;
    auto r = aoni::zstd_compress_smart(rnd.data(), rnd.size(), 3, comp_rnd);
    REQUIRE(!comp_rnd);
    REQUIRE(r == rnd);

    auto spans = aoni::fastcdc_split(repetitive.data(), repetitive.size());
    REQUIRE(!spans.empty());
    size_t sum = 0;
    for (const auto& s : spans) sum += s.length;
    REQUIRE(sum == repetitive.size());
    std::cout << "  [OK] chunker_and_zstd\n";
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
    REQUIRE(rrep.files_restored == 1);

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

int main() {
    try {
        std::cout << "Running AoniBackup C++20 x64 test suite...\n";
        test_crypto_and_recovery_key();
        test_chunker_and_zstd();
        test_store_crud_and_export();
        test_preflight_and_hooks();
        test_retention_policy();
        test_scheduler();
        test_multi_destination_e2e();
        test_vss_mapping_and_fallback();
        std::cout << "ALL 8 TEST SUITES PASSED!\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "TEST FAILED: " << ex.what() << "\n";
        return 1;
    }
}
