#include "test_helpers.hpp"

#include "core/explorer_tree.hpp"
#include "core/models.hpp"

#include <string>
#include <vector>

namespace {
aoni::FileEntry make_entry(const std::string& path, bool is_dir, uint64_t size = 0) {
    aoni::FileEntry fe;
    fe.path = path;
    fe.is_dir = is_dir;
    fe.size = size;
    return fe;
}
} // namespace

TEST_CASE("explorer_tree basename and root drive display formatting") {
    CHECK(aoni::explorer_entry_basename("C") == "C");
    CHECK(aoni::explorer_entry_basename("C/Clarion11/AppBroker/") == "AppBroker");
    CHECK(aoni::explorer_entry_basename("C/Clarion11/AppBroker.exe") == "AppBroker.exe");
    CHECK(aoni::explorer_entry_basename("") == "");

    CHECK(aoni::explorer_entry_display_name(make_entry("C", true), true) == "C:");
    CHECK(aoni::explorer_entry_display_name(make_entry("d", true), true) == "d:");
    CHECK(aoni::explorer_entry_display_name(make_entry("C/a", true), false) == "a");
    CHECK(aoni::explorer_entry_display_name(make_entry("C", false), true) == "C");
    CHECK(aoni::explorer_entry_display_name(make_entry("C/Clarion11/AppBroker", true), false) == "AppBroker");
}

TEST_CASE("explorer_tree sorts directories first and case-insensitively") {
    std::vector<aoni::FileEntry> entries = {
        make_entry("C/zeta.txt", false, 10),
        make_entry("C/beta", true),
        make_entry("C/Alpha.txt", false, 20),
        make_entry("C/alpha", true),
        make_entry("C/readme.md", false, 30),
    };
    aoni::sort_explorer_entries(entries);
    REQUIRE(entries.size() == 5);
    CHECK(entries[0].path == "C/alpha");
    CHECK(entries[1].path == "C/beta");
    CHECK(entries[2].path == "C/Alpha.txt");
    CHECK(entries[3].path == "C/readme.md");
    CHECK(entries[4].path == "C/zeta.txt");
}

TEST_CASE("explorer_tree filter matches case-insensitive substring against path") {
    std::vector<aoni::FileEntry> entries = {
        make_entry("C/Fotos [2024]/verano.jpg", false),
        make_entry("C/Docs/informe.pdf", false),
        make_entry("C/Fotos [2024]/sub", true),
    };
    CHECK(aoni::filter_explorer_entries(entries, "") == std::vector<size_t>{0, 1, 2});
    CHECK(aoni::filter_explorer_entries(entries, "FOTOS") == std::vector<size_t>{0, 2});
    CHECK(aoni::filter_explorer_entries(entries, "INFORME") == std::vector<size_t>{1});
    CHECK(aoni::filter_explorer_entries(entries, "no-match").empty());
}
