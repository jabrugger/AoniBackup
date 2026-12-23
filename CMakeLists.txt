cmake_minimum_required(VERSION 3.25)
project(AoniBackup VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/W4 /utf-8 /EHsc /permissive-)
    add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()

include(FetchContent)

# 1. Zstandard (BSD-3) — fast modern compression
set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(ZSTD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_CONTRIB OFF CACHE BOOL "" FORCE)
set(ZSTD_MULTITHREAD_SUPPORT ON CACHE BOOL "" FORCE)
FetchContent_Declare(
    zstd
    GIT_REPOSITORY https://github.com/facebook/zstd.git
    GIT_TAG v1.5.7
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR build/cmake
)

# 2. BLAKE3 (CC0 / Apache-2.0) — SIMD cryptographic hashing
FetchContent_Declare(
    blake3
    GIT_REPOSITORY https://github.com/BLAKE3-team/BLAKE3.git
    GIT_TAG 1.8.2
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR c
)

# 3. SQLite3 amalgamation (Public Domain)
FetchContent_Declare(
    sqlite3_amalg
    URL https://www.sqlite.org/2025/sqlite-amalgamation-3480000.zip
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)

# 4. nlohmann/json (MIT) — header-only JSON
FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG v3.12.0
    GIT_SHALLOW TRUE
)
set(JSON_BuildTests OFF CACHE INTERNAL "")

FetchContent_MakeAvailable(zstd blake3 sqlite3_amalg nlohmann_json)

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
    src/core/chunker.cpp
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
)
target_include_directories(aoni_core PUBLIC src)
target_link_libraries(aoni_core PUBLIC
    libzstd_static
    blake3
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
)

# ---- CLI + Benchmark executable (aoni.exe) ----
add_executable(aoni src/cli/main.cpp)
target_link_libraries(aoni PRIVATE aoni_core)

# ---- Native Win32 x64 Desktop GUI (AoniBackup.exe) ----
add_executable(AoniBackup WIN32
    src/gui/main.cpp
    src/gui/dialogs.cpp
    src/gui/aoni.rc
    src/gui/AoniBackup.manifest
)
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
add_executable(aoni_tests tests/main.cpp)
target_link_libraries(aoni_tests PRIVATE aoni_core)
