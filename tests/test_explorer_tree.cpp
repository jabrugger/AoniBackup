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

TEST_CASE("explorer_tree split layout clamps widths across defaults, drag, and narrow windows") {
    // Responsive defaults on a 1000 px container (split_w = 8 -> avail = 984)
    auto def = aoni::compute_explorer_split_layout(1000, 0, 0, 8);
    CHECK(def.snap_w == 250);
    CHECK(def.prev_w == 333);
    CHECK(def.mid_w == 984 - 250 - 333);
    CHECK(def.snap_w + def.mid_w + def.prev_w + 2 * def.split_w == 1000);

    // Widening preview pane keeps middle tree at least 180 px wide
    auto wide_prev = aoni::compute_explorer_split_layout(1000, 0, 600, 8);
    CHECK(wide_prev.mid_w >= 180);
    CHECK(wide_prev.prev_w == 984 - wide_prev.snap_w - 180);
    CHECK(wide_prev.snap_w + wide_prev.mid_w + wide_prev.prev_w + 2 * wide_prev.split_w == 1000);

    // Shrinking snapshots pane gives more room to preview
    auto small_snap = aoni::compute_explorer_split_layout(1000, 150, 600, 8);
    CHECK(small_snap.snap_w == 150);
    CHECK(small_snap.prev_w == 600);
    CHECK(small_snap.mid_w == 984 - 150 - 600);

    // Very narrow window (480 px) avoids negative widths and does not overflow
    auto narrow = aoni::compute_explorer_split_layout(480, 300, 400, 8);
    CHECK(narrow.snap_w >= 60);
    CHECK(narrow.prev_w >= 80);
    CHECK(narrow.mid_w >= 60);
    CHECK(narrow.snap_w + narrow.mid_w + narrow.prev_w + 2 * narrow.split_w <= 480);
}

TEST_CASE("explorer_tree formats snapshot paths as Windows paths") {
    CHECK(aoni::explorer_entry_windows_path("C") == "C:\\");
    CHECK(aoni::explorer_entry_windows_path("C/Clarion11/AppBroker.exe") == "C:\\Clarion11\\AppBroker.exe");
    CHECK(aoni::explorer_entry_windows_path("/D/Fotos [2024]/a.jpg") == "D:\\Fotos [2024]\\a.jpg");
    CHECK(aoni::explorer_entry_windows_path("relativo/archivo.txt") == "relativo\\archivo.txt");
    CHECK(aoni::explorer_entry_windows_path("").empty());
}
