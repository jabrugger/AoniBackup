#include "test_helpers.hpp"

#include "core/crypto.hpp"
#include "core/models.hpp"
#include "core/runner.hpp"
#include "core/service.hpp"
#include "core/store.hpp"

#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>

namespace fs = std::filesystem;

TEST_CASE("service_vault_and_ipc") {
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
        CHECK_THROWS((void)vault.get_repo_key(repo_id));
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
            disable_test_notifications(store);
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
        INFO("query_status error: " << err);
        REQUIRE(initial.has_value());
        REQUIRE(initial->connected);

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
}

TEST_CASE("service named pipe rejects remote clients") {
    CHECK((aoni::service_pipe_mode() & PIPE_REJECT_REMOTE_CLIENTS) != 0);
}
