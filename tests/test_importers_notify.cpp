#include "test_helpers.hpp"

#include "core/crypto.hpp"
#include "core/hooks.hpp"
#include "core/importers.hpp"
#include "core/models.hpp"
#include "core/notify.hpp"
#include "core/preflight.hpp"
#include "core/store.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

TEST_CASE("preflight_and_hooks") {
    auto tmp = make_temp_dir("pre");
    std::string p = aoni::wide_to_utf8(tmp.wstring());

    CHECK_THROWS((void)aoni::check_destination(p, std::nullopt, true));

    auto ok = aoni::check_destination(p, 1024, false);
    REQUIRE(ok.reachable);
    REQUIRE(ok.writable);
    REQUIRE(!ok.repo_initialized);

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
}

TEST_CASE("importers") {
    const auto& reg = aoni::ImporterRegistry::default_registry();
    REQUIRE(reg.providers().size() >= 3);

    // 1. Cobian Reflector XML .lst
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
        REQUIRE(t1.task.schedule.hour == 19);
        REQUIRE(t1.task.schedule.minute == 30);
        REQUIRE(t1.task.schedule.days == (std::vector<int>{1, 3, 5}));
        REQUIRE(t1.task.pre_hooks.size() == 1);
        REQUIRE(t1.task.pre_hooks[0].command == "cmd.exe");
        REQUIRE(t1.warnings.size() == 2);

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
        REQUIRE(t.task.excludes.size() == 1);
        REQUIRE(t.task.excludes[0] == "*.log");
        REQUIRE(t.task.schedule.kind == aoni::ScheduleKind::Daily);
        REQUIRE(t.task.schedule.hour == 8);
        REQUIRE(t.task.schedule.minute == 15);
        REQUIRE(t.task.pre_hooks.size() == 1);
        REQUIRE(t.task.pre_hooks[0].command == "powershell.exe");
        REQUIRE(!t.warnings.empty());

        std::error_code ec;
        fs::remove_all(tmp, ec);
    }

    // 3. KLS Backup XML .bkp profile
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
        REQUIRE(!t.warnings.empty());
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

        (void)reg.discover_default_sources();
        std::error_code ec;
        fs::remove_all(tmp, ec);
    }
}

TEST_CASE("notifications_and_webhook") {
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

        INFO("webhook error: " << res.error << " status=" << res.http_status);
        REQUIRE(res.ok);
        REQUIRE(res.http_status == 200);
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
}

