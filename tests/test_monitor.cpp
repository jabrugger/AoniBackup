#include "test_helpers.hpp"

#include "core/crypto.hpp"
#include "core/models.hpp"
#include "core/monitor.hpp"
#include "core/service.hpp"
#include "core/store.hpp"

#include <windows.h>
#include <sddl.h>

#include <filesystem>
#include <memory>

namespace fs = std::filesystem;

namespace {
aoni::MonitorStatus status_with(uint64_t last, uint64_t problem, const char* instance = "a") {
    aoni::MonitorStatus s;
    s.instance = instance;
    s.last_seq = last;
    s.last_task = "T";
    s.last_status = last == problem ? "failed" : "success";
    s.problem_seq = problem;
    s.problem_task = "T";
    s.problem_status = "failed";
    return s;
}
} // namespace

TEST_CASE("monitor pipe grants interactive users read access only and rejects remote clients") {
    PSECURITY_DESCRIPTOR psd = nullptr;
    REQUIRE(ConvertStringSecurityDescriptorToSecurityDescriptorW(
        aoni::monitor_pipe_sddl(), SDDL_REVISION_1, &psd, nullptr));
    BOOL present = FALSE, defaulted = FALSE;
    PACL dacl = nullptr;
    REQUIRE(GetSecurityDescriptorDacl(psd, &present, &dacl, &defaulted));
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD sid_len = sizeof(sid);
    REQUIRE(CreateWellKnownSid(WinInteractiveSid, nullptr, sid, &sid_len));
    int interactive_aces = 0;
    for (DWORD i = 0; i < dacl->AceCount; ++i) {
        void* raw = nullptr;
        REQUIRE(GetAce(dacl, i, &raw));
        auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
        if (!EqualSid(&ace->SidStart, sid)) continue;
        ++interactive_aces;
        CHECK((ace->Mask & (FILE_WRITE_DATA | FILE_APPEND_DATA | WRITE_DAC | WRITE_OWNER | DELETE)) == 0);
        CHECK((ace->Mask & FILE_READ_DATA) != 0);
    }
    CHECK(interactive_aces == 1);
    LocalFree(psd);
    CHECK((aoni::monitor_pipe_mode() & PIPE_REJECT_REMOTE_CLIENTS) != 0);
}

TEST_CASE("monitor tracker alerts once per problem and when the service stops answering") {
    aoni::MonitorTracker t;
    CHECK(!t.update(status_with(1, 0)));
    CHECK(t.update(status_with(2, 2)).has_value());
    CHECK(!t.update(status_with(2, 2)));
    CHECK(!t.update(status_with(3, 2)));
    // A failure followed by a success between two polls is still reported.
    CHECK(t.update(status_with(5, 4)).has_value());
    // Service restart: an old problem is not repeated, a current one is reported.
    CHECK(!t.update(status_with(3, 1, "b")));
    CHECK(t.update(status_with(1, 1, "c")).has_value());

    CHECK(!t.update(std::nullopt));
    CHECK(!t.update(std::nullopt));
    CHECK(t.update(std::nullopt).has_value());
    CHECK(!t.update(std::nullopt));
}

