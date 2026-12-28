#include "test_helpers.hpp"

#include "core/crypto.hpp"
#include "core/repo.hpp"
#include "core/vss.hpp"
#include "core/webdav.hpp"

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;

TEST_CASE("vss_mapping_and_fallback") {
    REQUIRE(aoni::extract_local_fixed_volume_root("C:\\Windows") == L"C:\\");
    REQUIRE(aoni::extract_local_fixed_volume_root("c:/Windows/System32") == L"C:\\");
    REQUIRE(aoni::extract_local_fixed_volume_root("\\\\server\\share\\docs").empty());
    REQUIRE(aoni::extract_local_fixed_volume_root("relative\\folder").empty());

    aoni::VssSnapshotSet vss;
    vss.add_mapping_for_test(L"C:\\", L"\\\\?\\GLOBALROOT\\Device\\HarddiskVolumeShadowCopy9");
    REQUIRE(vss.active());
    REQUIRE(vss.volume_count() == 1);

    fs::path shadow = vss.translate_path(fs::path(L"c:/Users/Demo/AppData/file.db"));
    REQUIRE(shadow.wstring() == L"\\\\?\\GLOBALROOT\\Device\\HarddiskVolumeShadowCopy9\\Users\\Demo\\AppData\\file.db");

    fs::path logical = vss.untranslate_path(shadow);
    REQUIRE(logical.wstring() == L"C:\\Users\\Demo\\AppData\\file.db");

    fs::path unc(L"\\\\fileserver\\share\\doc.txt");
    REQUIRE(vss.translate_path(unc) == unc);
    REQUIRE(vss.untranslate_path(unc) == unc);

    fs::path unmapped(L"Z:\\Archive\\data.bin");
    REQUIRE(vss.translate_path(unmapped) == unmapped);

    aoni::VssSnapshotSet vss_unc;
    std::vector<std::string> warnings;
    REQUIRE(!vss_unc.create_for_sources({"\\\\fileserver\\share\\docs"}, warnings));
    REQUIRE(warnings.empty());

    if (!aoni::is_process_elevated()) {
        aoni::VssSnapshotSet vss_local;
        std::vector<std::string> w2;
        REQUIRE(!vss_local.create_for_sources({"C:\\Windows"}, w2));
        REQUIRE(!w2.empty());
    }
}

TEST_CASE("webdav_readonly_mount") {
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

    std::string r_opt = http_request_loopback(port, "OPTIONS /aoni/ HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
    REQUIRE(r_opt.find("200 OK") != std::string::npos);
    REQUIRE(r_opt.find("DAV: 1") != std::string::npos);

    std::string r_pf = http_request_loopback(port, "PROPFIND /aoni/ HTTP/1.1\r\nHost: localhost\r\nDepth: 1\r\nConnection: close\r\n\r\n");
    REQUIRE(r_pf.find("207 Multi-Status") != std::string::npos);
    REQUIRE(r_pf.find("<D:multistatus") != std::string::npos);

    std::string r_get = http_request_loopback(port, "GET /aoni/" + hello_path + " HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
    REQUIRE(r_get.find("200 OK") != std::string::npos);
    auto body_pos = r_get.find("\r\n\r\n");
    REQUIRE(body_pos != std::string::npos);
    REQUIRE(r_get.substr(body_pos + 4) == "Hello WebDAV AoniBackup!");

    std::string r_rng = http_request_loopback(port, "GET /aoni/" + hello_path + " HTTP/1.1\r\nHost: localhost\r\nRange: bytes=0-4\r\nConnection: close\r\n\r\n");
    REQUIRE(r_rng.find("206 Partial Content") != std::string::npos);
    auto rbody = r_rng.find("\r\n\r\n");
    REQUIRE(rbody != std::string::npos);
    REQUIRE(r_rng.substr(rbody + 4) == "Hello");

    std::string r_put = http_request_loopback(port, "PUT /aoni/" + hello_path + " HTTP/1.1\r\nHost: localhost\r\nContent-Length: 3\r\nConnection: close\r\n\r\nabc");
    REQUIRE(r_put.find("403 Forbidden") != std::string::npos);

    std::string r_404 = http_request_loopback(port, "GET /aoni/does-not-exist.txt HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
    REQUIRE(r_404.find("404 Not Found") != std::string::npos);

    mount.stop();
    REQUIRE(!mount.is_running());

    std::error_code ec;
    fs::remove_all(tmp, ec);
}