TEST_CASE("import cobian reflector section-graph lst format") {
    const std::string lst = R"LST(<§- 19548f3f-2611-470d-a213-a68ab5428482 -§>
§DuplicatedKeys:True
§CaseSensitive:False
§PairSeparator:=
BackupTask={ *§* 23c9f89f-060e-445e-b67e-7b06accb90b1 *§* }
BackupTask={ *§* d317ccdd-6b38-4c87-a497-4658a4eebfd2 *§* }
BackupTask={ *§* a51a8d00-91b0-4d9d-a8cc-aa3ddfa5bda8 *§* }
<§§- 19548f3f-2611-470d-a213-a68ab5428482 -§§>

<§- 23c9f89f-060e-445e-b67e-7b06accb90b1 -§>
§DuplicatedKeys:True
§CaseSensitive:False
§PairSeparator:=
TaskId=43268eeb-5117-4f98-866a-cc2737bbc1e1
TaskName=Clarion
TaskEnabled=True
TaskUseVolumeShadowCopies=True
TaskSource={ *§* da3f0203-c11f-468e-b19d-d7f7070171f6 *§* }
TaskSource={ *§* fb66a649-976b-410c-816a-eaa553dcdcd0 *§* }
TaskDestination={ *§* 1bdf77b8-6db1-4128-9682-f04df19d418d *§* }
TaskDestination={ *§* 7c5ba47a-21fd-44db-9984-cedc431a7ae5 *§* }
TaskSchedule={ *§* 20f48f62-4256-4d72-a879-cc9d2ff9a2da *§* }
TaskPreBackupEvents={ *§* 77dd3235-733d-4e45-b01c-7ba57b0ca8c3 *§* }
TaskPostBackupEvents={ *§* 7c75ea82-99e1-4fc7-8943-5cd6f2b0a8cf *§* }
TaskCancelIfPreEventFails=False
TaskDoNotExecutePostEventsIfError=True
<§§- 23c9f89f-060e-445e-b67e-7b06accb90b1 -§§>

<§- da3f0203-c11f-468e-b19d-d7f7070171f6 -§>
§PairSeparator:=
SDKind=1
SDPath=C:\Clarion11
<§§- da3f0203-c11f-468e-b19d-d7f7070171f6 -§§>

<§- fb66a649-976b-410c-816a-eaa553dcdcd0 -§>
§PairSeparator:=
SDKind=1
SDPath=C:\Users\demo\SoftVelocity
<§§- fb66a649-976b-410c-816a-eaa553dcdcd0 -§§>

<§- 1bdf77b8-6db1-4128-9682-f04df19d418d -§>
§PairSeparator:=
SDKind=1
SDPath=P:\Backups
<§§- 1bdf77b8-6db1-4128-9682-f04df19d418d -§§>

<§- 7c5ba47a-21fd-44db-9984-cedc431a7ae5 -§>
§PairSeparator:=
SDKind=1
SDPath=\\server5\backup
<§§- 7c5ba47a-21fd-44db-9984-cedc431a7ae5 -§§>

<§- 20f48f62-4256-4d72-a879-cc9d2ff9a2da -§>
§PairSeparator:=
SchSchedule=1
SchDateAndTime=2026-11-19 18:00:00:
SchTimer=0
<§§- 20f48f62-4256-4d72-a879-cc9d2ff9a2da -§§>

<§- 77dd3235-733d-4e45-b01c-7ba57b0ca8c3 -§>
§PairSeparator:=
BEEventType=2
BEArgument=
BEParameter1=C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe
BEParameter2=-NoProfile -File "C:\Tools\Prep.ps1" -TaskId 123
BEParameter3=
<§§- 77dd3235-733d-4e45-b01c-7ba57b0ca8c3 -§§>

<§- 7c75ea82-99e1-4fc7-8943-5cd6f2b0a8cf -§>
§PairSeparator:=
BEEventType=2
BEArgument=
BEParameter1=C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe
BEParameter2=-NoProfile -File "C:\Tools\Done.ps1" -TaskId 123
BEParameter3=
<§§- 7c75ea82-99e1-4fc7-8943-5cd6f2b0a8cf -§§>

<§- d317ccdd-6b38-4c87-a497-4658a4eebfd2 -§>
§PairSeparator:=
TaskName=AppData
TaskEnabled=True
TaskUseVolumeShadowCopies=True
TaskSource={ *§* cf44c4a4-2269-4bcd-8718-64c88bab78f1 *§* }
TaskDestination={ *§* a0705afa-b0fd-4434-ad01-1ba5e715e164 *§* }
TaskSchedule={ *§* 84786bcb-1b31-456e-bda1-fa25484e0749 *§* }
TaskExcludeFilters={ *§* fb60f7f1-3e57-4432-be61-b52b4033b46b *§* }
TaskExcludeFilters={ *§* e14ca0c4-40db-45b5-a2a8-c7d6f5e410f2 *§* }
<§§- d317ccdd-6b38-4c87-a497-4658a4eebfd2 -§§>

<§- cf44c4a4-2269-4bcd-8718-64c88bab78f1 -§>
§PairSeparator:=
SDKind=1
SDPath=C:\Users\demo\AppData
<§§- cf44c4a4-2269-4bcd-8718-64c88bab78f1 -§§>

<§- a0705afa-b0fd-4434-ad01-1ba5e715e164 -§>
§PairSeparator:=
SDKind=1
SDPath=P:\Backups
<§§- a0705afa-b0fd-4434-ad01-1ba5e715e164 -§§>

<§- 84786bcb-1b31-456e-bda1-fa25484e0749 -§>
§PairSeparator:=
SchSchedule=2
SchDateAndTime=2026-12-02 20:00:00:
SchDaysOfWeek=6
SchTimer=0
<§§- 84786bcb-1b31-456e-bda1-fa25484e0749 -§§>

<§- fb60f7f1-3e57-4432-be61-b52b4033b46b -§>
§PairSeparator:=
FOFilterKind=2
FOMask=C:\Users\demo\AppData\Local\Temp
<§§- fb60f7f1-3e57-4432-be61-b52b4033b46b -§§>

<§- e14ca0c4-40db-45b5-a2a8-c7d6f5e410f2 -§>
§PairSeparator:=
FOFilterKind=2
FOMask=C:\Users\demo\AppData\Roaming\SoftVelocity
<§§- e14ca0c4-40db-45b5-a2a8-c7d6f5e410f2 -§§>

<§- a51a8d00-91b0-4d9d-a8cc-aa3ddfa5bda8 -§>
§PairSeparator:=
TaskName=MariaDB
TaskEnabled=True
TaskUseVolumeShadowCopies=False
TaskSource={ *§* 969d5725-8c58-4a98-9b2a-09f9f2443a1c *§* }
TaskDestination={ *§* d24c9a2c-903a-440c-bfef-de7e47a033d3 *§* }
TaskSchedule={ *§* 5a5d6c26-1a4a-4ab0-a758-0abe4c42de91 *§* }
<§§- a51a8d00-91b0-4d9d-a8cc-aa3ddfa5bda8 -§§>

<§- 969d5725-8c58-4a98-9b2a-09f9f2443a1c -§>
§PairSeparator:=
SDKind=3
SDPath=
SDSftp={ *§* 763f3f01-6e07-470d-80fc-f803887a2972 *§* }
<§§- 969d5725-8c58-4a98-9b2a-09f9f2443a1c -§§>

<§- 763f3f01-6e07-470d-80fc-f803887a2972 -§>
§PairSeparator:=
SftpHost=192.168.1.7
SftpInitialDirectory=/MariaDB
<§§- 763f3f01-6e07-470d-80fc-f803887a2972 -§§>

<§- d24c9a2c-903a-440c-bfef-de7e47a033d3 -§>
§PairSeparator:=
SDKind=1
SDPath=P:\Backups
<§§- d24c9a2c-903a-440c-bfef-de7e47a033d3 -§§>

<§- 5a5d6c26-1a4a-4ab0-a758-0abe4c42de91 -§>
§PairSeparator:=
SchSchedule=1
SchDateAndTime=2026-12-17 03:00:44:796
SchTimer=0
<§§- 5a5d6c26-1a4a-4ab0-a758-0abe4c42de91 -§§>
)LST";

    auto res = aoni::ImporterRegistry::default_registry().import_text(lst, "MainList.lst");
    REQUIRE(res.provider_id == "cobian");
    REQUIRE(res.provider_name == "Cobian Reflector");
    REQUIRE(res.tasks.size() == 3);

    // Task 0: Clarion
    const auto& t0 = res.tasks[0];
    CHECK(t0.task.name == "Clarion");
    CHECK(t0.task.enabled == true);
    CHECK(t0.task.use_vss == true);
    REQUIRE(t0.task.sources.size() == 2);
    CHECK(t0.task.sources[0] == "C:\\Clarion11");
    CHECK(t0.task.sources[1] == "C:\\Users\\demo\\SoftVelocity");
    REQUIRE(t0.original_destinations.size() == 2);
    CHECK(t0.original_destinations[0] == "P:\\Backups");
    CHECK(t0.original_destinations[1] == "\\\\server5\\backup");
    CHECK(t0.task.schedule.kind == aoni::ScheduleKind::Daily);
    CHECK(t0.task.schedule.hour == 18);
    CHECK(t0.task.schedule.minute == 0);
    REQUIRE(t0.task.pre_hooks.size() == 1);
    CHECK(t0.task.pre_hooks[0].cancel_on_error == false);
    CHECK(t0.task.pre_hooks[0].command == "C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe");
    CHECK(t0.task.pre_hooks[0].args.size() >= 4);
    REQUIRE(t0.task.post_hooks.size() == 1);
    CHECK(t0.task.post_hooks[0].skip_on_error == true);

    // Task 1: AppData
    const auto& t1 = res.tasks[1];
    CHECK(t1.task.name == "AppData");
    CHECK(t1.task.use_vss == true);
    CHECK(t1.task.schedule.kind == aoni::ScheduleKind::Weekly);
    CHECK(t1.task.schedule.hour == 20);
    CHECK(t1.task.schedule.minute == 0);
    CHECK(t1.task.schedule.days == std::vector<int>{6});
    REQUIRE(t1.task.excludes.size() == 2);
    CHECK(t1.task.excludes[0] == "C:\\Users\\demo\\AppData\\Local\\Temp");
    CHECK(t1.task.excludes[1] == "C:\\Users\\demo\\AppData\\Roaming\\SoftVelocity");

    // Task 2: MariaDB (SFTP source)
    const auto& t2 = res.tasks[2];
    CHECK(t2.task.name == "MariaDB");
    CHECK(t2.task.use_vss == false);
    CHECK(t2.task.sources == std::vector<std::string>{"sftp://192.168.1.7/MariaDB"});
    CHECK_FALSE(t2.task.enabled);
    CHECK(t2.task.schedule.kind == aoni::ScheduleKind::Daily);
    CHECK(t2.task.schedule.hour == 3);
    CHECK(t2.task.schedule.minute == 0);
    bool saw_sftp_warn = false;
    for (const auto& w : t2.warnings) {
        if (w.find("sftp://192.168.1.7/MariaDB") != std::string::npos) saw_sftp_warn = true;
    }
    CHECK(saw_sftp_warn);
}