TEST_CASE("monitor channel reports failed runs, hides paths and cannot be written to") {
    fs::path tmp = make_temp_dir("monitor");
    fs::path db_path = tmp / "svc.db";
    std::string task_id = "monitor-task";
    {
        aoni::Store store(db_path);
        disable_test_notifications(store);
        aoni::TaskConfig t;
        t.id = task_id;
        t.name = "SinOrigen";
        t.sources = {aoni::wide_to_utf8((tmp / "carpeta-secreta").wstring())};
        t.created_at = t.updated_at = aoni::now_utc_iso();
        store.upsert_task(t);
    }

    std::wstring pipe = L"\\\\.\\pipe\\AoniBackupTest_" + aoni::utf8_to_wide(aoni::generate_uuid_v4().substr(0, 8));
    std::wstring status_pipe = pipe + aoni::MONITOR_PIPE_SUFFIX;
    aoni::ServiceEngine engine(db_path, std::make_unique<aoni::MemoryCredentialStore>(), pipe, false);
    engine.start();

    std::optional<aoni::MonitorStatus> st;
    for (int i = 0; i < 40 && !st; ++i) {
        st = aoni::read_monitor_status(status_pipe);
        if (!st) Sleep(50);
    }
    REQUIRE(st.has_value());
    CHECK(st->last_seq == 0);

    // Outbound pipe: a client cannot even open it for writing, so it can never send commands.
    HANDLE w = CreateFileW(status_pipe.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(w == INVALID_HANDLE_VALUE);
    if (w != INVALID_HANDLE_VALUE) CloseHandle(w);

    aoni::ServiceIpcClient client(pipe);
    std::string err;
    REQUIRE(client.trigger_run(task_id, err, 2000));
    for (int i = 0; i < 200; ++i) {
        st = aoni::read_monitor_status(status_pipe);
        if (st && st->last_seq >= 1) break;
        Sleep(50);
    }
    REQUIRE(st.has_value());
    CHECK(st->last_status == "failed");
    CHECK(st->problem_seq == 1);
    CHECK(st->problem_task == "SinOrigen");
    CHECK(aoni::serialize_monitor_status(*st).find("carpeta-secreta") == std::string::npos);
    engine.stop();
}

TEST_CASE("a non-admin interactive user can read the status but cannot control the service") {
    BYTE admin_sid[SECURITY_MAX_SID_SIZE], iu_sid[SECURITY_MAX_SID_SIZE];
    DWORD len = sizeof(admin_sid);
    REQUIRE(CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, admin_sid, &len));
    len = sizeof(iu_sid);
    REQUIRE(CreateWellKnownSid(WinInteractiveSid, nullptr, iu_sid, &len));
    BOOL is_admin = FALSE, is_interactive = FALSE;
    CheckTokenMembership(nullptr, admin_sid, &is_admin);
    CheckTokenMembership(nullptr, iu_sid, &is_interactive);
    if (!is_admin || !is_interactive) {
        MESSAGE("skipped: needs an elevated interactive session to stand in for the service");
        return;
    }

    fs::path tmp = make_temp_dir("monitor_acl");
    { aoni::Store store(tmp / "svc.db"); }
    std::wstring pipe = L"\\\\.\\pipe\\AoniBackupTest_" + aoni::utf8_to_wide(aoni::generate_uuid_v4().substr(0, 8));
    std::wstring status_pipe = pipe + aoni::MONITOR_PIPE_SUFFIX;

    struct ServiceMode { // apply the real service ACLs for the duration of this test
        ServiceMode() { aoni::set_running_as_service(true); }
        ~ServiceMode() { aoni::set_running_as_service(false); }
    } service_mode;
    aoni::ServiceEngine engine(tmp / "svc.db", std::make_unique<aoni::MemoryCredentialStore>(), pipe, false);
    engine.start();
    aoni::ServiceIpcClient client(pipe);
    bool admin_ok = false;
    for (int i = 0; i < 40 && !admin_ok; ++i) {
        admin_ok = client.query_status(300).has_value();
        if (!admin_ok) Sleep(50);
    }
    REQUIRE(admin_ok);

    HANDLE own = nullptr, limited = nullptr;
    REQUIRE(OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY, &own));
    REQUIRE(CreateRestrictedToken(own, LUA_TOKEN, 0, nullptr, 0, nullptr, 0, nullptr, &limited));
    REQUIRE(ImpersonateLoggedOnUser(limited));
    auto status = aoni::read_monitor_status(status_pipe, 2000);
    HANDLE control = CreateFileW(pipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    DWORD control_error = GetLastError();
    REQUIRE(RevertToSelf());

    CHECK(status.has_value());
    CHECK(control == INVALID_HANDLE_VALUE);
    CHECK(control_error == ERROR_ACCESS_DENIED);
    if (control != INVALID_HANDLE_VALUE) CloseHandle(control);
    CloseHandle(limited);
    CloseHandle(own);
    engine.stop();
}
