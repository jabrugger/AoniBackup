#include "test_helpers.hpp"

#include "core/autostart.hpp"
#include "core/crypto.hpp"
#include "core/models.hpp"

#include <windows.h>

#include <string>

TEST_CASE("autostart entry follows the execution mode and turning it off removes both") {
    const std::wstring base =
        L"Software\\AoniBackupTest_" + aoni::utf8_to_wide(aoni::generate_uuid_v4().substr(0, 8));
    aoni::AutostartRoots roots;
    roots.machine_hive = HKEY_CURRENT_USER;
    roots.user_key = base + L"\\user";
    roots.machine_key = base + L"\\machine";

    auto read = [](const std::wstring& key, const wchar_t* name) {
        wchar_t buf[512]{};
        DWORD size = sizeof(buf);
        if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS) {
            return std::wstring();
        }
        return std::wstring(buf);
    };
    const std::wstring exe = L"C:\\x y\\AoniBackup.exe";

    CHECK(!aoni::autostart_enabled(false, roots));
    CHECK(!aoni::autostart_enabled(true, roots));

    REQUIRE(aoni::set_autostart_entry(false, true, exe, roots));
    CHECK(read(roots.user_key, L"AoniBackup") == L"\"" + exe + L"\" --minimized");
    CHECK(aoni::autostart_enabled(false, roots));
    CHECK(aoni::autostart_enabled(true, roots)); // that entry also starts the monitor

    REQUIRE(aoni::set_autostart_entry(true, true, exe, roots));
    CHECK(read(roots.machine_key, L"AoniBackupMonitor") == L"\"" + exe + L"\" --monitor");
    CHECK(read(roots.user_key, L"AoniBackup").empty());
    CHECK(aoni::autostart_enabled(true, roots));
    CHECK(!aoni::autostart_enabled(false, roots));

    REQUIRE(aoni::set_autostart_entry(true, false, exe, roots));
    CHECK(!aoni::autostart_enabled(true, roots));

    REQUIRE(aoni::set_autostart_entry(true, true, exe, roots));
    REQUIRE(aoni::set_autostart_entry(false, true, exe, roots));
    CHECK(read(roots.machine_key, L"AoniBackupMonitor").empty());
    REQUIRE(aoni::set_autostart_entry(false, false, exe, roots));
    CHECK(!aoni::autostart_enabled(false, roots));

    RegDeleteTreeW(HKEY_CURRENT_USER, base.c_str());
}
