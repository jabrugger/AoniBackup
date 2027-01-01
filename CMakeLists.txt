cmake_minimum_required(VERSION 3.25)
project(AoniBackup VERSION 0.2.1 LANGUAGES C CXX)
# Maturity label shown after the version ("-beta", "-rc", empty for a final release).
# installer/AoniBackup.iss repeats the full version.
set(AONI_VERSION_LABEL "-beta")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/W4 /utf-8 /EHsc /permissive-)
    add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()

include(FetchContent)

# 1. SQLite3 amalgamation (Public Domain)
FetchContent_Declare(
    sqlite3_amalg
    URL https://www.sqlite.org/2025/sqlite-amalgamation-3480000.zip
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)

# 2. nlohmann/json (MIT) — header-only JSON
FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG v3.12.0
    GIT_SHALLOW TRUE
)
set(JSON_BuildTests OFF CACHE INTERNAL "")

# 3. doctest (MIT) — lightweight single-header C++ test framework
FetchContent_Declare(
    doctest
    GIT_REPOSITORY https://github.com/doctest/doctest.git
    GIT_TAG v2.4.11
    GIT_SHALLOW TRUE
)
set(DOCTEST_WITH_TESTS OFF CACHE BOOL "" FORCE)
set(DOCTEST_WITH_MAIN_IN_STATIC_LIB OFF CACHE BOOL "" FORCE)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)

FetchContent_MakeAvailable(sqlite3_amalg nlohmann_json doctest)

# Build sqlite3 as a compact static C library with WAL + threadsafe enabled
add_library(sqlite3_static STATIC "${sqlite3_amalg_SOURCE_DIR}/sqlite3.c")
target_include_directories(sqlite3_static PUBLIC "${sqlite3_amalg_SOURCE_DIR}")
target_compile_definitions(sqlite3_static PRIVATE SQLITE_THREADSAFE=1 SQLITE_ENABLE_FTS5=0)
if(MSVC)
    target_compile_options(sqlite3_static PRIVATE /W0)
endif()

# ---- Core library (aoni_core) ----
add_library(aoni_core STATIC
    src/core/crypto.cpp
    src/core/vss.cpp
    src/core/repo.cpp
    src/core/store.cpp
    src/core/preflight.cpp
    src/core/hooks.cpp
    src/core/retention.cpp
    src/core/scheduler.cpp
    src/core/power.cpp
    src/core/runner.cpp
    src/core/webdav.cpp
    src/core/importers.cpp
    src/core/service.cpp
    src/core/notify.cpp
    src/core/dashboard.cpp
    src/core/explorer_tree.cpp
    src/core/monitor.cpp
    src/core/autostart.cpp
    src/core/netshare.cpp
    src/core/destsync.cpp
    src/core/modeswitch.cpp
)
target_include_directories(aoni_core PUBLIC src)
target_link_libraries(aoni_core PUBLIC
    sqlite3_static
    nlohmann_json::nlohmann_json
    bcrypt
    advapi32
    shell32
    ole32
    vssapi
    ws2_32
    crypt32
    winhttp
    mpr
    netapi32
)

# ---- CLI + Benchmark executable (aoni.exe) ----
add_executable(aoni src/cli/main.cpp)
target_link_libraries(aoni PRIVATE aoni_core)

# ---- Native Win32 x64 Desktop GUI (AoniBackup.exe) ----
add_executable(AoniBackup WIN32
    src/gui/main.cpp
    src/gui/dialogs.cpp
    src/gui/monitor.cpp
    src/gui/aoni.rc
    src/gui/AoniBackup.manifest
)
# aoni.rc embeds these as RCDATA, which the resource compiler does not report as dependencies
set_source_files_properties(src/gui/aoni.rc PROPERTIES
    OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/LICENSE;${CMAKE_SOURCE_DIR}/THIRD_PARTY_LICENSES.txt")
# The version shown in the About dialog comes from project(), never typed by hand
target_compile_definitions(AoniBackup PRIVATE AONI_VERSION="${PROJECT_VERSION}${AONI_VERSION_LABEL}")
target_link_libraries(AoniBackup PRIVATE
    aoni_core
    comctl32
    shell32
    ole32
    shlwapi
    gdi32
    gdiplus
    user32
    uxtheme
    dwmapi
)

# ---- Unit & Integration Tests (aoni_tests.exe) ----
add_executable(aoni_tests
    tests/test_main.cpp
    tests/test_crypto_store.cpp
    tests/test_repo.cpp
    tests/test_retention_scheduler.cpp
    tests/test_service_ipc.cpp
    tests/test_importers_notify.cpp
    tests/test_webdav_vss.cpp
    tests/test_dashboard.cpp
    tests/test_explorer_tree.cpp
    tests/test_monitor.cpp
    tests/test_autostart.cpp
    tests/test_modeswitch.cpp
    tests/test_unattended.cpp
)
target_include_directories(aoni_tests PRIVATE tests)
target_compile_definitions(aoni_tests PRIVATE AONI_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(aoni_tests PRIVATE aoni_core doctest::doctest)

# ---- Copy bundled BSD-2-Clause storage engine binary into build dir ----
set(AONI_VENDOR_ENGINE "${CMAKE_SOURCE_DIR}/vendor/bin/restic.exe")
if(EXISTS "${AONI_VENDOR_ENGINE}")
    configure_file("${AONI_VENDOR_ENGINE}" "${CMAKE_BINARY_DIR}/restic.exe" COPYONLY)
endif()
