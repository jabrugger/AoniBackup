#include "core/destsync.hpp"
#include "core/netshare.hpp"
#include "core/autostart.hpp"
#include "core/crypto.hpp"
#include "core/dashboard.hpp"
#include "core/explorer_tree.hpp"
#include "core/importers.hpp"
#include "core/models.hpp"
#include "core/modeswitch.hpp"
#include "core/notify.hpp"
#include "core/repo.hpp"
#include "core/runner.hpp"
#include "core/scheduler.hpp"
#include "core/service.hpp"
#include "core/store.hpp"
#include "core/vss.hpp"
#include "core/webdav.hpp"
#include "gui/monitor.hpp"
#include "gui/dashboard.hpp"
#include "gui/dialogs.hpp"
#include "gui/icons.hpp"
#include "gui/resource.h"
#include "gui/theme.hpp"

#include <windows.h>
#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr int ID_BTN_DEST_NET = 1408;
constexpr UINT WM_APP_TRAY = WM_APP + 1;
constexpr UINT WM_APP_UI_CALLBACK = WM_APP + 2;

enum class ViewMode {
    Dashboard = 0,
    Explorer = 1,
    Destinations = 2,
};

using TaskFilter = aoni::TaskFilter;

enum ControlIds : int {
    // Top dark header bar
    ID_BTN_SERVICE = 1012,
    ID_BTN_AUTOSTART = 1009,
    ID_BTN_THEME = 1010,
    ID_BTN_OPTIONS = 1014,

    // Left dark sidebar navigation
    ID_BTN_NAV_DASH = 1020,
    ID_BTN_FLT_ALL = 1021,
    ID_BTN_FLT_ISSUES = 1022,
    ID_BTN_FLT_STALE = 1023,
    ID_BTN_FLT_SCHED = 1024,
    ID_BTN_NAV_EXPLORER = 1006,
    ID_BTN_NAV_DESTS = 1007,
    ID_BTN_RUN_IMPORT = 1011,
    ID_BTN_RUN_EXPORT = 1008,
    ID_BTN_NOTIFICATIONS = 1013,

    // Dashboard action bar
    ID_BTN_TASK_NEW = 1001,
    ID_BTN_TASK_RUN = 1002,
    ID_BTN_TASK_CANCEL = 1003,
    ID_BTN_TASK_EDIT = 1004,
    ID_BTN_TASK_DUP = 1032,
    ID_BTN_TASK_DEL = 1005,
    ID_EDIT_TASK_SEARCH = 1030,
    ID_BTN_RESET_FILTER = 1031,

    // Dashboard task table + lower detail/runs/logs split pane
    ID_LV_TASKS = 1101,
    ID_EDIT_TASK_DETAIL = 1201,
    ID_LV_RUNS = 1202,
    ID_EDIT_RUN_LOGS = 1203,
    ID_BTN_SAVE_LOG = 1204,

    // Explorer view
    ID_CB_EXP_REPO = 1301,
    ID_BTN_EXP_REFRESH = 1302,
    ID_BTN_EXP_NEWREPO = 1303,
    ID_BTN_EXP_DIFF = 1312,
    ID_BTN_EXP_MOUNT = 1311,
    ID_BTN_EXP_OPEN = 1304,
    ID_BTN_EXP_RESTORE_SEL = 1305,
    ID_BTN_EXP_RESTORE_ALL = 1306,
    ID_LV_EXP_SNAPS = 1307,
    ID_EDIT_EXP_SEARCH = 1308,
    ID_LV_EXP_FILES = 1309,
    ID_TV_EXP_TREE = 1313,
    ID_EDIT_EXP_PREVIEW = 1310,

    // Destinations view
    ID_BTN_DEST_NEW = 1401,
    ID_BTN_DEST_CHECK = 1402,
    ID_BTN_DEST_CHECK_SAMPLE = 1405,
    ID_BTN_DEST_COMPACT = 1406,
    ID_BTN_DEST_DEL = 1403,
    ID_BTN_DEST_KEY = 1407,
    ID_LV_DESTS = 1404,

    // Tray menu
    ID_TRAY_SHOW = 2001,
    ID_TRAY_QUIT = 2002,
    ID_TRAY_ABOUT = 2003,

    // Service popup menu
    ID_SVC_INSTALL = 2101,
    ID_SVC_START = 2102,
    ID_SVC_STOP = 2103,
    ID_SVC_UNINSTALL = 2104,
};

std::string fmt_bytes(uint64_t b) {
    static constexpr const char* U[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    double v = static_cast<double>(b);
    int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; ++i; }
    std::ostringstream os;
    os << std::fixed << std::setprecision(i == 0 ? 0 : 2) << v << " " << U[i];
    return os.str();
}

std::string fmt_ms(double ms) {
    std::ostringstream os;
    if (ms < 1000.0) {
        os << std::fixed << std::setprecision(0) << ms << " ms";
    } else {
        os << std::fixed << std::setprecision(2) << (ms / 1000.0) << " s";
    }
    return os.str();
}

std::string to_lower_str(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string describe_schedule(const aoni::ScheduleConfig& s) {
    auto pad2 = [](int v) {
        std::ostringstream os;
        os << std::setw(2) << std::setfill('0') << v;
        return os.str();
    };
    switch (s.kind) {
        case aoni::ScheduleKind::Daily:
            return "Diario " + pad2(s.hour) + ":" + pad2(s.minute);
        case aoni::ScheduleKind::Weekly:
            return "Semanal (Lu-Vi) " + pad2(s.hour) + ":" + pad2(s.minute);
        case aoni::ScheduleKind::Interval:
            return "Cada " + std::to_string(s.interval_minutes) + " min";
        default:
            return "Manual";
    }
}

void post_ui(HWND hwnd, std::function<void()> fn) {
    auto* heap_fn = new std::function<void()>(std::move(fn));
    if (!PostMessageW(hwnd, WM_APP_UI_CALLBACK, 0, reinterpret_cast<LPARAM>(heap_fn))) {
        delete heap_fn;
    }
}

void lv_add_col(HWND lv, int idx, const wchar_t* title, int width) {
    LVCOLUMNW c{};
    c.mask = LVCF_TEXT | LVCF_WIDTH;
    c.pszText = const_cast<wchar_t*>(title);
    c.cx = width;
    ListView_InsertColumn(lv, idx, &c);
}

void lv_set_row(HWND lv, int row, const std::vector<std::wstring>& cols) {
    if (cols.empty()) return;
    LVITEMW item{};
    item.mask = LVIF_TEXT;
    item.iItem = row;
    item.pszText = const_cast<wchar_t*>(cols[0].c_str());
    ListView_InsertItem(lv, &item);
    for (size_t i = 1; i < cols.size(); ++i) {
        ListView_SetItemText(lv, row, static_cast<int>(i), const_cast<wchar_t*>(cols[i].c_str()));
    }
}

struct TaskRowView {
    size_t task_index = 0;
    std::string task_id;
    std::string name;
    std::string sources_summary;
    std::string size_label;
    std::vector<aoni::gui::RunSlotState> history_slots; // oldest -> newest (14 slots)
    std::string status_label;
    int errors_count = 0;
    std::string last_ok_label;
    int64_t last_ok_unix = 0;
    COLORREF strip_color = RGB(197, 203, 211);
    bool has_issue = false;
    bool is_stale_48h = true;
};

struct MainApp {
    HWND hwnd = nullptr;
    HFONT font_ui = nullptr;
    HFONT font_bold = nullptr;
    HFONT font_brand = nullptr;
    HFONT font_mono = nullptr;
    HFONT font_tb = nullptr;
    HFONT font_tb_bold = nullptr;
    HWND tooltip_hwnd = nullptr;
    HICON icon_app = nullptr;
    HICON icon_small = nullptr;

    bool dark_mode = false;
    aoni::gui::UiPalette pal = aoni::gui::make_palette(false);
    HBRUSH br_bg = nullptr;
    HBRUSH br_bar = nullptr;
    HBRUSH br_topbar = nullptr;
    HBRUSH br_surface = nullptr;

    NOTIFYICONDATAW nid{};
    bool tray_added = false;
    bool allow_exit = false;
    std::atomic<int> busy_operations{0};
    std::atomic<bool> stop_scheduler{false};
    std::thread scheduler_thread;

    // Layout constants (main shell)
    static constexpr int TOPBAR_H = 46;
    static constexpr int SIDEBAR_W = 204;
    static constexpr int STATUS_H = 30;
    static constexpr int KPI_H = 158;
    static constexpr int TOOLBAR_H = 54;

    RECT dash_tb_rc{};
    RECT exp_tb_rc{};
    RECT dest_tb_rc{};
    int dash_tb_div_x = 0;
    int exp_tb_div_x = 0;
    int dest_tb_divs[3]{};
    int dash_lower_y = 0;
    int dash_left_col_w = 0;
    int dash_right_col_x = 0;

    // Top dark header controls
    HWND btn_service = nullptr;
    HWND btn_options = nullptr;
    bool autostart_enabled = false;
    bool service_running_cached = false;
    uint64_t last_svc_seq = 0;

    // Left dark sidebar controls
    HWND btn_nav_dash = nullptr;
    HWND btn_flt_all = nullptr;
    HWND btn_flt_issues = nullptr;
    HWND btn_flt_stale = nullptr;
    HWND btn_flt_sched = nullptr;
    HWND btn_nav_explorer = nullptr;
    HWND btn_nav_dests = nullptr;
    HWND btn_run_import = nullptr;
    HWND btn_run_export = nullptr;
    HWND btn_notifications = nullptr;

    // Bottom status bar
    HWND status_bar = nullptr;
    HWND status_counters = nullptr;
    HWND progress_bar = nullptr;

    // Dashboard action bar
    HWND btn_task_new = nullptr, btn_task_run = nullptr, btn_task_cancel = nullptr;
    HWND btn_task_edit = nullptr, btn_task_dup = nullptr, btn_task_del = nullptr;
    HWND edit_task_search = nullptr, btn_reset_filter = nullptr;

    // Dashboard task table + lower detail/runs/logs split pane
    HWND lv_tasks = nullptr;
    HWND edit_task_detail = nullptr;
    HWND lv_runs = nullptr;
    HWND edit_run_logs = nullptr;
    HWND btn_save_log = nullptr;

    // Explorer view
    HWND cb_exp_repo = nullptr, btn_exp_refresh = nullptr, btn_exp_newrepo = nullptr;
    HWND btn_exp_diff = nullptr, btn_exp_mount = nullptr, btn_exp_open = nullptr, btn_exp_restore_sel = nullptr, btn_exp_restore_all = nullptr;
    HWND lv_exp_snaps = nullptr, edit_exp_search = nullptr, lv_exp_files = nullptr, tv_exp_tree = nullptr, edit_exp_preview = nullptr;
    HIMAGELIST exp_tree_icons = nullptr;
    HIMAGELIST lv_row_28 = nullptr;
    HIMAGELIST lv_row_24 = nullptr;
    std::unique_ptr<aoni::WebDavMount> webdav_mount;

    // Destinations view
    HWND btn_dest_new = nullptr, btn_dest_check = nullptr, btn_dest_check_sample = nullptr, btn_dest_compact = nullptr, btn_dest_del = nullptr;
    HWND btn_dest_key = nullptr;
    HWND btn_dest_net = nullptr;
    HWND lv_dests = nullptr;

    ViewMode view_mode = ViewMode::Dashboard;
    TaskFilter task_filter = TaskFilter::All;
    bool suppress_task_sel = false;

    // App data
    std::vector<aoni::RepositoryConfig> repos;
    std::vector<aoni::TaskConfig> tasks;
    std::vector<aoni::TaskRunRecord> runs;
    std::vector<aoni::TaskRowModel> all_row_models;
    std::vector<TaskRowView> all_row_views;
    std::vector<size_t> visible_row_indices;
    aoni::gui::DashboardMetrics dash_metrics;
    std::string selected_task_id;
    std::vector<size_t> task_runs_idx;

    std::mutex active_mu;
    std::unordered_set<std::string> active_task_ids;
    std::atomic<bool> cancel_active_backup{false};
    std::string last_problem;
    std::mutex backup_serial_mu;

    // Cached repo handles for instant Explorer clicks
    std::mutex repo_cache_mu;
    std::unordered_map<std::string, std::shared_ptr<aoni::AoniRepo>> repo_cache;

    // Explorer view state
    std::string exp_repo_id;
    std::vector<aoni::SnapshotSummary> exp_snaps;
    struct ExpTreeNode {
        aoni::FileEntry entry;
        bool loaded = false;
        bool loading = false;
        bool is_root = false;
        HTREEITEM hitem = nullptr;
    };

    std::string exp_snap_id;
    std::vector<aoni::FileEntry> exp_files;
    std::vector<size_t> exp_filtered;
    std::vector<std::unique_ptr<ExpTreeNode>> exp_tree_nodes;
    std::unordered_map<std::string, std::vector<aoni::FileEntry>> exp_dir_cache;
    bool exp_search_mode = false;
    bool exp_full_loaded = false;
    bool exp_full_loading = false;
    uint64_t exp_repo_gen = 0;
    uint64_t exp_snap_gen = 0;
    bool suppress_exp_snap_sel = false;
    std::wstring exp_cache_text;
    int exp_snap_w_pref = 0;
    int exp_prev_w_pref = 0;
    int exp_cur_snap_w = 0;
    int exp_cur_prev_w = 0;
    int exp_area_x = 0, exp_area_y = 0, exp_area_w = 0, exp_area_h = 0;
    RECT exp_split1_rc{};
    RECT exp_split2_rc{};
    int exp_drag_split = 0;   // 0 = none, 1 = snaps|tree, 2 = tree|preview
    int exp_hover_split = 0;
    int exp_drag_start_x = 0;
    int exp_drag_orig_w = 0;

    void set_status(const std::string& msg) {
        std::wstring w = L"  " + aoni::utf8_to_wide(msg);
        SetWindowTextW(status_bar, w.c_str());
    }

    void show_desktop_notification(const std::string& title, const std::string& body, aoni::RunStatus status) {
        if (!tray_added) return;
        try {
            aoni::Store store(aoni::Store::default_db_path());
            auto cfg = aoni::load_notification_config(store);
            if (!cfg.desktop_toast || !aoni::should_notify(cfg.level, status)) return;
        } catch (...) {
            return;
        }
        NOTIFYICONDATAW info = nid;
        info.uFlags = NIF_INFO;
        std::wstring wt = aoni::utf8_to_wide(title);
        std::wstring wb = aoni::utf8_to_wide(body);
        wcsncpy_s(info.szInfoTitle, wt.c_str(), _TRUNCATE);
        wcsncpy_s(info.szInfo, wb.c_str(), _TRUNCATE);
        if (status == aoni::RunStatus::Failed) info.dwInfoFlags = NIIF_ERROR;
        else if (status == aoni::RunStatus::Partial) info.dwInfoFlags = NIIF_WARNING;
        else info.dwInfoFlags = NIIF_INFO;
        Shell_NotifyIconW(NIM_MODIFY, &info);
    }

    const aoni::TaskConfig* find_selected_task() const {
        for (const auto& t : tasks) {
            if (t.id == selected_task_id) return &t;
        }
        return nullptr;
    }

    std::shared_ptr<aoni::AoniRepo> get_or_open_repo_cached(const std::string& repo_id, bool force_reopen = false) {
        std::lock_guard<std::mutex> lk(repo_cache_mu);
        if (force_reopen) repo_cache.erase(repo_id);
        auto it = repo_cache.find(repo_id);
        if (it != repo_cache.end()) return it->second;

        aoni::Store store(aoni::Store::default_db_path());
        auto rcfg = store.get_repository(repo_id);
        if (!rcfg) throw std::runtime_error("Destino no encontrado");
        auto creds = aoni::create_default_credential_store();
        std::shared_ptr<aoni::AoniRepo> opened = aoni::open_repo_for_config(*rcfg, *creds);
        repo_cache[repo_id] = opened;
        return opened;
    }

    void reload_db() {
        try {
            aoni::Store store(aoni::Store::default_db_path());
            repos = store.list_repositories();
            tasks = store.list_tasks();
            runs = store.list_runs("", 300);
        } catch (const std::exception& ex) {
            set_status(std::string("Error SQLite: ") + ex.what());
        }
        if (selected_task_id.empty() && !tasks.empty()) {
            selected_task_id = tasks.front().id;
        } else if (!find_selected_task()) {
            selected_task_id = tasks.empty() ? "" : tasks.front().id;
        }
        refresh_tasks_lv();
        refresh_task_detail_pane();
        refresh_dests_lv();
        refresh_explorer_combo();
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void recompute_dashboard_metrics() {
        aoni::DashboardState state;
        {
            std::lock_guard<std::mutex> lk(active_mu);
            state = aoni::compute_dashboard_state(tasks, runs, active_task_ids, aoni::now_unix_secs(), 14);
        }

        dash_metrics = state.metrics;
        all_row_models = std::move(state.rows);
        all_row_views.clear();
        all_row_views.reserve(all_row_models.size());

        for (const auto& rm : all_row_models) {
            TaskRowView rv;
            rv.task_index = rm.task_index;
            rv.task_id = rm.task_id;
            rv.name = rm.name;
            rv.sources_summary = rm.sources_summary;
            rv.size_label = rm.has_sizes ? fmt_bytes(rm.selected_bytes) : "—";
            rv.history_slots = rm.history_slots;
            rv.errors_count = rm.errors_count;
            rv.last_ok_unix = rm.last_ok_unix;
            rv.last_ok_label = (rm.last_ok_unix > 0) ? aoni::format_unix_local(rm.last_ok_unix) : "—";
            rv.has_issue = rm.has_issue;
            rv.is_stale_48h = rm.is_stale_48h;

            if (rm.is_running) {
                rv.status_label = "Respaldando...";
                rv.strip_color = pal.chart_yellow;
            } else if (rm.has_runs) {
                rv.status_label = aoni::run_status_str(rm.latest_status);
                if (rm.latest_status == aoni::RunStatus::Success) {
                    rv.strip_color = pal.chart_green;
                } else if (rm.latest_status == aoni::RunStatus::Partial) {
                    rv.strip_color = pal.chart_amber;
                } else if (rm.latest_status == aoni::RunStatus::Failed) {
                    rv.strip_color = pal.chart_red;
                } else {
                    rv.strip_color = pal.chart_gray;
                }
            } else {
                rv.status_label = rm.enabled ? "Sin ejecutar" : "Pausada";
                rv.strip_color = pal.chart_gray;
            }

            all_row_views.push_back(std::move(rv));
        }
    }

    void refresh_tasks_lv() {
        recompute_dashboard_metrics();

        int qlen = edit_task_search ? GetWindowTextLengthW(edit_task_search) : 0;
        std::wstring wq(static_cast<size_t>(std::max(0, qlen)), L'\0');
        if (qlen > 0) GetWindowTextW(edit_task_search, wq.data(), qlen + 1);
        visible_row_indices = aoni::filter_task_rows(all_row_models, task_filter, aoni::wide_to_utf8(wq));

        suppress_task_sel = true;
        ListView_DeleteAllItems(lv_tasks);
        int sel_row = -1;
        for (size_t row = 0; row < visible_row_indices.size(); ++row) {
            const auto& rv = all_row_views[visible_row_indices[row]];
            lv_set_row(lv_tasks, static_cast<int>(row), {
                aoni::utf8_to_wide("  " + rv.name),
                aoni::utf8_to_wide(rv.sources_summary),
                aoni::utf8_to_wide(rv.size_label),
                L"", // drawn as sparkline bar in NM_CUSTOMDRAW
                aoni::utf8_to_wide(rv.status_label),
                std::to_wstring(rv.errors_count),
                aoni::utf8_to_wide(rv.last_ok_label),
            });
            if (rv.task_id == selected_task_id) sel_row = static_cast<int>(row);
        }
        if (sel_row >= 0) {
            ListView_SetItemState(lv_tasks, sel_row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        }
        suppress_task_sel = false;

        bool has_sel = (find_selected_task() != nullptr);
        EnableWindow(btn_task_run, has_sel ? TRUE : FALSE);
        EnableWindow(btn_task_edit, has_sel ? TRUE : FALSE);
        EnableWindow(btn_task_dup, has_sel ? TRUE : FALSE);
        EnableWindow(btn_task_del, has_sel ? TRUE : FALSE);
        if (status_counters) {
            std::wstring cnt = L"Tareas: " + std::to_wstring(dash_metrics.total_tasks) +
                               L"  ·  En curso: " + std::to_wstring(dash_metrics.count_running);
            SetWindowTextW(status_counters, cnt.c_str());
        }
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void show_run_logs(const aoni::TaskRunRecord& r) {
        std::ostringstream os;
        os << "Ejecución: " << aoni::format_unix_local(r.started_unix)
           << " · Estado: " << aoni::run_status_str(r.status) << "\r\n";
        for (const auto& d : r.destination_results) {
            os << "  * " << d.repository_name << ": " << aoni::run_status_str(d.status);
            if (d.error_message) {
                os << " — " << *d.error_message;
            } else {
                os << " (nuevos=" << d.files_new << ", modif=" << d.files_changed
                   << ", sin cambios=" << d.files_unmodified
                   << ", escrito=" << fmt_bytes(d.data_added_packed_bytes)
                   << ", " << fmt_ms(static_cast<double>(d.duration_ms)) << ")";
            }
            os << "\r\n";
        }
        os << "------------------------------------------------------------------------\r\n";
        try {
            aoni::Store store(aoni::Store::default_db_path());
            for (const auto& l : store.list_logs(r.id)) {
                os << "[" << l.timestamp << "] " << l.level << "  " << l.message << "\r\n";
            }
        } catch (...) {}
        SetWindowTextW(edit_run_logs, aoni::utf8_to_wide(os.str()).c_str());
    }

    void refresh_task_detail_pane() {
        const auto* t = find_selected_task();
        ListView_DeleteAllItems(lv_runs);
        task_runs_idx.clear();

        if (!t) {
            SetWindowTextW(
                edit_task_detail,
                L"Todavía no hay tareas seleccionadas.\r\n\r\n"
                L"Hacé clic en \"+ Nueva\" para crear tu primera tarea o en \"Importar tareas...\" para migrar desde Cobian o KLS.");
            SetWindowTextW(edit_run_logs, L"");
            return;
        }

        std::unordered_map<std::string, std::string> rmap;
        for (const auto& r : repos) rmap[r.id] = r.name + " (" + r.path + ")";

        std::ostringstream os;
        os << "Tarea: " << t->name << (t->enabled ? "  [Activa]" : "  [Pausada]")
           << "   ·   " << describe_schedule(t->schedule)
           << "   ·   VSS: " << (t->use_vss ? "Sí" : "No") << "\r\n";
        os << "Retención: " << t->retention.daily_min_days << " días + "
           << t->retention.monthly_distinct_keep << " mensuales distintas"
           << "   ·   Hooks: " << t->pre_hooks.size() << " pre / " << t->post_hooks.size() << " post\r\n";
        os << "Orígenes (" << t->sources.size() << "): ";
        for (size_t i = 0; i < t->sources.size(); ++i) {
            if (i > 0) os << " ; ";
            os << t->sources[i];
        }
        os << "\r\nDestinos (" << t->repository_ids.size() << "): ";
        for (size_t i = 0; i < t->repository_ids.size(); ++i) {
            if (i > 0) os << " ; ";
            auto it = rmap.find(t->repository_ids[i]);
            os << (it != rmap.end() ? it->second : t->repository_ids[i]);
        }
        if (!t->excludes.empty()) {
            os << "\r\nExclusiones: ";
            for (size_t i = 0; i < t->excludes.size() && i < 6; ++i) {
                if (i > 0) os << ", ";
                os << t->excludes[i];
            }
            if (t->excludes.size() > 6) os << " (+" << (t->excludes.size() - 6) << ")";
        }

        SetWindowTextW(edit_task_detail, aoni::utf8_to_wide(os.str()).c_str());

        for (size_t i = 0; i < runs.size(); ++i) {
            if (runs[i].task_id == t->id) {
                int row = static_cast<int>(task_runs_idx.size());
                task_runs_idx.push_back(i);
                lv_set_row(lv_runs, row, {
                    aoni::utf8_to_wide(aoni::format_unix_local(runs[i].started_unix)),
                    aoni::utf8_to_wide(aoni::run_status_str(runs[i].status)),
                    aoni::utf8_to_wide(runs[i].summary.value_or("")),
                });
            }
        }

        if (!task_runs_idx.empty()) {
            ListView_SetItemState(lv_runs, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            show_run_logs(runs[task_runs_idx[0]]);
        } else {
            SetWindowTextW(edit_run_logs, L"Esta tarea todavía no tiene ejecuciones registradas.\r\nPresioná \"Respaldar\" para ejecutarla ahora.");
        }
    }

    void refresh_dests_lv() {
        ListView_DeleteAllItems(lv_dests);
        for (size_t i = 0; i < repos.size(); ++i) {
            const auto& r = repos[i];
            std::string minf = r.min_free_bytes ? fmt_bytes(*r.min_free_bytes) : "Sin límite";
            lv_set_row(lv_dests, static_cast<int>(i), {
                aoni::utf8_to_wide(r.name),
                aoni::utf8_to_wide(r.path),
                aoni::utf8_to_wide("AES-256 + zstd (" + std::string(r.zstd_level <= 0 ? "off" : (r.zstd_level >= 10 ? "max" : "auto")) + ")"),
                aoni::utf8_to_wide(minf),
                aoni::utf8_to_wide(r.created_at),
            });
        }
    }

    void refresh_explorer_combo() {
        SendMessageW(cb_exp_repo, CB_RESETCONTENT, 0, 0);
        int sel_idx = 0;
        for (size_t i = 0; i < repos.size(); ++i) {
            std::wstring label = aoni::utf8_to_wide(repos[i].name + " (" + repos[i].path + ")");
            SendMessageW(cb_exp_repo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
            if (repos[i].id == exp_repo_id) sel_idx = static_cast<int>(i);
        }
        if (!repos.empty()) {
            SendMessageW(cb_exp_repo, CB_SETCURSEL, sel_idx, 0);
            exp_repo_id = repos[sel_idx].id;
        } else {
            exp_repo_id.clear();
        }
    }

    void update_explorer_list_visibility() {
        bool m_exp = (view_mode == ViewMode::Explorer);
        if (tv_exp_tree) ShowWindow(tv_exp_tree, (m_exp && !exp_search_mode) ? SW_SHOW : SW_HIDE);
        if (lv_exp_files) ShowWindow(lv_exp_files, (m_exp && exp_search_mode) ? SW_SHOW : SW_HIDE);
    }

    std::string dir_cache_key(const std::string& repo_id, const std::string& snap_id, const std::string& dir_path) const {
        return repo_id + "\n" + snap_id + "\n" + dir_path;
    }

    void clear_explorer_tree() {
        if (tv_exp_tree) TreeView_DeleteAllItems(tv_exp_tree);
        exp_tree_nodes.clear();
    }

    bool tree_node_alive(const ExpTreeNode* raw) const {
        if (!raw) return false;
        for (const auto& up : exp_tree_nodes) {
            if (up.get() == raw) return true;
        }
        return false;
    }

    void insert_tree_children(HTREEITEM parent, const std::vector<aoni::FileEntry>& entries, bool is_root_level) {
        if (!tv_exp_tree) return;
        for (const auto& entry : entries) {
            auto node = std::make_unique<ExpTreeNode>();
            node->entry = entry;
            node->is_root = is_root_level;
            std::string base = aoni::explorer_entry_basename(entry.path);
            std::string disp = aoni::explorer_entry_display_name(entry, is_root_level);
            if (!entry.is_dir) {
                disp += "   (" + fmt_bytes(entry.size) + ")";
            }
            std::wstring wdisp = aoni::utf8_to_wide(disp);

            int img = 3;
            int sel_img = 3;
            if (is_root_level && entry.is_dir && base.size() == 1 &&
                std::isalpha(static_cast<unsigned char>(base[0]))) {
                img = 0;
                sel_img = 0;
            } else if (entry.is_dir) {
                img = 1;
                sel_img = 2;
            }

            TVINSERTSTRUCTW tvis{};
            tvis.hParent = parent;
            tvis.hInsertAfter = TVI_LAST;
            tvis.item.mask = TVIF_TEXT | TVIF_IMAGE | TVIF_SELECTEDIMAGE | TVIF_CHILDREN | TVIF_PARAM;
            tvis.item.pszText = wdisp.data();
            tvis.item.iImage = img;
            tvis.item.iSelectedImage = sel_img;
            tvis.item.cChildren = entry.is_dir ? 1 : 0;
            tvis.item.lParam = reinterpret_cast<LPARAM>(node.get());

            HTREEITEM hitem = TreeView_InsertItem(tv_exp_tree, &tvis);
            if (hitem) {
                node->hitem = hitem;
                exp_tree_nodes.push_back(std::move(node));
            }
        }
    }

    void set_tree_node_children_count(HTREEITEM hitem, int count) {
        if (!tv_exp_tree || !hitem) return;
        TVITEMW tvi{};
        tvi.mask = TVIF_HANDLE | TVIF_CHILDREN;
        tvi.hItem = hitem;
        tvi.cChildren = count;
        TreeView_SetItem(tv_exp_tree, &tvi);
    }

    void remove_loading_placeholder(HTREEITEM parent) {
        if (!tv_exp_tree || !parent) return;
        HTREEITEM ch = TreeView_GetChild(tv_exp_tree, parent);
        while (ch) {
            HTREEITEM next = TreeView_GetNextSibling(tv_exp_tree, ch);
            TVITEMW tvi{};
            tvi.mask = TVIF_HANDLE | TVIF_PARAM;
            tvi.hItem = ch;
            if (TreeView_GetItem(tv_exp_tree, &tvi) && tvi.lParam == 0) {
                TreeView_DeleteItem(tv_exp_tree, ch);
            }
            ch = next;
        }
    }

    std::optional<aoni::FileEntry> selected_explorer_entry() const {
        if (exp_search_mode) {
            int sel = ListView_GetNextItem(lv_exp_files, -1, LVNI_SELECTED);
            if (sel >= 0 && static_cast<size_t>(sel) < exp_filtered.size()) {
                return exp_files[exp_filtered[static_cast<size_t>(sel)]];
            }
            return std::nullopt;
        }
        if (!tv_exp_tree) return std::nullopt;
        HTREEITEM hitem = TreeView_GetSelection(tv_exp_tree);
        if (!hitem) return std::nullopt;
        TVITEMW tvi{};
        tvi.mask = TVIF_HANDLE | TVIF_PARAM;
        tvi.hItem = hitem;
        if (!TreeView_GetItem(tv_exp_tree, &tvi) || tvi.lParam == 0) return std::nullopt;
        auto* node = reinterpret_cast<const ExpTreeNode*>(tvi.lParam);
        if (!tree_node_alive(node)) return std::nullopt;
        return node->entry;
    }

    void expand_tree_node_async(ExpTreeNode* node, int auto_expand_depth = 0) {
        if (!node || !node->entry.is_dir || node->loaded || node->loading) return;
        if (exp_repo_id.empty() || exp_snap_id.empty()) return;

        const std::string rid = exp_repo_id;
        const std::string sid = exp_snap_id;
        const uint64_t sgen = exp_snap_gen;
        const std::string dpath = node->entry.path;
        const std::string key = dir_cache_key(rid, sid, dpath);

        auto cit = exp_dir_cache.find(key);
        if (cit != exp_dir_cache.end()) {
            const auto& cached = cit->second;
            insert_tree_children(node->hitem, cached, false);
            node->loaded = true;
            if (cached.empty()) {
                set_tree_node_children_count(node->hitem, 0);
            } else if (auto_expand_depth > 0 && cached.size() == 1 && cached[0].is_dir) {
                HTREEITEM first_ch = TreeView_GetChild(tv_exp_tree, node->hitem);
                if (first_ch) {
                    TVITEMW tvi{};
                    tvi.mask = TVIF_HANDLE | TVIF_PARAM;
                    tvi.hItem = first_ch;
                    if (TreeView_GetItem(tv_exp_tree, &tvi) && tvi.lParam != 0) {
                        auto* cn = reinterpret_cast<ExpTreeNode*>(tvi.lParam);
                        if (tree_node_alive(cn)) {
                            expand_tree_node_async(cn, auto_expand_depth - 1);
                            TreeView_Expand(tv_exp_tree, first_ch, TVE_EXPAND);
                        }
                    }
                }
            }
            return;
        }

        node->loading = true;
        TVINSERTSTRUCTW ph{};
        ph.hParent = node->hitem;
        ph.hInsertAfter = TVI_LAST;
        ph.item.mask = TVIF_TEXT | TVIF_IMAGE | TVIF_SELECTEDIMAGE | TVIF_PARAM;
        std::wstring loading_txt = L"Cargando...";
        ph.item.pszText = loading_txt.data();
        ph.item.iImage = 3;
        ph.item.iSelectedImage = 3;
        ph.item.lParam = 0;
        TreeView_InsertItem(tv_exp_tree, &ph);

        set_status("Cargando carpeta " + aoni::explorer_entry_basename(dpath) + "...");
        HWND h = hwnd;
        std::thread([this, h, rid, sid, sgen, dpath, key, node, auto_expand_depth]() {
            try {
                auto t0 = std::chrono::steady_clock::now();
                auto repo = get_or_open_repo_cached(rid, false);
                auto entries = repo->list_directory(sid, dpath);
                double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                post_ui(h, [this, sid, sgen, key, node, entries = std::move(entries), ms, auto_expand_depth]() mutable {
                    if (sgen != exp_snap_gen || exp_snap_id != sid || !tree_node_alive(node)) return;
                    remove_loading_placeholder(node->hitem);
                    exp_dir_cache[key] = entries;
                    insert_tree_children(node->hitem, entries, false);
                    node->loaded = true;
                    node->loading = false;
                    if (entries.empty()) {
                        set_tree_node_children_count(node->hitem, 0);
                    }
                    set_status("Cargados " + std::to_string(entries.size()) + " elementos en " + fmt_ms(ms));
                    if (auto_expand_depth > 0 && entries.size() == 1 && entries[0].is_dir) {
                        HTREEITEM first_ch = TreeView_GetChild(tv_exp_tree, node->hitem);
                        if (first_ch) {
                            TreeView_Expand(tv_exp_tree, first_ch, TVE_EXPAND);
                        }
                    }
                });
            } catch (const std::exception& ex) {
                std::string err = ex.what();
                post_ui(h, [this, sid, sgen, node, err]() {
                    if (sgen != exp_snap_gen || exp_snap_id != sid || !tree_node_alive(node)) return;
                    remove_loading_placeholder(node->hitem);
                    node->loading = false;
                    set_status("Error al leer carpeta: " + err);
                });
            }
        }).detach();
    }

    void load_explorer_full_for_search_async(const std::string& repo_id, const std::string& snap_id) {
        if (repo_id.empty() || snap_id.empty() || exp_full_loaded || exp_full_loading) return;
        exp_full_loading = true;
        const uint64_t sgen = exp_snap_gen;
        set_status("Cargando índice completo para buscar...");
        HWND h = hwnd;
        std::thread([this, h, repo_id, snap_id, sgen]() {
            try {
                auto t0 = std::chrono::steady_clock::now();
                auto repo = get_or_open_repo_cached(repo_id, false);
                auto full = repo->load_snapshot(snap_id);
                double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                post_ui(h, [this, snap_id, sgen, entries = std::move(full.entries), ms]() mutable {
                    if (sgen != exp_snap_gen || exp_snap_id != snap_id) return;
                    exp_files = std::move(entries);
                    exp_full_loaded = true;
                    exp_full_loading = false;
                    rebuild_exp_filter();
                    set_status("Índice listo (" + std::to_string(exp_files.size()) + " elementos en " + fmt_ms(ms) + ")");
                });
            } catch (const std::exception& ex) {
                std::string err = ex.what();
                post_ui(h, [this, snap_id, sgen, err]() {
                    if (sgen != exp_snap_gen || exp_snap_id != snap_id) return;
                    exp_full_loading = false;
                    set_status("Error al cargar índice de búsqueda: " + err);
                });
            }
        }).detach();
    }

    void rebuild_exp_filter() {
        int len = edit_exp_search ? GetWindowTextLengthW(edit_exp_search) : 0;
        std::wstring wq(static_cast<size_t>(std::max(0, len)), L'\0');
        if (len > 0) GetWindowTextW(edit_exp_search, wq.data(), len + 1);
        std::string q = aoni::wide_to_utf8(wq);

        if (q.empty()) {
            exp_search_mode = false;
            update_explorer_list_visibility();
            return;
        }

        exp_search_mode = true;
        update_explorer_list_visibility();
        if (!exp_full_loaded) {
            ListView_SetItemCountEx(lv_exp_files, 0, LVSICF_NOSCROLL);
            if (!exp_full_loading) {
                load_explorer_full_for_search_async(exp_repo_id, exp_snap_id);
            }
            return;
        }

        exp_filtered = aoni::filter_explorer_entries(exp_files, q);
        ListView_SetItemCountEx(lv_exp_files, static_cast<int>(exp_filtered.size()), LVSICF_NOSCROLL);
        InvalidateRect(lv_exp_files, nullptr, TRUE);
    }

    void load_explorer_snapshots_async(const std::string& repo_id, bool force_reopen = false) {
        if (repo_id.empty()) return;
        exp_repo_id = repo_id;
        const uint64_t rgen = ++exp_repo_gen;
        if (force_reopen) exp_dir_cache.clear();
        set_status("Cargando snapshots...");
        HWND h = hwnd;
        std::thread([this, h, repo_id, rgen, force_reopen]() {
            try {
                auto repo = get_or_open_repo_cached(repo_id, force_reopen);
                auto snaps = repo->list_snapshots();
                post_ui(h, [this, repo_id, rgen, snaps = std::move(snaps)]() mutable {
                    if (rgen != exp_repo_gen || exp_repo_id != repo_id) return;
                    exp_snaps = std::move(snaps);
                    ListView_DeleteAllItems(lv_exp_snaps);
                    for (size_t i = 0; i < exp_snaps.size(); ++i) {
                        const auto& s = exp_snaps[i];
                        bool partial = std::find(s.tags.begin(), s.tags.end(), "partial") != s.tags.end();
                        lv_set_row(lv_exp_snaps, static_cast<int>(i), {
                            aoni::utf8_to_wide(aoni::format_unix_local(s.time_unix) + (partial ? " [Parcial]" : "")),
                            aoni::utf8_to_wide(s.task_name.empty() ? s.short_id : s.task_name),
                            aoni::utf8_to_wide(std::to_string(s.total_files)),
                            aoni::utf8_to_wide(fmt_bytes(s.total_bytes)),
                        });
                    }
                    set_status("Snapshots cargados: " + std::to_string(exp_snaps.size()));
                    if (!exp_snaps.empty()) {
                        suppress_exp_snap_sel = true;
                        ListView_SetItemState(lv_exp_snaps, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
                        suppress_exp_snap_sel = false;
                        load_explorer_files_async(repo_id, exp_snaps[0].id);
                    } else {
                        ++exp_snap_gen;
                        exp_snap_id.clear();
                        clear_explorer_tree();
                        exp_files.clear();
                        exp_filtered.clear();
                        exp_full_loaded = false;
                        exp_full_loading = false;
                        rebuild_exp_filter();
                        SetWindowTextW(edit_exp_preview, L"Este destino todavía no tiene snapshots.");
                    }
                });
            } catch (const std::exception& ex) {
                std::string err = ex.what();
                post_ui(h, [this, rgen, err]() {
                    if (rgen != exp_repo_gen) return;
                    set_status("Error al abrir destino: " + err);
                });
            }
        }).detach();
    }

    void load_explorer_files_async(const std::string& repo_id, const std::string& snap_id) {
        const uint64_t sgen = ++exp_snap_gen;
        exp_snap_id = snap_id;
        clear_explorer_tree();
        exp_files.clear();
        exp_filtered.clear();
        exp_full_loaded = false;
        exp_full_loading = false;
        if (edit_exp_search) SetWindowTextW(edit_exp_search, L"");
        exp_search_mode = false;
        update_explorer_list_visibility();

        set_status("Cargando raíz del snapshot...");
        const std::string key = dir_cache_key(repo_id, snap_id, "");
        auto finish_root = [this](const std::vector<aoni::FileEntry>& entries, double ms) {
            clear_explorer_tree();
            insert_tree_children(TVI_ROOT, entries, true);
            set_status("Raíz cargada en " + fmt_ms(ms) + " · expandí carpetas para explorar");
            SetWindowTextW(edit_exp_preview, L"Expandí una carpeta para explorar su contenido, hacé clic en un archivo para previsualizarlo en memoria (0 escrituras en disco), o doble clic para abrirlo.");
            if (entries.size() == 1 && entries[0].is_dir && !exp_tree_nodes.empty()) {
                HTREEITEM only_root = exp_tree_nodes[0]->hitem;
                if (only_root) {
                    expand_tree_node_async(exp_tree_nodes[0].get(), 1);
                    TreeView_Expand(tv_exp_tree, only_root, TVE_EXPAND);
                }
            }
        };

        auto cit = exp_dir_cache.find(key);
        if (cit != exp_dir_cache.end()) {
            finish_root(cit->second, 0.0);
            return;
        }

        HWND h = hwnd;
        std::thread([this, h, repo_id, snap_id, sgen, key, finish_root]() {
            try {
                auto t0 = std::chrono::steady_clock::now();
                auto repo = get_or_open_repo_cached(repo_id, false);
                auto entries = repo->list_directory(snap_id, "");
                double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                post_ui(h, [this, snap_id, sgen, key, entries = std::move(entries), ms, finish_root]() mutable {
                    if (sgen != exp_snap_gen || exp_snap_id != snap_id) return;
                    exp_dir_cache[key] = entries;
                    finish_root(entries, ms);
                });
            } catch (const std::exception& ex) {
                std::string err = ex.what();
                post_ui(h, [this, snap_id, sgen, err]() {
                    if (sgen != exp_snap_gen || exp_snap_id != snap_id) return;
                    set_status("Error al listar raíz del snapshot: " + err);
                });
            }
        }).detach();
    }

    void preview_file_async(const std::string& file_path) {
        if (exp_repo_id.empty() || exp_snap_id.empty()) return;
        std::string rid = exp_repo_id, sid = exp_snap_id;
        HWND h = hwnd;
        std::thread([this, h, rid, sid, file_path]() {
            try {
                auto repo = get_or_open_repo_cached(rid, false);
                auto [bytes, total, ms] = repo->read_file_bytes(sid, file_path, 0, 128 * 1024);
                bool has_nul = false;
                for (size_t i = 0; i < std::min<size_t>(bytes.size(), 4096); ++i) {
                    if (bytes[i] == 0) { has_nul = true; break; }
                }
                std::string header = file_path + "\r\nTamaño: " + fmt_bytes(total) +
                    " · Leído en " + fmt_ms(ms) + " · 0 escrituras en disco\r\n"
                    "------------------------------------------------------------\r\n";
                std::string body;
                if (has_nul) {
                    body = "[Archivo binario — hacé doble clic o presioná 'Abrir' para abrirlo con su aplicación asociada]";
                } else {
                    std::string raw(bytes.begin(), bytes.end());
                    body.reserve(raw.size() + 256);
                    for (size_t i = 0; i < raw.size(); ++i) {
                        if (raw[i] == '\n' && (i == 0 || raw[i - 1] != '\r')) body.push_back('\r');
                        body.push_back(raw[i]);
                    }
                    if (bytes.size() < total) body += "\r\n\r\n[... vista truncada a 128 KiB ...]";
                }
                std::wstring full = aoni::utf8_to_wide(header + body);
                post_ui(h, [this, full = std::move(full)]() {
                    SetWindowTextW(edit_exp_preview, full.c_str());
                });
            } catch (const std::exception& ex) {
                std::string err = ex.what();
                post_ui(h, [this, err]() { set_status("Error en vista previa: " + err); });
            }
        }).detach();
    }

    void open_file_ephemeral_async(const std::string& file_path) {
        if (exp_repo_id.empty() || exp_snap_id.empty()) return;
        // Opening from an elevated window would run the document's program as administrator.
        if (aoni::is_process_elevated()) {
            MessageBoxW(
                hwnd,
                L"AoniBackup está abierto como administrador, así que el archivo se abriría con esos permisos.\n\n"
                L"Usá \"Restaurar selección\" y abrilo desde la carpeta donde lo restaures.",
                L"AoniBackup", MB_ICONINFORMATION);
            return;
        }
        std::string rid = exp_repo_id, sid = exp_snap_id;
        set_status("Abriendo archivo sin extraer el backup...");
        HWND h = hwnd;
        std::thread([this, h, rid, sid, file_path]() {
            try {
                auto repo = get_or_open_repo_cached(rid, false);
                auto [temp_path, size, ms] = repo->extract_file_ephemeral(sid, file_path);
                ShellExecuteW(nullptr, L"open", temp_path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                post_ui(h, [this, size, ms]() {
                    set_status("Archivo abierto en solo lectura (" + fmt_bytes(size) + " en " + fmt_ms(ms) + ") sin extraer el backup.");
                });
            } catch (const std::exception& ex) {
                std::string err = ex.what();
                post_ui(h, [this, err]() { set_status("Error al abrir archivo: " + err); });
            }
        }).detach();
    }

    void refresh_service_button_ui(bool running) {
        if (service_running_cached == running) return;
        service_running_cached = running;
        if (btn_service) {
            SetWindowTextW(btn_service, running ? L"● Servicio activo" : L"Servicio");
            InvalidateRect(btn_service, nullptr, FALSE);
        }
    }

    // Shown once: what the user must know after switching between service and application mode.
    void show_mode_notice() {
        std::string text;
        try {
            aoni::Store store(aoni::Store::default_db_path());
            text = store.get_setting(aoni::MODE_NOTICE_SETTING).value_or("");
            if (!text.empty()) store.set_setting(aoni::MODE_NOTICE_SETTING, "");
        } catch (const std::exception&) {
            return;
        }
        if (!text.empty()) MessageBoxW(hwnd, aoni::utf8_to_wide(text).c_str(), L"Cambio de modo", MB_ICONWARNING);
    }

    void run_service_admin_action(const wchar_t* verb_arg, const std::string& label) {
        wchar_t self_buf[MAX_PATH]{};
        DWORD len = GetModuleFileNameW(nullptr, self_buf, MAX_PATH);
        if (len == 0 || len >= MAX_PATH) return;
        fs::path aoni_cli = fs::path(self_buf).parent_path() / L"aoni.exe";
        if (!fs::exists(aoni_cli)) {
            set_status("No se encontró aoni.exe junto a AoniBackup.exe.");
            return;
        }
        SHELLEXECUTEINFOW sei{sizeof(sei)};
        sei.fMask = SEE_MASK_NOCLOSEPROCESS;
        sei.hwnd = hwnd;
        sei.lpVerb = L"runas";
        sei.lpFile = aoni_cli.c_str();
        const std::wstring verb = verb_arg;
        const bool installing = verb == L"service-install";
        const bool uninstalling = verb == L"service-uninstall";
        const bool had_autostart = aoni::gui::get_autostart();
        // The elevated CLI adds or removes the monitor's machine-wide logon entry.
        const std::wstring params = installing || uninstalling ? verb + L" --tray-monitor" : verb;
        sei.lpParameters = params.c_str();
        sei.nShow = SW_HIDE;
        if (!ShellExecuteExW(&sei)) {
            set_status("Acción de servicio cancelada.");
            return;
        }
        set_status(label + "...");
        HANDLE proc = sei.hProcess;
        HWND h = hwnd;
        std::thread([this, h, proc, label, installing, uninstalling, had_autostart]() {
            if (proc) {
                WaitForSingleObject(proc, 25000);
                DWORD exit_code = 1;
                GetExitCodeProcess(proc, &exit_code);
                CloseHandle(proc);
                bool running_now = aoni::is_service_running();
                post_ui(h, [this, running_now, exit_code, label, installing, uninstalling, had_autostart]() {
                    refresh_service_button_ui(running_now);
                    if (installing || uninstalling) {
                        // Keep the user's "start at logon" choice across the mode change.
                        if (exit_code == 0 && uninstalling && had_autostart) aoni::gui::set_autostart(true);
                        sync_tray();
                        refresh_autostart_button();
                    }
                    reload_db();
                    if (exit_code == 0) set_status(label + " — OK.");
                    else set_status(label + " — error (código " + std::to_string(exit_code) + ").");
                    if (installing || uninstalling) show_mode_notice();
                });
            }
        }).detach();
    }

    void run_task_async(const std::string& task_id, bool scheduled) {
        if (!scheduled && aoni::is_service_running()) {
            HWND h = hwnd;
            {
                std::lock_guard<std::mutex> lk(active_mu);
                if (!active_task_ids.insert(task_id).second) return;
            }
            post_ui(h, [this]() {
                refresh_tasks_lv();
                EnableWindow(btn_task_cancel, TRUE);
                ShowWindow(progress_bar, SW_SHOW);
                SendMessageW(progress_bar, PBM_SETPOS, 0, 0);
                set_status("Backup enviado al Servicio de Windows (VSS listo)...");
            });
            std::thread([this, h, task_id]() {
                aoni::ServiceIpcClient client;
                std::string err;
                bool ok = client.trigger_run(task_id, err, 2500);
                if (!ok) {
                    {
                        std::lock_guard<std::mutex> lk(active_mu);
                        active_task_ids.erase(task_id);
                    }
                    post_ui(h, [this, err]() {
                        refresh_tasks_lv();
                        EnableWindow(btn_task_cancel, FALSE);
                        ShowWindow(progress_bar, SW_HIDE);
                        set_status("Error comunicando con el servicio: " + err);
                    });
                }
            }).detach();
            return;
        }

        {
            std::lock_guard<std::mutex> lk(active_mu);
            // A task that is being cancelled must stay cancelled when another one is queued.
            if (active_task_ids.empty()) cancel_active_backup.store(false, std::memory_order_relaxed);
            if (!active_task_ids.insert(task_id).second) return;
        }
        HWND h = hwnd;
        post_ui(h, [this, scheduled]() {
            refresh_tasks_lv();
            EnableWindow(btn_task_cancel, TRUE);
            ShowWindow(progress_bar, SW_SHOW);
            SendMessageW(progress_bar, PBM_SETPOS, 0, 0);
            set_status(scheduled ? "Ejecutando backup programado..." : "Escaneando archivos...");
        });

        std::thread([this, h, task_id]() {
            std::string final_msg;
            std::string final_task = task_id;
            aoni::RunStatus final_status = aoni::RunStatus::Failed;
            try {
                std::lock_guard<std::mutex> serial(backup_serial_mu);
                aoni::Store store(aoni::Store::default_db_path());
                auto creds = aoni::create_default_credential_store();

                auto on_prog = [this, h](const aoni::BackupProgress& p) {
                    int pct = 0;
                    if (p.bytes_total > 0) {
                        pct = static_cast<int>(std::min<uint64_t>(100, (p.bytes_done * 100) / p.bytes_total));
                    } else if (p.files_total > 0) {
                        pct = static_cast<int>(std::min<uint64_t>(100, (p.files_done * 100) / p.files_total));
                    }
                    double mibs = p.elapsed_ms > 0
                        ? (static_cast<double>(p.bytes_done) / (1024.0 * 1024.0)) / (static_cast<double>(p.elapsed_ms) / 1000.0)
                        : 0.0;
                    std::ostringstream os;
                    const bool phase = p.files_total == 0 && p.bytes_total == 0 && !p.current_file.empty();
                    if (phase) os << "[" << p.destination_name << "] " << p.current_file << "...";
                    else os << "[" << p.destination_name << "] " << pct << "% · "
                       << p.files_done << "/" << p.files_total << " arch · "
                       << fmt_bytes(p.bytes_done) << "/" << fmt_bytes(p.bytes_total) << " · "
                       << std::fixed << std::setprecision(1) << mibs << " MiB/s";
                    if (!phase && !p.current_file.empty()) {
                        std::string tail = p.current_file.size() > 48
                            ? "..." + p.current_file.substr(p.current_file.size() - 45)
                            : p.current_file;
                        os << " · " << tail;
                    }
                    std::string line = os.str();
                    post_ui(h, [this, pct, line = std::move(line)]() {
                        SendMessageW(progress_bar, PBM_SETPOS, pct, 0);
                        set_status(line);
                    });
                };

                auto run = aoni::run_task(store, *creds, task_id, on_prog, &cancel_active_backup);
                final_task = run.task_name;
                final_status = run.status;
                final_msg = "Tarea \"" + run.task_name + "\" finalizada: " + run.summary.value_or(aoni::run_status_str(run.status));
            } catch (const std::exception& ex) {
                final_msg = std::string("Error en tarea: ") + ex.what();
            }
            bool any_left = false;
            {
                std::lock_guard<std::mutex> lk(active_mu);
                active_task_ids.erase(task_id);
                any_left = !active_task_ids.empty();
            }
            {
                std::lock_guard<std::mutex> lk(repo_cache_mu);
                repo_cache.clear();
            }
            post_ui(h, [this, final_msg, final_task, final_status, any_left]() {
                reload_db();
                if (!any_left) {
                    EnableWindow(btn_task_cancel, FALSE);
                    ShowWindow(progress_bar, SW_HIDE);
                }
                set_status(final_msg);
                show_desktop_notification("AoniBackup — " + final_task, final_msg, final_status);
            });
        }).detach();
    }

    // Asks Windows for administrator consent before revealing a secret. This protects against
    // casual access to an open session; it is not a boundary against code running as this user.
    void edit_destination_account() {
        int sel = ListView_GetNextItem(lv_dests, -1, LVNI_SELECTED);
        if (sel < 0 || static_cast<size_t>(sel) >= repos.size()) {
            set_status("Seleccioná un destino para configurar su usuario de red.");
            return;
        }
        auto cfg = repos[static_cast<size_t>(sel)];
        auto account = aoni::gui::show_network_account_dialog(hwnd, font_ui, cfg.name, cfg.net_user);
        if (!account) return;
        try {
            aoni::Store store(aoni::Store::default_db_path());
            auto creds = aoni::create_default_credential_store();
            if (!account->user.empty()) {
                aoni::connect_share(cfg.path, account->user, account->password); // fail before saving
                creds->set_repo_key(aoni::net_password_id(cfg.id), account->password);
            }
            cfg.net_user = account->user;
            store.upsert_repository(cfg);
            SecureZeroMemory(account->password.data(), account->password.size());
            reload_db();
            set_status("Usuario de red de \"" + cfg.name + "\" guardado.");
        } catch (const std::exception& ex) {
            MessageBoxW(hwnd, aoni::utf8_to_wide(ex.what()).c_str(), L"Usuario de red", MB_ICONERROR);
        }
    }

    bool confirm_admin_consent() {
        if (aoni::is_process_elevated()) {
            return MessageBoxW(
                hwnd, L"Se va a mostrar la Recovery Key en pantalla. ¿Continuar?",
                L"AoniBackup", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
        }
        wchar_t self_buf[MAX_PATH]{};
        DWORD len = GetModuleFileNameW(nullptr, self_buf, MAX_PATH);
        if (len == 0 || len >= MAX_PATH) return false;
        fs::path aoni_cli = fs::path(self_buf).parent_path() / L"aoni.exe";
        if (!fs::exists(aoni_cli)) {
            set_status("No se encontró aoni.exe junto a AoniBackup.exe.");
            return false;
        }
        SHELLEXECUTEINFOW sei{sizeof(sei)};
        sei.fMask = SEE_MASK_NOCLOSEPROCESS;
        sei.hwnd = hwnd;
        sei.lpVerb = L"runas";
        sei.lpFile = aoni_cli.c_str();
        sei.lpParameters = L"confirm-admin";
        sei.nShow = SW_HIDE;
        if (!ShellExecuteExW(&sei) || !sei.hProcess) return false;
        DWORD code = 1;
        if (WaitForSingleObject(sei.hProcess, 15000) == WAIT_OBJECT_0) {
            GetExitCodeProcess(sei.hProcess, &code);
        }
        CloseHandle(sei.hProcess);
        return code == 0;
    }

    void show_destination_key() {
        int sel = ListView_GetNextItem(lv_dests, -1, LVNI_SELECTED);
        if (sel < 0 || static_cast<size_t>(sel) >= repos.size()) {
            set_status("Seleccioná un destino para ver su Recovery Key.");
            return;
        }
        const std::string rid = repos[static_cast<size_t>(sel)].id;
        const std::string rname = repos[static_cast<size_t>(sel)].name;
        if (!confirm_admin_consent()) {
            set_status("No se mostró la Recovery Key: falta la confirmación de administrador.");
            return;
        }
        try {
            auto creds = aoni::create_default_credential_store();
            std::string key = creds->get_repo_key(rid);
            aoni::gui::show_recovery_key_dialog(hwnd, font_ui, rname, key, false);
            SecureZeroMemory(key.data(), key.size());
        } catch (const std::exception& ex) {
            MessageBoxW(hwnd, aoni::utf8_to_wide(ex.what()).c_str(), L"Recovery Key no disponible", MB_ICONERROR);
        }
    }

    std::optional<aoni::RepositoryConfig> create_repo_flow(HWND parent_win) {
        auto form = aoni::gui::show_add_repo_dialog(parent_win, font_ui);
        if (!form) return std::nullopt;
        try {
            aoni::Store store(aoni::Store::default_db_path());
            auto creds = aoni::create_default_credential_store();
            auto [cfg, key] = aoni::register_repository(
                store, *creds, form->name, form->path, form->zstd_level, form->min_free_bytes, form->existing_key,
                form->net_user, form->net_password);
            reload_db();
            aoni::gui::show_recovery_key_dialog(parent_win, font_ui, cfg.name, key);
            set_status("Destino \"" + cfg.name + "\" listo y cifrado.");
            return cfg;
        } catch (const std::exception& ex) {
            MessageBoxW(parent_win, aoni::utf8_to_wide(ex.what()).c_str(), L"Error al inicializar destino", MB_ICONERROR);
            return std::nullopt;
        }
    }

    void apply_theme(bool dark) {
        dark_mode = dark;
        pal = aoni::gui::make_palette(dark);
        if (br_bg) DeleteObject(br_bg);
        if (br_bar) DeleteObject(br_bar);
        if (br_topbar) DeleteObject(br_topbar);
        if (br_surface) DeleteObject(br_surface);
        br_bg = CreateSolidBrush(pal.bg);
        br_bar = CreateSolidBrush(pal.bar);
        br_topbar = CreateSolidBrush(pal.topbar_bg);
        br_surface = CreateSolidBrush(pal.surface);

        aoni::gui::apply_dwm_window_theme(hwnd, dark, pal);
        if (btn_options) {
            InvalidateRect(btn_options, nullptr, FALSE);
        }

        const wchar_t* lv_theme = dark ? L"DarkMode_Explorer" : L"Explorer";
        HWND lvs[] = {lv_tasks, lv_runs, lv_exp_snaps, lv_exp_files, lv_dests};
        for (HWND lv : lvs) {
            if (!lv) continue;
            SetWindowTheme(lv, lv_theme, nullptr);
            ListView_SetBkColor(lv, pal.surface);
            ListView_SetTextBkColor(lv, pal.surface);
            ListView_SetTextColor(lv, pal.ink);
            InvalidateRect(lv, nullptr, TRUE);
        }
        if (cb_exp_repo) SetWindowTheme(cb_exp_repo, dark ? L"DarkMode_CFD" : L"CFD", nullptr);
        if (tv_exp_tree) {
            SetWindowTheme(tv_exp_tree, lv_theme, nullptr);
            TreeView_SetBkColor(tv_exp_tree, pal.surface);
            TreeView_SetTextColor(tv_exp_tree, pal.ink);
            TreeView_SetLineColor(tv_exp_tree, pal.border);
            InvalidateRect(tv_exp_tree, nullptr, TRUE);
        }

        recompute_dashboard_metrics();
        refresh_tasks_lv();
        RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    }

    void set_view_mode(ViewMode mode) {
        view_mode = mode;
        auto show = [](HWND h, bool v) { ShowWindow(h, v ? SW_SHOW : SW_HIDE); };

        bool m_dash = (mode == ViewMode::Dashboard);
        bool m_exp = (mode == ViewMode::Explorer);
        bool m_dst = (mode == ViewMode::Destinations);

        show(btn_task_new, m_dash); show(btn_task_run, m_dash); show(btn_task_cancel, m_dash);
        show(btn_task_edit, m_dash); show(btn_task_dup, m_dash); show(btn_task_del, m_dash);
        show(edit_task_search, m_dash); show(btn_reset_filter, m_dash);
        show(lv_tasks, m_dash);
        show(edit_task_detail, m_dash); show(lv_runs, m_dash); show(edit_run_logs, m_dash);
        show(btn_save_log, m_dash);

        show(cb_exp_repo, m_exp); show(btn_exp_refresh, m_exp); show(btn_exp_newrepo, m_exp);
        show(btn_exp_diff, m_exp); show(btn_exp_mount, m_exp); show(btn_exp_open, m_exp); show(btn_exp_restore_sel, m_exp); show(btn_exp_restore_all, m_exp);
        show(lv_exp_snaps, m_exp); show(edit_exp_search, m_exp); show(edit_exp_preview, m_exp);
        update_explorer_list_visibility();

        show(btn_dest_new, m_dst); show(btn_dest_check, m_dst); show(btn_dest_check_sample, m_dst);
        show(btn_dest_compact, m_dst); show(btn_dest_del, m_dst); show(btn_dest_key, m_dst); show(btn_dest_net, m_dst); show(lv_dests, m_dst);

        if (m_exp) {
            if (const auto* t = find_selected_task(); t && !t->repository_ids.empty()) {
                exp_repo_id = t->repository_ids.front();
                refresh_explorer_combo();
            }
            if (!exp_repo_id.empty()) {
                load_explorer_snapshots_async(exp_repo_id, false);
            }
        }

        HWND navs[] = {btn_nav_dash, btn_flt_all, btn_flt_issues, btn_flt_stale, btn_flt_sched, btn_nav_explorer, btn_nav_dests};
        for (HWND n : navs) InvalidateRect(n, nullptr, FALSE);
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    int measure_text_px(const wchar_t* text, HFONT font) const {
        if (!text || !*text || !hwnd) return 0;
        HDC dc = GetDC(hwnd);
        if (!dc) return 0;
        HGDIOBJ old = font ? SelectObject(dc, font) : nullptr;
        SIZE sz{};
        GetTextExtentPoint32W(dc, text, static_cast<int>(wcslen(text)), &sz);
        if (old) SelectObject(dc, old);
        ReleaseDC(hwnd, dc);
        return static_cast<int>(sz.cx);
    }

    int measure_tb_btn_w(HWND btn, bool bold, int min_w = 58) const {
        if (!btn) return min_w;
        wchar_t buf[128]{};
        if (GetWindowTextW(btn, buf, 128) <= 0) return min_w;
        return std::max(min_w, measure_text_px(buf, bold ? font_tb_bold : font_tb) + 20);
    }

    void layout(int w, int h) {
        // 1. Top dark header bar (right-aligned utilities)
        MoveWindow(btn_options, w - 42, 8, 30, 30, TRUE);
        MoveWindow(btn_service, w - 174, 8, 124, 30, TRUE);

        // 2. Left dark sidebar navigation
        int sy_nav = TOPBAR_H + 14;
        MoveWindow(btn_nav_dash, 0, sy_nav, SIDEBAR_W, 34, TRUE); sy_nav += 36;
        MoveWindow(btn_flt_all, 0, sy_nav, SIDEBAR_W, 26, TRUE); sy_nav += 27;
        MoveWindow(btn_flt_issues, 0, sy_nav, SIDEBAR_W, 26, TRUE); sy_nav += 27;
        MoveWindow(btn_flt_stale, 0, sy_nav, SIDEBAR_W, 26, TRUE); sy_nav += 27;
        MoveWindow(btn_flt_sched, 0, sy_nav, SIDEBAR_W, 26, TRUE); sy_nav += 38;
        MoveWindow(btn_nav_explorer, 0, sy_nav, SIDEBAR_W, 34, TRUE); sy_nav += 36;
        MoveWindow(btn_nav_dests, 0, sy_nav, SIDEBAR_W, 34, TRUE); sy_nav += 50;
        MoveWindow(btn_run_import, 0, sy_nav, SIDEBAR_W, 32, TRUE); sy_nav += 34;
        MoveWindow(btn_run_export, 0, sy_nav, SIDEBAR_W, 32, TRUE); sy_nav += 34;
        MoveWindow(btn_notifications, 0, sy_nav, SIDEBAR_W, 32, TRUE);

        // 3. Bottom status bar
        int bot_y = h - STATUS_H;
        MoveWindow(status_bar, 10, bot_y + 2, std::max(100, w - 410), STATUS_H - 4, TRUE);
        MoveWindow(status_counters, w - 392, bot_y + 2, 178, STATUS_H - 4, TRUE);
        MoveWindow(progress_bar, w - 208, bot_y + 6, 196, 18, TRUE);

        // 4. Right workspace area
        int rx = SIDEBAR_W + 14;
        int ry = TOPBAR_H + 14;
        int rw = std::max(460, w - SIDEBAR_W - 28);
        int rh = std::max(260, h - TOPBAR_H - STATUS_H - 26);

        // ViewMode::Dashboard
        int act_y = ry + KPI_H + 12;
        dash_tb_rc = RECT{rx, act_y, rx + rw, act_y + TOOLBAR_H};
        int tb_y = act_y + 3;
        int tb_h = 48;
        int w_new = measure_tb_btn_w(btn_task_new, true);
        int w_run = measure_tb_btn_w(btn_task_run, false);
        int w_can = measure_tb_btn_w(btn_task_cancel, true);
        int w_edit = measure_tb_btn_w(btn_task_edit, false);
        int w_dup = measure_tb_btn_w(btn_task_dup, false);
        int w_del = measure_tb_btn_w(btn_task_del, true);
        int w_rst = measure_tb_btn_w(btn_reset_filter, false);

        int ax = rx + 6;
        MoveWindow(btn_task_new, ax, tb_y, w_new, tb_h, TRUE); ax += w_new + 2;
        MoveWindow(btn_task_run, ax, tb_y, w_run, tb_h, TRUE); ax += w_run + 2;
        MoveWindow(btn_task_cancel, ax, tb_y, w_can, tb_h, TRUE); ax += w_can + 2;
        ax += 5;
        dash_tb_div_x = ax;
        ax += 6;
        MoveWindow(btn_task_edit, ax, tb_y, w_edit, tb_h, TRUE); ax += w_edit + 2;
        MoveWindow(btn_task_dup, ax, tb_y, w_dup, tb_h, TRUE); ax += w_dup + 2;
        MoveWindow(btn_task_del, ax, tb_y, w_del, tb_h, TRUE); ax += w_del + 2;

        int srch_w = std::clamp(rw - (ax - rx) - w_rst - 22, 120, 260);
        MoveWindow(btn_reset_filter, rx + rw - 6 - w_rst, tb_y, w_rst, tb_h, TRUE);
        MoveWindow(edit_task_search, rx + rw - 6 - w_rst - 8 - srch_w, act_y + 14, srch_w, 26, TRUE);

        int table_y = act_y + TOOLBAR_H + 10;
        int rem_h = std::max(160, (ry + rh) - table_y);
        int table_h = std::max(120, (rem_h * 50) / 100);
        MoveWindow(lv_tasks, rx, table_y, rw, table_h, TRUE);

        int lower_y = table_y + table_h + 26;
        int lower_h = std::max(110, (ry + rh) - lower_y);
        int left_col_w = std::max(260, (rw * 45) / 100);
        int right_col_x = rx + left_col_w + 12;
        int right_col_w = std::max(220, rw - left_col_w - 12);
        int det_h = std::min(92, std::max(64, lower_h / 2));

        dash_lower_y = lower_y;
        dash_left_col_w = left_col_w;
        dash_right_col_x = right_col_x;

        MoveWindow(edit_task_detail, rx, lower_y, left_col_w, det_h, TRUE);
        MoveWindow(lv_runs, rx, lower_y + det_h + 8, left_col_w, std::max(44, lower_h - det_h - 8), TRUE);
        MoveWindow(edit_run_logs, right_col_x, lower_y, right_col_w, lower_h, TRUE);
        int w_savelog = std::max(96, 13 + 5 + measure_text_px(L"Guardar log", font_tb) + 18);
        MoveWindow(btn_save_log, rx + rw - w_savelog, lower_y - 24, w_savelog, 22, TRUE);

        // ViewMode::Explorer (responsive flat toolbar strip, dynamically sized labels)
        const int w_ref = measure_tb_btn_w(btn_exp_refresh, false);
        const int w_enew = measure_tb_btn_w(btn_exp_newrepo, true);
        const int w_diff = measure_tb_btn_w(btn_exp_diff, false);
        const int w_mnt = std::max(58, std::max(measure_text_px(L"Montar", font_tb_bold), measure_text_px(L"Desmontar", font_tb_bold)) + 20);
        const int w_open = measure_tb_btn_w(btn_exp_open, false);
        const int w_rsel = measure_tb_btn_w(btn_exp_restore_sel, false);
        const int w_rall = measure_tb_btn_w(btn_exp_restore_all, false);
        const int right_total = w_diff + 2 + w_mnt + 2 + w_open + 2 + w_rsel + 2 + w_rall;
        const int single_row_min_w = 10 + 140 + 8 + w_ref + 2 + w_enew + 14 + right_total + 8;
        int py = ry + TOOLBAR_H + 10;

        if (rw >= single_row_min_w) {
            exp_tb_rc = RECT{rx, ry, rx + rw, ry + TOOLBAR_H};
            int r_start = rx + rw - 8 - right_total;
            exp_tb_div_x = r_start - 7;
            int left_max_right = exp_tb_div_x - 6;
            int cb_w = std::clamp(left_max_right - (rx + 10) - 8 - w_ref - 2 - w_enew, 140, 260);
            MoveWindow(cb_exp_repo, rx + 10, ry + 15, cb_w, 200, TRUE);
            MoveWindow(btn_exp_refresh, rx + 10 + cb_w + 8, ry + 3, w_ref, 48, TRUE);
            MoveWindow(btn_exp_newrepo, rx + 10 + cb_w + 8 + w_ref + 2, ry + 3, w_enew, 48, TRUE);

            int ex = r_start;
            MoveWindow(btn_exp_diff, ex, ry + 3, w_diff, 48, TRUE); ex += w_diff + 2;
            MoveWindow(btn_exp_mount, ex, ry + 3, w_mnt, 48, TRUE); ex += w_mnt + 2;
            MoveWindow(btn_exp_open, ex, ry + 3, w_open, 48, TRUE); ex += w_open + 2;
            MoveWindow(btn_exp_restore_sel, ex, ry + 3, w_rsel, 48, TRUE); ex += w_rsel + 2;
            MoveWindow(btn_exp_restore_all, ex, ry + 3, w_rall, 48, TRUE);
        } else {
            exp_tb_rc = RECT{rx, ry, rx + rw, ry + 94};
            exp_tb_div_x = 0;
            int cb_w = std::max(120, rw - 20 - 8 - w_ref - 2 - w_enew);
            MoveWindow(cb_exp_repo, rx + 10, ry + 12, cb_w, 200, TRUE);
            MoveWindow(btn_exp_refresh, rx + 10 + cb_w + 8, ry + 3, w_ref, 44, TRUE);
            MoveWindow(btn_exp_newrepo, rx + 10 + cb_w + 8 + w_ref + 2, ry + 3, w_enew, 44, TRUE);

            int ex = rx + 6;
            int ry2 = ry + 48;
            MoveWindow(btn_exp_diff, ex, ry2, w_diff, 43, TRUE); ex += w_diff + 2;
            MoveWindow(btn_exp_mount, ex, ry2, w_mnt, 43, TRUE); ex += w_mnt + 2;
            MoveWindow(btn_exp_open, ex, ry2, w_open, 43, TRUE); ex += w_open + 2;
            MoveWindow(btn_exp_restore_sel, ex, ry2, w_rsel, 43, TRUE); ex += w_rsel + 2;
            MoveWindow(btn_exp_restore_all, ex, ry2, w_rall, 43, TRUE);
            py = ry + 104;
        }

        int ph = std::max(100, (ry + rh) - py);
        exp_area_x = rx;
        exp_area_y = py;
        exp_area_w = rw;
        exp_area_h = ph;
        layout_explorer_panes();

        // ViewMode::Destinations (responsive, dynamically sized labels)
        const int w_dnew = measure_tb_btn_w(btn_dest_new, true);
        const int w_dchk = measure_tb_btn_w(btn_dest_check, false);
        const int w_dsmp = measure_tb_btn_w(btn_dest_check_sample, false);
        const int w_dcmp = measure_tb_btn_w(btn_dest_compact, false);
        const int w_dkey = measure_tb_btn_w(btn_dest_key, false);
        const int w_dnet = measure_tb_btn_w(btn_dest_net, false);
        const int w_ddel = measure_tb_btn_w(btn_dest_del, true);
        const int dest_1row_w = 6 + w_dnew + 2 + 11 + w_dchk + 2 + w_dsmp + 2 + w_dcmp + 2 + 11 + w_dkey + 2 + w_dnet + 2 + 11 + w_ddel + 6;

        if (rw >= dest_1row_w) {
            dest_tb_rc = RECT{rx, ry, rx + rw, ry + TOOLBAR_H};
            int dx = rx + 6;
            int dy = ry + 3;
            int dh = 48;
            MoveWindow(btn_dest_new, dx, dy, w_dnew, dh, TRUE); dx += w_dnew + 2;
            dest_tb_divs[0] = dx + 5; dx += 11;
            MoveWindow(btn_dest_check, dx, dy, w_dchk, dh, TRUE); dx += w_dchk + 2;
            MoveWindow(btn_dest_check_sample, dx, dy, w_dsmp, dh, TRUE); dx += w_dsmp + 2;
            MoveWindow(btn_dest_compact, dx, dy, w_dcmp, dh, TRUE); dx += w_dcmp + 2;
            dest_tb_divs[1] = dx + 5; dx += 11;
            MoveWindow(btn_dest_key, dx, dy, w_dkey, dh, TRUE); dx += w_dkey + 2;
            MoveWindow(btn_dest_net, dx, dy, w_dnet, dh, TRUE); dx += w_dnet + 2;
            dest_tb_divs[2] = dx + 5; dx += 11;
            MoveWindow(btn_dest_del, dx, dy, w_ddel, dh, TRUE);
            MoveWindow(lv_dests, rx, ry + TOOLBAR_H + 10, rw, rh - (TOOLBAR_H + 10), TRUE);
        } else {
            dest_tb_rc = RECT{rx, ry, rx + rw, ry + 94};
            dest_tb_divs[0] = dest_tb_divs[1] = dest_tb_divs[2] = 0;
            int dx1 = rx + 6;
            MoveWindow(btn_dest_new, dx1, ry + 3, w_dnew, 44, TRUE); dx1 += w_dnew + 2;
            MoveWindow(btn_dest_check, dx1, ry + 3, w_dchk, 44, TRUE); dx1 += w_dchk + 2;
            MoveWindow(btn_dest_check_sample, dx1, ry + 3, w_dsmp, 44, TRUE); dx1 += w_dsmp + 2;
            MoveWindow(btn_dest_compact, dx1, ry + 3, w_dcmp, 44, TRUE);
            int dx2 = rx + 6;
            MoveWindow(btn_dest_key, dx2, ry + 48, w_dkey, 43, TRUE); dx2 += w_dkey + 2;
            MoveWindow(btn_dest_net, dx2, ry + 48, w_dnet, 43, TRUE); dx2 += w_dnet + 2;
            MoveWindow(btn_dest_del, dx2, ry + 48, w_ddel, 43, TRUE);
            MoveWindow(lv_dests, rx, ry + 104, rw, std::max(60, rh - 104), TRUE);
        }

        InvalidateRect(hwnd, nullptr, FALSE);
    }

    int hit_test_exp_splitter(POINT pt) const {
        if (view_mode != ViewMode::Explorer) return 0;
        if (PtInRect(&exp_split1_rc, pt)) return 1;
        if (PtInRect(&exp_split2_rc, pt)) return 2;
        return 0;
    }

    void layout_explorer_panes() {
        const int rx = exp_area_x;
        const int py = exp_area_y;
        const int rw = exp_area_w;
        const int ph = exp_area_h;
        if (rw <= 0 || ph <= 0) return;

        auto sp = aoni::compute_explorer_split_layout(rw, exp_snap_w_pref, exp_prev_w_pref, 8);
        exp_cur_snap_w = sp.snap_w;
        exp_cur_prev_w = sp.prev_w;

        const int s1_x = rx + sp.snap_w;
        const int mid_x = s1_x + sp.split_w;
        const int s2_x = mid_x + sp.mid_w;
        const int prev_x = s2_x + sp.split_w;

        exp_split1_rc = RECT{s1_x, py, s1_x + sp.split_w, py + ph};
        exp_split2_rc = RECT{s2_x, py, s2_x + sp.split_w, py + ph};

        const int list_h = std::max(40, ph - 32);
        HDWP hdwp = BeginDeferWindowPos(5);
        if (hdwp) {
            hdwp = DeferWindowPos(hdwp, lv_exp_snaps, nullptr, rx, py, sp.snap_w, ph, SWP_NOZORDER | SWP_NOACTIVATE);
            if (hdwp) hdwp = DeferWindowPos(hdwp, edit_exp_search, nullptr, mid_x, py, sp.mid_w, 26, SWP_NOZORDER | SWP_NOACTIVATE);
            if (hdwp) hdwp = DeferWindowPos(hdwp, lv_exp_files, nullptr, mid_x, py + 32, sp.mid_w, list_h, SWP_NOZORDER | SWP_NOACTIVATE);
            if (hdwp) hdwp = DeferWindowPos(hdwp, tv_exp_tree, nullptr, mid_x, py + 32, sp.mid_w, list_h, SWP_NOZORDER | SWP_NOACTIVATE);
            if (hdwp) hdwp = DeferWindowPos(hdwp, edit_exp_preview, nullptr, prev_x, py, sp.prev_w, ph, SWP_NOZORDER | SWP_NOACTIVATE);
            if (hdwp) {
                EndDeferWindowPos(hdwp);
                return;
            }
        }
        MoveWindow(lv_exp_snaps, rx, py, sp.snap_w, ph, TRUE);
        MoveWindow(edit_exp_search, mid_x, py, sp.mid_w, 26, TRUE);
        MoveWindow(lv_exp_files, mid_x, py + 32, sp.mid_w, list_h, TRUE);
        MoveWindow(tv_exp_tree, mid_x, py + 32, sp.mid_w, list_h, TRUE);
        MoveWindow(edit_exp_preview, prev_x, py, sp.prev_w, ph, TRUE);
    }

    void paint_exp_splitter(HDC dc, const RECT& rc, int split_id) const {
        if (rc.right <= rc.left || rc.bottom <= rc.top) return;
        const bool dragging = (exp_drag_split == split_id);
        const bool hovering = (exp_hover_split == split_id);
        const int cx = (rc.left + rc.right) / 2;
        const int cy = (rc.top + rc.bottom) / 2;

        if (dragging || hovering) {
            SetDCBrushColor(dc, pal.surface_hover);
            FillRect(dc, &rc, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        }

        if (dragging) {
            RECT line{cx - 1, rc.top + 4, cx + 1, rc.bottom - 4};
            SetDCBrushColor(dc, pal.accent);
            FillRect(dc, &line, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            return;
        }

        COLORREF dot_col = hovering ? pal.accent : pal.muted;
        SetDCBrushColor(dc, dot_col);
        for (int i = -2; i <= 2; ++i) {
            int dy = cy + i * 6;
            RECT dot{cx - 1, dy - 1, cx + 1, dy + 1};
            FillRect(dc, &dot, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        }
    }

    void show_explorer_context_menu(POINT pt_screen, bool from_tree, HTREEITEM tree_item) {
        auto entry = selected_explorer_entry();
        if (!entry) return;

        enum : UINT {
            CMD_OPEN = 1,
            CMD_PREVIEW = 2,
            CMD_TOGGLE_EXPAND = 3,
            CMD_RESTORE_SEL = 4,
            CMD_COPY_PATH = 5,
            CMD_RESTORE_ALL = 6,
            CMD_MOUNT = 7,
        };

        HMENU menu = CreatePopupMenu();
        if (!menu) return;

        bool is_expanded = false;
        if (!entry->is_dir) {
            AppendMenuW(menu, MF_STRING, CMD_OPEN, L"Abrir archivo");
            SetMenuDefaultItem(menu, CMD_OPEN, FALSE);
            AppendMenuW(menu, MF_STRING, CMD_PREVIEW, L"Previsualizar");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, CMD_RESTORE_SEL, L"Restaurar este archivo...");
            AppendMenuW(menu, MF_STRING, CMD_COPY_PATH, L"Copiar ruta");
        } else {
            if (from_tree && tree_item && tv_exp_tree) {
                is_expanded = (TreeView_GetItemState(tv_exp_tree, tree_item, TVIS_EXPANDED) & TVIS_EXPANDED) != 0;
                AppendMenuW(menu, MF_STRING, CMD_TOGGLE_EXPAND, is_expanded ? L"Contraer" : L"Expandir");
                SetMenuDefaultItem(menu, CMD_TOGGLE_EXPAND, FALSE);
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            }
            AppendMenuW(menu, MF_STRING, CMD_RESTORE_SEL, L"Restaurar esta carpeta...");
            AppendMenuW(menu, MF_STRING, CMD_COPY_PATH, L"Copiar ruta");
        }

        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, CMD_RESTORE_ALL, L"Restaurar snapshot completo...");
        bool mounted = (webdav_mount && webdav_mount->is_running());
        AppendMenuW(menu, MF_STRING, CMD_MOUNT, mounted ? L"Desmontar unidad virtual" : L"Montar snapshot (solo lectura)");

        UINT cmd = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, pt_screen.x, pt_screen.y, 0, hwnd, nullptr);
        DestroyMenu(menu);

        switch (cmd) {
            case CMD_OPEN:
                SendMessageW(hwnd, WM_COMMAND, ID_BTN_EXP_OPEN, 0);
                break;
            case CMD_PREVIEW:
                preview_file_async(entry->path);
                break;
            case CMD_TOGGLE_EXPAND:
                if (tree_item && tv_exp_tree) {
                    TreeView_Expand(tv_exp_tree, tree_item, is_expanded ? TVE_COLLAPSE : TVE_EXPAND);
                }
                break;
            case CMD_RESTORE_SEL:
                SendMessageW(hwnd, WM_COMMAND, ID_BTN_EXP_RESTORE_SEL, 0);
                break;
            case CMD_COPY_PATH: {
                std::string win_path = aoni::explorer_entry_windows_path(entry->path);
                aoni::gui::copy_text_to_clipboard(hwnd, win_path);
                set_status("Ruta copiada al portapapeles: " + win_path);
                break;
            }
            case CMD_RESTORE_ALL:
                SendMessageW(hwnd, WM_COMMAND, ID_BTN_EXP_RESTORE_ALL, 0);
                break;
            case CMD_MOUNT:
                SendMessageW(hwnd, WM_COMMAND, ID_BTN_EXP_MOUNT, 0);
                break;
            default:
                break;
        }
    }

    // In service mode the unprivileged monitor owns the tray: this (elevated) window has
    // no icon and closing it ends the process.
    void sync_tray() {
        const bool want = !aoni::is_service_installed();
        if (want && !tray_added) {
            setup_tray();
        } else if (!want && tray_added) {
            Shell_NotifyIconW(NIM_DELETE, &nid);
            tray_added = false;
        }
    }

    void refresh_autostart_button() {
        autostart_enabled = aoni::gui::get_autostart();
    }

    void setup_tray() {
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd;
        nid.uID = 1;
        nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        nid.uCallbackMessage = WM_APP_TRAY;
        nid.hIcon = icon_small ? icon_small : LoadIconW(nullptr, IDI_SHIELD);
        wcscpy_s(nid.szTip, L"AoniBackup — Planificador activo");
        tray_added = (Shell_NotifyIconW(NIM_ADD, &nid) == TRUE);
    }

    // A failure that belongs to no run: shown once while it lasts.
    void report_problem_async(const std::string& message) {
        post_ui(hwnd, [this, message]() {
            set_status(message);
            if (message == last_problem) return;
            last_problem = message;
            show_desktop_notification("AoniBackup — problema", message, aoni::RunStatus::Failed);
        });
    }

    void start_scheduler_loop() {
        if (!aoni::is_service_installed()) {
            try {
                aoni::Store(aoni::Store::default_db_path()).fail_interrupted_runs(aoni::INTERRUPTED_BY_CRASH);
                reload_db();
            } catch (const std::exception& ex) {
                set_status(std::string("Error en la base de datos: ") + ex.what());
            }
        }
        scheduler_thread = std::thread([this]() {
            int ticks_since_local_sched = 15;
            HWND h = hwnd;
            aoni::ServiceIpcClient client;
            while (!stop_scheduler) {
                bool svc_running = aoni::is_service_running();
                if (svc_running != service_running_cached) {
                    post_ui(h, [this, svc_running]() { refresh_service_button_ui(svc_running); });
                }

                if (svc_running) {
                    if (auto snap = client.query_status(400)) {
                        std::unordered_set<std::string> new_active(
                            snap->active_task_ids.begin(), snap->active_task_ids.end());
                        bool active_changed = false;
                        {
                            std::lock_guard<std::mutex> lk(active_mu);
                            if (active_task_ids != new_active) {
                                active_task_ids = std::move(new_active);
                                active_changed = true;
                            }
                        }
                        if (snap->progress.running) {
                            const auto& p = snap->progress;
                            std::ostringstream os;
                            const bool phase = p.files_total == 0 && p.bytes_total == 0 && !p.current_file.empty();
                            if (phase) os << "[Servicio · " << p.destination_name << "] " << p.current_file << "...";
                            else os << "[Servicio · " << p.destination_name << "] " << p.pct << "% · "
                               << p.files_done << "/" << p.files_total << " arch · "
                               << fmt_bytes(p.bytes_done) << "/" << fmt_bytes(p.bytes_total);
                            if (!phase && !p.current_file.empty()) {
                                std::string tail = p.current_file.size() > 42
                                    ? "..." + p.current_file.substr(p.current_file.size() - 39)
                                    : p.current_file;
                                os << " · " << tail;
                            }
                            int pct = p.pct;
                            std::string line = os.str();
                            post_ui(h, [this, pct, line = std::move(line), active_changed]() {
                                if (active_changed) refresh_tasks_lv();
                                EnableWindow(btn_task_cancel, TRUE);
                                ShowWindow(progress_bar, SW_SHOW);
                                SendMessageW(progress_bar, PBM_SETPOS, pct, 0);
                                set_status(line);
                            });
                        } else if (active_changed) {
                            post_ui(h, [this]() {
                                refresh_tasks_lv();
                                EnableWindow(btn_task_cancel, FALSE);
                                ShowWindow(progress_bar, SW_HIDE);
                            });
                        }

                        if (snap->last_finished_seq != last_svc_seq) {
                            bool first_sync = (last_svc_seq == 0);
                            last_svc_seq = snap->last_finished_seq;
                            if (!first_sync && !snap->last_finished_msg.empty()) {
                                std::string fmsg = snap->last_finished_msg;
                                std::string ftask = snap->last_finished_task.empty() ? "Backup" : snap->last_finished_task;
                                auto fst = aoni::run_status_from_str(snap->last_finished_status);
                                {
                                    std::lock_guard<std::mutex> lk(repo_cache_mu);
                                    repo_cache.clear();
                                }
                                post_ui(h, [this, fmsg = std::move(fmsg), ftask = std::move(ftask), fst]() {
                                    reload_db();
                                    EnableWindow(btn_task_cancel, FALSE);
                                    ShowWindow(progress_bar, SW_HIDE);
                                    set_status(fmsg);
                                    show_desktop_notification("AoniBackup — " + ftask, fmsg, fst);
                                });
                            }
                        }
                    }
                    for (int i = 0; i < 2 && !stop_scheduler; ++i) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(750));
                    }
                    ticks_since_local_sched = 0;
                    continue;
                }

                static std::atomic<bool> syncing{false};
                static int sync_ticks = 0;
                if (!svc_running && ++sync_ticks >= 300 && !syncing.exchange(true)) {
                    sync_ticks = 0;
                    ++busy_operations;
                    std::thread([this]() {
                        try {
                            std::unique_lock<std::mutex> serial(backup_serial_mu, std::try_to_lock);
                            if (serial.owns_lock()) {
                                aoni::Store store(aoni::Store::default_db_path());
                                auto creds = aoni::create_default_credential_store();
                                aoni::sync_all_pending(store, *creds, &stop_scheduler);
                            }
                        } catch (const std::exception& ex) {
                            if (!stop_scheduler) report_problem_async(ex.what());
                        }
                        --busy_operations;
                        syncing = false;
                    }).detach();
                }
                if (ticks_since_local_sched >= 30) {
                    ticks_since_local_sched = 0;
                    try {
                        aoni::Store store(aoni::Store::default_db_path());
                        const auto pass = aoni::find_due_tasks(store, aoni::now_unix_secs());
                        for (const auto& p : pass.problems) report_problem_async(p.task + ": " + p.message);
                        for (const auto& id : pass.due) run_task_async(id, true);
                    } catch (const std::exception& ex) {
                        report_problem_async(std::string("Planificador: ") + ex.what());
                    }
                }
                for (int i = 0; i < 2 && !stop_scheduler; ++i) {
                    std::this_thread::sleep_for(std::chrono::seconds(1));
                }
                ticks_since_local_sched += 2;
            }
        });
    }
};

LRESULT CALLBACK main_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* app = reinterpret_cast<MainApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_APP_UI_CALLBACK: {
            auto* fn = reinterpret_cast<std::function<void()>*>(lp);
            if (fn) { (*fn)(); delete fn; }
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC screen_dc = BeginPaint(hwnd, &ps);
            if (app) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                const int w = rc.right, h = rc.bottom;
                if (w > 0 && h > 0) {
                    // Double-buffered painting for flicker-free GDI+ KPI donuts & shell
                    HDC dc = CreateCompatibleDC(screen_dc);
                    HBITMAP bmp = CreateCompatibleBitmap(screen_dc, w, h);
                    HGDIOBJ old_bmp = SelectObject(dc, bmp);

                    const int tb_h = MainApp::TOPBAR_H;
                    const int sb_w = MainApp::SIDEBAR_W;
                    const int st_h = MainApp::STATUS_H;

                    // 1. Dark Top Header Bar
                    RECT top_rc{0, 0, w, tb_h};
                    SetDCBrushColor(dc, app->pal.topbar_bg);
                    FillRect(dc, &top_rc, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

                    // Brand accent tile + icon + title
                    RECT brand_box{0, 0, tb_h, tb_h};
                    SetDCBrushColor(dc, app->pal.sidebar_accent);
                    FillRect(dc, &brand_box, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
                    if (app->icon_app) {
                        DrawIconEx(dc, 11, 11, app->icon_app, 24, 24, 0, nullptr, DI_NORMAL);
                    }
                    SetBkMode(dc, TRANSPARENT);
                    SetTextColor(dc, app->pal.topbar_ink);
                    HGDIOBJ old_f = SelectObject(dc, app->font_brand);
                    RECT brand_txt{tb_h + 12, 0, 260, tb_h};
                    DrawTextW(dc, L"AoniBackup", -1, &brand_txt, DT_SINGLELINE | DT_VCENTER);
                    SelectObject(dc, old_f);

                    RECT top_div{0, tb_h - 1, w, tb_h};
                    SetDCBrushColor(dc, app->pal.topbar_border);
                    FillRect(dc, &top_div, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

                    // 2. Dark Left Sidebar
                    RECT side_rc{0, tb_h, sb_w, h - st_h};
                    SetDCBrushColor(dc, app->pal.sidebar_bg);
                    FillRect(dc, &side_rc, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

                    // Subtle section divider before Import/Export in sidebar
                    RECT sdiv{16, tb_h + 243, sb_w - 16, tb_h + 244};
                    SetDCBrushColor(dc, app->pal.topbar_border);
                    FillRect(dc, &sdiv, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

                    // 3. Main Content Canvas
                    RECT body_rc{sb_w, tb_h, w, h - st_h};
                    SetDCBrushColor(dc, app->pal.bg);
                    FillRect(dc, &body_rc, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

                    if (app->view_mode == ViewMode::Dashboard) {
                        const int rx = sb_w + 14;
                        const int ry = tb_h + 14;
                        const int rw = std::max(460, w - sb_w - 28);

                        // 3 GDI+ antialiased Donut KPI cards
                        RECT kpi_rc{rx, ry, rx + rw, ry + MainApp::KPI_H};
                        aoni::gui::paint_dashboard_cards(dc, kpi_rc, app->pal, app->dash_metrics);

                        // Modern flat icon toolbar strip
                        aoni::gui::paint_toolbar_strip(dc, app->dash_tb_rc, app->pal, &app->dash_tb_div_x, 1);

                        // Section headers above lower Detail / Runs / Logs split pane
                        SetTextColor(dc, app->pal.ink);
                        old_f = SelectObject(dc, app->font_bold);
                        RECT lh1{rx, app->dash_lower_y - 22, rx + app->dash_left_col_w, app->dash_lower_y - 2};
                        DrawTextW(dc, L"Detalles e historial de la tarea", -1, &lh1, DT_SINGLELINE | DT_VCENTER);
                        RECT lh2{app->dash_right_col_x, app->dash_lower_y - 22, rx + rw, app->dash_lower_y - 2};
                        DrawTextW(dc, L"Logs de la ejecución", -1, &lh2, DT_SINGLELINE | DT_VCENTER);
                        SelectObject(dc, old_f);
                    } else if (app->view_mode == ViewMode::Explorer) {
                        aoni::gui::paint_toolbar_strip(
                            dc, app->exp_tb_rc, app->pal,
                            app->exp_tb_div_x > 0 ? &app->exp_tb_div_x : nullptr,
                            app->exp_tb_div_x > 0 ? 1 : 0);
                        app->paint_exp_splitter(dc, app->exp_split1_rc, 1);
                        app->paint_exp_splitter(dc, app->exp_split2_rc, 2);
                    } else if (app->view_mode == ViewMode::Destinations) {
                        aoni::gui::paint_toolbar_strip(dc, app->dest_tb_rc, app->pal, app->dest_tb_divs, 3);
                    }

                    // 4. Bottom Status Bar
                    RECT bot_div{0, h - st_h, w, h - st_h + 1};
                    SetDCBrushColor(dc, app->pal.border);
                    FillRect(dc, &bot_div, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
                    RECT bot_rc{0, h - st_h + 1, w, h};
                    SetDCBrushColor(dc, app->pal.bar);
                    FillRect(dc, &bot_rc, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

                    BitBlt(screen_dc, 0, 0, w, h, dc, 0, 0, SRCCOPY);
                    SelectObject(dc, old_bmp);
                    DeleteObject(bmp);
                    DeleteDC(dc);
                }
            }
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_DRAWITEM: {
            if (!app) break;
            auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
            int id = static_cast<int>(dis->CtlID);
            using aoni::gui::FlatBtnVariant;
            using aoni::gui::ToolbarTone;
            using aoni::gui::UiIcon;

            // Sidebar main items with vector icons
            switch (id) {
                case ID_BTN_NAV_DASH:
                    aoni::gui::paint_sidebar_icon_item(*dis, app->pal, UiIcon::Dashboard, app->view_mode == ViewMode::Dashboard, app->font_ui, app->font_bold);
                    return TRUE;
                case ID_BTN_NAV_EXPLORER:
                    aoni::gui::paint_sidebar_icon_item(*dis, app->pal, UiIcon::Explorer, app->view_mode == ViewMode::Explorer, app->font_ui, app->font_bold);
                    return TRUE;
                case ID_BTN_NAV_DESTS:
                    aoni::gui::paint_sidebar_icon_item(*dis, app->pal, UiIcon::Destinations, app->view_mode == ViewMode::Destinations, app->font_ui, app->font_bold);
                    return TRUE;
                case ID_BTN_RUN_IMPORT:
                    aoni::gui::paint_sidebar_icon_item(*dis, app->pal, UiIcon::Import, false, app->font_ui, app->font_bold);
                    return TRUE;
                case ID_BTN_RUN_EXPORT:
                    aoni::gui::paint_sidebar_icon_item(*dis, app->pal, UiIcon::Export, false, app->font_ui, app->font_bold);
                    return TRUE;
                case ID_BTN_NOTIFICATIONS:
                    aoni::gui::paint_sidebar_icon_item(*dis, app->pal, UiIcon::Bell, false, app->font_ui, app->font_bold);
                    return TRUE;
                case ID_BTN_SAVE_LOG:
                    aoni::gui::paint_inline_icon_button(*dis, app->pal, UiIcon::Save, app->font_tb);
                    return TRUE;
                // Dashboard toolbar (icon above text)
                case ID_BTN_TASK_NEW:
                    aoni::gui::paint_toolbar_icon_button(*dis, app->pal, UiIcon::PlusCircle, ToolbarTone::Primary, app->font_tb, app->font_tb_bold);
                    return TRUE;
                case ID_BTN_TASK_RUN:
                    aoni::gui::paint_toolbar_icon_button(*dis, app->pal, UiIcon::Play, ToolbarTone::Normal, app->font_tb, app->font_tb_bold);
                    return TRUE;
                case ID_BTN_TASK_CANCEL:
                    aoni::gui::paint_toolbar_icon_button(*dis, app->pal, UiIcon::StopCircle, ToolbarTone::Danger, app->font_tb, app->font_tb_bold);
                    return TRUE;
                case ID_BTN_TASK_EDIT:
                    aoni::gui::paint_toolbar_icon_button(*dis, app->pal, UiIcon::Edit, ToolbarTone::Normal, app->font_tb, app->font_tb_bold);
                    return TRUE;
                case ID_BTN_TASK_DUP:
                    aoni::gui::paint_toolbar_icon_button(*dis, app->pal, UiIcon::Copy, ToolbarTone::Normal, app->font_tb, app->font_tb_bold);
                    return TRUE;
                case ID_BTN_TASK_DEL:
                    aoni::gui::paint_toolbar_icon_button(*dis, app->pal, UiIcon::Trash, ToolbarTone::Danger, app->font_tb, app->font_tb_bold);
                    return TRUE;
                case ID_BTN_RESET_FILTER:
                    aoni::gui::paint_toolbar_icon_button(*dis, app->pal, UiIcon::FilterClear, ToolbarTone::Normal, app->font_tb, app->font_tb_bold);
                    return TRUE;
                // Explorer toolbar (icon above text)
                case ID_BTN_EXP_REFRESH:
                    aoni::gui::paint_toolbar_icon_button(*dis, app->pal, UiIcon::Refresh, ToolbarTone::Normal, app->font_tb, app->font_tb_bold);
                    return TRUE;
                case ID_BTN_EXP_NEWREPO:
                    aoni::gui::paint_toolbar_icon_button(*dis, app->pal, UiIcon::FolderPlus, ToolbarTone::Primary, app->font_tb, app->font_tb_bold);
                    return TRUE;
                case ID_BTN_EXP_DIFF:
                    aoni::gui::paint_toolbar_icon_button(*dis, app->pal, UiIcon::Diff, ToolbarTone::Normal, app->font_tb, app->font_tb_bold);
                    return TRUE;
                case ID_BTN_EXP_MOUNT: {
                    bool mounted = (app->webdav_mount && app->webdav_mount->is_running());
                    aoni::gui::paint_toolbar_icon_button(
                        *dis, app->pal, UiIcon::HardDrive,
                        mounted ? ToolbarTone::Danger : ToolbarTone::Normal,
                        app->font_tb, app->font_tb_bold);
                    return TRUE;
                }
                case ID_BTN_EXP_OPEN:
                    aoni::gui::paint_toolbar_icon_button(*dis, app->pal, UiIcon::ExternalLink, ToolbarTone::Normal, app->font_tb, app->font_tb_bold);
                    return TRUE;
                case ID_BTN_EXP_RESTORE_SEL:
                    aoni::gui::paint_toolbar_icon_button(*dis, app->pal, UiIcon::RestoreItem, ToolbarTone::Normal, app->font_tb, app->font_tb_bold);
                    return TRUE;
                case ID_BTN_EXP_RESTORE_ALL:
                    aoni::gui::paint_toolbar_icon_button(*dis, app->pal, UiIcon::RestoreAll, ToolbarTone::Normal, app->font_tb, app->font_tb_bold);
                    return TRUE;
                // Destinations toolbar (icon above text)
                case ID_BTN_DEST_NEW:
                    aoni::gui::paint_toolbar_icon_button(*dis, app->pal, UiIcon::FolderPlus, ToolbarTone::Primary, app->font_tb, app->font_tb_bold);
                    return TRUE;
                case ID_BTN_DEST_CHECK:
                    aoni::gui::paint_toolbar_icon_button(*dis, app->pal, UiIcon::ShieldCheck, ToolbarTone::Normal, app->font_tb, app->font_tb_bold);
                    return TRUE;
                case ID_BTN_DEST_CHECK_SAMPLE:
                    aoni::gui::paint_toolbar_icon_button(*dis, app->pal, UiIcon::SampleCheck, ToolbarTone::Normal, app->font_tb, app->font_tb_bold);
                    return TRUE;
                case ID_BTN_DEST_COMPACT:
                    aoni::gui::paint_toolbar_icon_button(*dis, app->pal, UiIcon::Compact, ToolbarTone::Normal, app->font_tb, app->font_tb_bold);
                    return TRUE;
                case ID_BTN_DEST_KEY:
                    aoni::gui::paint_toolbar_icon_button(*dis, app->pal, UiIcon::Key, ToolbarTone::Normal, app->font_tb, app->font_tb_bold);
                    return TRUE;
                case ID_BTN_DEST_NET:
                    aoni::gui::paint_toolbar_icon_button(*dis, app->pal, UiIcon::NetworkUser, ToolbarTone::Normal, app->font_tb, app->font_tb_bold);
                    return TRUE;
                case ID_BTN_DEST_DEL:
                    aoni::gui::paint_toolbar_icon_button(*dis, app->pal, UiIcon::Trash, ToolbarTone::Danger, app->font_tb, app->font_tb_bold);
                    return TRUE;
                default:
                    break;
            }

            FlatBtnVariant var = FlatBtnVariant::Secondary;
            bool active_tab = false;

            if (id == ID_BTN_FLT_ALL) {
                var = FlatBtnVariant::SidebarSub;
                active_tab = (app->view_mode == ViewMode::Dashboard && app->task_filter == TaskFilter::All);
            } else if (id == ID_BTN_FLT_ISSUES) {
                var = FlatBtnVariant::SidebarSub;
                active_tab = (app->view_mode == ViewMode::Dashboard && app->task_filter == TaskFilter::Issues);
            } else if (id == ID_BTN_FLT_STALE) {
                var = FlatBtnVariant::SidebarSub;
                active_tab = (app->view_mode == ViewMode::Dashboard && app->task_filter == TaskFilter::Stale48h);
            } else if (id == ID_BTN_FLT_SCHED) {
                var = FlatBtnVariant::SidebarSub;
                active_tab = (app->view_mode == ViewMode::Dashboard && app->task_filter == TaskFilter::Scheduled);
            } else if (id == ID_BTN_SERVICE) {
                var = app->service_running_cached ? FlatBtnVariant::TopBarPrimary : FlatBtnVariant::TopBarGhost;
            } else if (id == ID_BTN_OPTIONS) {
                aoni::gui::paint_topbar_icon_button(*dis, app->pal, UiIcon::Settings);
                return TRUE;
            }
            aoni::gui::paint_flat_button(*dis, app->pal, var, active_tab, app->font_ui, app->font_bold);
            return TRUE;
        }

        case WM_CTLCOLORSTATIC: {
            if (!app) break;
            HDC dc = reinterpret_cast<HDC>(wp);
            HWND ctrl = reinterpret_cast<HWND>(lp);
            if (ctrl == app->status_bar || ctrl == app->status_counters) {
                SetTextColor(dc, app->pal.muted);
                SetBkColor(dc, app->pal.bar);
                return reinterpret_cast<LRESULT>(app->br_bar);
            }
            if (ctrl == app->edit_task_detail || ctrl == app->edit_exp_preview || ctrl == app->edit_run_logs) {
                SetTextColor(dc, app->pal.ink);
                SetBkColor(dc, app->pal.surface);
                return reinterpret_cast<LRESULT>(app->br_surface);
            }
            SetTextColor(dc, app->pal.ink);
            SetBkColor(dc, app->pal.bg);
            return reinterpret_cast<LRESULT>(app->br_bg);
        }

        case WM_CTLCOLOREDIT: {
            if (!app) break;
            HDC dc = reinterpret_cast<HDC>(wp);
            SetTextColor(dc, app->pal.ink);
            SetBkColor(dc, app->pal.surface);
            return reinterpret_cast<LRESULT>(app->br_surface);
        }

        case WM_SIZE:
            if (app && wp != SIZE_MINIMIZED) app->layout(LOWORD(lp), HIWORD(lp));
            return 0;

        case WM_APP_TRAY:
            if (!app) break;
            if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) {
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
            } else if (lp == WM_RBUTTONUP) {
                HMENU menu = CreatePopupMenu();
                AppendMenuW(menu, MF_STRING, ID_TRAY_SHOW, L"Abrir AoniBackup");
                AppendMenuW(menu, MF_STRING, ID_TRAY_ABOUT, L"Acerca de AoniBackup...\tF1");
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                AppendMenuW(menu, MF_STRING, ID_TRAY_QUIT, L"Salir de AoniBackup");
                POINT pt{};
                GetCursorPos(&pt);
                SetForegroundWindow(hwnd);
                TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
                DestroyMenu(menu);
            }
            return 0;

        case WM_NOTIFY: {
            if (!app) break;
            auto* hdr = reinterpret_cast<NMHDR*>(lp);
            if (hdr->idFrom == ID_LV_TASKS && hdr->code == NM_CUSTOMDRAW) {
                auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(lp);
                if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
                if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) return CDRF_NOTIFYSUBITEMDRAW | CDRF_NOTIFYPOSTPAINT;
                if (cd->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM)) {
                    size_t row = static_cast<size_t>(cd->nmcd.dwItemSpec);
                    bool selected = (cd->nmcd.uItemState & CDIS_SELECTED) != 0;
                    COLORREF row_bg = selected ? app->pal.surface_hover : app->pal.surface;
                    cd->clrTextBk = row_bg;
                    SelectObject(cd->nmcd.hdc, app->font_ui);
                    if (row < app->visible_row_indices.size()) {
                        const auto& rv = app->all_row_views[app->visible_row_indices[row]];
                        if (cd->iSubItem == 0) {
                            cd->clrText = app->pal.accent;
                            SelectObject(cd->nmcd.hdc, app->font_bold);
                            return CDRF_NEWFONT | CDRF_NOTIFYPOSTPAINT;
                        }
                        if (cd->iSubItem == 3) {
                            RECT sub_rc{};
                            ListView_GetSubItemRect(hdr->hwndFrom, static_cast<int>(row), 3, LVIR_BOUNDS, &sub_rc);
                            aoni::gui::paint_sparkline_cell(cd->nmcd.hdc, sub_rc, app->pal, rv.history_slots, row_bg);
                            return CDRF_SKIPDEFAULT;
                        }
                        if (cd->iSubItem == 4) {
                            if (rv.status_label == "success") cd->clrText = app->pal.ok_text;
                            else if (rv.status_label == "partial") cd->clrText = app->pal.warn_text;
                            else if (rv.status_label == "failed") cd->clrText = app->pal.err_text;
                            else if (rv.status_label == "Respaldando..." || rv.status_label == "running") cd->clrText = app->pal.accent;
                            else cd->clrText = app->pal.muted;
                            return CDRF_NEWFONT;
                        }
                        if (cd->iSubItem == 5 && rv.errors_count > 0) {
                            cd->clrText = app->pal.err_text;
                            SelectObject(cd->nmcd.hdc, app->font_bold);
                            return CDRF_NEWFONT;
                        }
                        if (cd->iSubItem == 1 || cd->iSubItem == 6) {
                            cd->clrText = app->pal.muted;
                            return CDRF_NEWFONT;
                        }
                    }
                    cd->clrText = app->pal.ink;
                    return CDRF_NEWFONT;
                }
                if (cd->nmcd.dwDrawStage == CDDS_ITEMPOSTPAINT) {
                    RECT row_rc{};
                    if (ListView_GetItemRect(hdr->hwndFrom, static_cast<int>(cd->nmcd.dwItemSpec), &row_rc, LVIR_BOUNDS)) {
                        RECT sep{row_rc.left, row_rc.bottom - 1, row_rc.right, row_rc.bottom};
                        SetDCBrushColor(cd->nmcd.hdc, aoni::gui::blend_color(app->pal.surface, app->pal.border, 0.65f));
                        FillRect(cd->nmcd.hdc, &sep, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
                    }
                    return CDRF_DODEFAULT;
                }
                if (cd->nmcd.dwDrawStage == (CDDS_ITEMPOSTPAINT | CDDS_SUBITEM) && cd->iSubItem == 0) {
                    size_t row = static_cast<size_t>(cd->nmcd.dwItemSpec);
                    if (row < app->visible_row_indices.size()) {
                        const auto& rv = app->all_row_views[app->visible_row_indices[row]];
                        RECT sub_rc{};
                        ListView_GetSubItemRect(hdr->hwndFrom, static_cast<int>(row), 0, LVIR_BOUNDS, &sub_rc);
                        aoni::gui::paint_status_strip_cell(cd->nmcd.hdc, sub_rc, rv.strip_color);
                    }
                    return CDRF_DODEFAULT;
                }
                return CDRF_DODEFAULT;
            } else if (hdr->idFrom == ID_LV_RUNS && hdr->code == NM_CUSTOMDRAW) {
                auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(lp);
                if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
                if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) return CDRF_NOTIFYSUBITEMDRAW;
                if (cd->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM)) {
                    if (cd->iSubItem == 1) {
                        wchar_t buf[64]{};
                        ListView_GetItemText(hdr->hwndFrom, static_cast<int>(cd->nmcd.dwItemSpec), 1, buf, 64);
                        std::wstring s(buf);
                        if (s == L"success") cd->clrText = app->pal.ok_text;
                        else if (s == L"partial") cd->clrText = app->pal.warn_text;
                        else if (s == L"failed") cd->clrText = app->pal.err_text;
                        else if (s == L"running") cd->clrText = app->pal.accent;
                        else cd->clrText = app->pal.muted;
                    } else {
                        cd->clrText = app->pal.ink;
                    }
                    cd->clrTextBk = app->pal.surface;
                    return CDRF_NEWFONT;
                }
                return CDRF_DODEFAULT;
            } else if (hdr->idFrom == ID_LV_TASKS && hdr->code == LVN_ITEMCHANGED) {
                if (!app->suppress_task_sel) {
                    auto* nm = reinterpret_cast<NMLISTVIEW*>(lp);
                    if ((nm->uNewState & LVIS_SELECTED) && nm->iItem >= 0 && static_cast<size_t>(nm->iItem) < app->visible_row_indices.size()) {
                        const auto& rv = app->all_row_views[app->visible_row_indices[static_cast<size_t>(nm->iItem)]];
                        app->selected_task_id = rv.task_id;
                        app->refresh_task_detail_pane();
                        EnableWindow(app->btn_task_run, TRUE);
                        EnableWindow(app->btn_task_edit, TRUE);
                        EnableWindow(app->btn_task_del, TRUE);
                    }
                }
            } else if (hdr->idFrom == ID_LV_TASKS && hdr->code == NM_DBLCLK) {
                SendMessageW(hwnd, WM_COMMAND, ID_BTN_TASK_EDIT, 0);
            } else if (hdr->idFrom == ID_LV_RUNS && hdr->code == LVN_ITEMCHANGED) {
                auto* nm = reinterpret_cast<NMLISTVIEW*>(lp);
                if ((nm->uNewState & LVIS_SELECTED) && nm->iItem >= 0 && static_cast<size_t>(nm->iItem) < app->task_runs_idx.size()) {
                    app->show_run_logs(app->runs[app->task_runs_idx[static_cast<size_t>(nm->iItem)]]);
                }
            } else if (hdr->idFrom == ID_LV_EXP_SNAPS && hdr->code == LVN_ITEMCHANGED) {
                auto* nm = reinterpret_cast<NMLISTVIEW*>(lp);
                if (!app->suppress_exp_snap_sel &&
                    (nm->uNewState & LVIS_SELECTED) && !(nm->uOldState & LVIS_SELECTED) &&
                    nm->iItem >= 0 && static_cast<size_t>(nm->iItem) < app->exp_snaps.size()) {
                    app->load_explorer_files_async(app->exp_repo_id, app->exp_snaps[static_cast<size_t>(nm->iItem)].id);
                }
            } else if (hdr->idFrom == ID_LV_EXP_FILES && hdr->code == LVN_GETDISPINFOW) {
                auto* di = reinterpret_cast<NMLVDISPINFOW*>(lp);
                size_t row = static_cast<size_t>(di->item.iItem);
                if (row < app->exp_filtered.size() && (di->item.mask & LVIF_TEXT)) {
                    const auto& e = app->exp_files[app->exp_filtered[row]];
                    if (di->item.iSubItem == 0) {
                        app->exp_cache_text = aoni::utf8_to_wide((e.is_dir ? "[DIR] " : "") + e.path);
                    } else {
                        app->exp_cache_text = e.is_dir ? L"" : aoni::utf8_to_wide(fmt_bytes(e.size));
                    }
                    di->item.pszText = app->exp_cache_text.data();
                }
            } else if (hdr->idFrom == ID_LV_EXP_FILES && hdr->code == LVN_ITEMCHANGED) {
                auto* nm = reinterpret_cast<NMLISTVIEW*>(lp);
                if ((nm->uNewState & LVIS_SELECTED) && nm->iItem >= 0 && static_cast<size_t>(nm->iItem) < app->exp_filtered.size()) {
                    const auto& e = app->exp_files[app->exp_filtered[static_cast<size_t>(nm->iItem)]];
                    if (!e.is_dir) app->preview_file_async(e.path);
                }
            } else if (hdr->idFrom == ID_LV_EXP_FILES && hdr->code == NM_DBLCLK) {
                int sel = ListView_GetNextItem(app->lv_exp_files, -1, LVNI_SELECTED);
                if (sel >= 0 && static_cast<size_t>(sel) < app->exp_filtered.size()) {
                    const auto& e = app->exp_files[app->exp_filtered[static_cast<size_t>(sel)]];
                    if (!e.is_dir) app->open_file_ephemeral_async(e.path);
                }
            } else if (hdr->idFrom == ID_TV_EXP_TREE && hdr->code == TVN_ITEMEXPANDINGW) {
                auto* pnmtv = reinterpret_cast<NMTREEVIEWW*>(lp);
                if (pnmtv->action == TVE_EXPAND && pnmtv->itemNew.lParam != 0) {
                    auto* node = reinterpret_cast<MainApp::ExpTreeNode*>(pnmtv->itemNew.lParam);
                    if (app->tree_node_alive(node)) {
                        app->expand_tree_node_async(node, 0);
                    }
                }
            } else if (hdr->idFrom == ID_TV_EXP_TREE && hdr->code == TVN_SELCHANGEDW) {
                auto* pnmtv = reinterpret_cast<NMTREEVIEWW*>(lp);
                if (pnmtv->itemNew.lParam != 0) {
                    auto* node = reinterpret_cast<MainApp::ExpTreeNode*>(pnmtv->itemNew.lParam);
                    if (app->tree_node_alive(node)) {
                        if (!node->entry.is_dir) {
                            app->preview_file_async(node->entry.path);
                        } else {
                            std::wstring info = L"Carpeta: " + aoni::utf8_to_wide(node->entry.path) +
                                L"\r\n\r\nHacé clic en \"Restaurar selección\" para restaurar esta carpeta completa, "
                                L"o expandila para navegar su contenido.";
                            SetWindowTextW(app->edit_exp_preview, info.c_str());
                        }
                    }
                }
            } else if (hdr->idFrom == ID_TV_EXP_TREE && hdr->code == NM_DBLCLK) {
                if (auto e = app->selected_explorer_entry(); e && !e->is_dir) {
                    app->open_file_ephemeral_async(e->path);
                }
            } else if (hdr->idFrom == ID_TV_EXP_TREE && hdr->code == NM_RCLICK) {
                POINT pt_screen{};
                GetCursorPos(&pt_screen);
                POINT pt_client = pt_screen;
                ScreenToClient(app->tv_exp_tree, &pt_client);
                TVHITTESTINFO ht{};
                ht.pt = pt_client;
                TreeView_HitTest(app->tv_exp_tree, &ht);
                if (ht.hItem && (ht.flags & (TVHT_ONITEM | TVHT_ONITEMRIGHT | TVHT_ONITEMINDENT))) {
                    TVITEMW tvi{};
                    tvi.mask = TVIF_HANDLE | TVIF_PARAM;
                    tvi.hItem = ht.hItem;
                    if (TreeView_GetItem(app->tv_exp_tree, &tvi) && tvi.lParam != 0) {
                        TreeView_SelectItem(app->tv_exp_tree, ht.hItem);
                        app->show_explorer_context_menu(pt_screen, true, ht.hItem);
                    }
                }
                return 1;
            } else if (hdr->idFrom == ID_LV_EXP_FILES && hdr->code == NM_RCLICK) {
                POINT pt_screen{};
                GetCursorPos(&pt_screen);
                POINT pt_client = pt_screen;
                ScreenToClient(app->lv_exp_files, &pt_client);
                LVHITTESTINFO ht{};
                ht.pt = pt_client;
                ListView_HitTest(app->lv_exp_files, &ht);
                if (ht.iItem >= 0) {
                    ListView_SetItemState(app->lv_exp_files, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
                    ListView_SetItemState(app->lv_exp_files, ht.iItem, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
                    app->show_explorer_context_menu(pt_screen, false, nullptr);
                }
                return 1;
            }
            return 0;
        }

        case WM_COMMAND: {
            if (!app) break;
            int id = LOWORD(wp);
            int code = HIWORD(wp);

            if (id == ID_BTN_NAV_DASH) {
                app->set_view_mode(ViewMode::Dashboard);
            } else if (id == ID_BTN_FLT_ALL) {
                app->task_filter = TaskFilter::All;
                app->set_view_mode(ViewMode::Dashboard);
                app->refresh_tasks_lv();
            } else if (id == ID_BTN_FLT_ISSUES) {
                app->task_filter = TaskFilter::Issues;
                app->set_view_mode(ViewMode::Dashboard);
                app->refresh_tasks_lv();
            } else if (id == ID_BTN_FLT_STALE) {
                app->task_filter = TaskFilter::Stale48h;
                app->set_view_mode(ViewMode::Dashboard);
                app->refresh_tasks_lv();
            } else if (id == ID_BTN_FLT_SCHED) {
                app->task_filter = TaskFilter::Scheduled;
                app->set_view_mode(ViewMode::Dashboard);
                app->refresh_tasks_lv();
            } else if (id == ID_BTN_RESET_FILTER) {
                app->task_filter = TaskFilter::All;
                SetWindowTextW(app->edit_task_search, L"");
                app->refresh_tasks_lv();
                InvalidateRect(app->btn_flt_all, nullptr, FALSE);
                InvalidateRect(app->btn_flt_issues, nullptr, FALSE);
                InvalidateRect(app->btn_flt_stale, nullptr, FALSE);
                InvalidateRect(app->btn_flt_sched, nullptr, FALSE);
            } else if (id == ID_EDIT_TASK_SEARCH && code == EN_CHANGE) {
                app->refresh_tasks_lv();
            } else if (id == ID_BTN_NAV_EXPLORER) {
                app->set_view_mode(ViewMode::Explorer);
            } else if (id == ID_BTN_NAV_DESTS) {
                app->set_view_mode(ViewMode::Destinations);
            } else if (id == ID_BTN_THEME) {
                bool next_dark = !app->dark_mode;
                aoni::gui::set_dark_mode(next_dark);
                app->apply_theme(next_dark);
            } else if (id == ID_TRAY_SHOW) {
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
            } else if (id == ID_TRAY_ABOUT) {
                // Disabled means another modal dialog is already open: just bring the app forward
                ShowWindow(hwnd, IsIconic(hwnd) || !IsWindowVisible(hwnd) ? SW_RESTORE : SW_SHOW);
                SetForegroundWindow(hwnd);
                if (IsWindowEnabled(hwnd)) aoni::gui::show_about_dialog(hwnd, app->dark_mode);
            } else if (id == ID_TRAY_QUIT) {
                app->allow_exit = true;
                DestroyWindow(hwnd);
            } else if (id == ID_BTN_OPTIONS) {
                const bool svc_mode = aoni::is_service_installed();
                app->autostart_enabled = aoni::gui::get_autostart();
                if (auto res = aoni::gui::show_options_dialog(
                        hwnd, app->font_ui, app->dark_mode, app->autostart_enabled, svc_mode)) {
                    std::string status_msg = "Opciones guardadas.";
                    if (res->dark_mode != app->dark_mode) {
                        aoni::gui::set_dark_mode(res->dark_mode);
                        app->apply_theme(res->dark_mode);
                    }
                    if (res->autostart != app->autostart_enabled) {
                        if (aoni::gui::set_autostart(res->autostart)) {
                            app->autostart_enabled = res->autostart;
                            status_msg = res->autostart
                                ? "Opciones guardadas · Inicio automático activado."
                                : "Opciones guardadas · Inicio automático desactivado.";
                        } else {
                            status_msg = "No se pudo cambiar el inicio automático (verificá permisos).";
                        }
                    }
                    if (res->reset_explorer_panes) {
                        app->exp_snap_w_pref = 0;
                        app->exp_prev_w_pref = 0;
                        aoni::gui::set_explorer_pane_widths(0, 0);
                        app->layout_explorer_panes();
                        if (app->view_mode == ViewMode::Explorer) {
                            RECT area{app->exp_area_x, app->exp_area_y, app->exp_area_x + app->exp_area_w, app->exp_area_y + app->exp_area_h};
                            InvalidateRect(hwnd, &area, FALSE);
                        }
                        status_msg = "Paneles del Explorador restablecidos.";
                    }
                    app->set_status(status_msg);
                }
            } else if (id == ID_BTN_TASK_NEW) {
                auto outcome = aoni::gui::show_task_editor_dialog(
                    hwnd, app->font_ui, std::nullopt, app->repos,
                    [app](HWND parent) { return app->create_repo_flow(parent); });
                if (outcome) {
                    try {
                        aoni::Store store(aoni::Store::default_db_path());
                        store.upsert_task(outcome->task);
                        app->selected_task_id = outcome->task.id;
                        app->set_view_mode(ViewMode::Dashboard);
                        app->reload_db();
                        app->set_status("Tarea \"" + outcome->task.name + "\" creada.");
                        if (outcome->run_immediately) app->run_task_async(outcome->task.id, false);
                    } catch (const std::exception& ex) {
                        MessageBoxW(hwnd, aoni::utf8_to_wide(ex.what()).c_str(), L"Error", MB_ICONERROR);
                    }
                }
            } else if (id == ID_BTN_TASK_EDIT) {
                if (const auto* t = app->find_selected_task()) {
                    auto outcome = aoni::gui::show_task_editor_dialog(
                        hwnd, app->font_ui, *t, app->repos,
                        [app](HWND parent) { return app->create_repo_flow(parent); });
                    if (outcome) {
                        try {
                            aoni::Store store(aoni::Store::default_db_path());
                            store.upsert_task(outcome->task);
                            app->selected_task_id = outcome->task.id;
                            app->reload_db();
                            app->set_status("Tarea \"" + outcome->task.name + "\" actualizada.");
                            if (outcome->run_immediately) app->run_task_async(outcome->task.id, false);
                        } catch (const std::exception& ex) {
                            MessageBoxW(hwnd, aoni::utf8_to_wide(ex.what()).c_str(), L"Error", MB_ICONERROR);
                        }
                    }
                }
            } else if (id == ID_BTN_TASK_DUP) {
                if (const auto* t = app->find_selected_task()) {
                    aoni::TaskConfig copy = *t;
                    std::unordered_set<std::string> used;
                    for (const auto& ex : app->tasks) used.insert(ex.name);
                    std::string base = t->name + " (copia)";
                    std::string cname = base;
                    int n = 2;
                    while (used.count(cname)) cname = base + " " + std::to_string(n++);
                    copy.id = aoni::generate_uuid_v4();
                    copy.name = std::move(cname);
                    copy.created_at = aoni::now_utc_iso();
                    copy.updated_at = copy.created_at;
                    try {
                        aoni::Store store(aoni::Store::default_db_path());
                        store.upsert_task(copy);
                        app->selected_task_id = copy.id;
                        app->reload_db();
                        app->set_status("Tarea duplicada como \"" + copy.name + "\".");
                    } catch (const std::exception& ex) {
                        MessageBoxW(hwnd, aoni::utf8_to_wide(ex.what()).c_str(), L"Error al duplicar", MB_ICONERROR);
                    }
                }
            } else if (id == ID_BTN_SAVE_LOG) {
                int len = GetWindowTextLengthW(app->edit_run_logs);
                if (len > 0) {
                    if (auto dest = aoni::gui::save_text_dialog(hwnd, L"aonibackup-log.txt")) {
                        std::wstring w(static_cast<size_t>(len), L'\0');
                        GetWindowTextW(app->edit_run_logs, w.data(), len + 1);
                        std::string u8 = aoni::wide_to_utf8(w);
                        std::ofstream os(fs::path(aoni::utf8_to_wide(*dest)), std::ios::binary | std::ios::trunc);
                        os.write(u8.data(), static_cast<std::streamsize>(u8.size()));
                        app->set_status("Log guardado en " + *dest);
                    }
                }
            } else if (id == ID_BTN_TASK_RUN) {
                if (const auto* t = app->find_selected_task()) {
                    app->run_task_async(t->id, false);
                }
            } else if (id == ID_BTN_TASK_CANCEL) {
                app->cancel_active_backup.store(true, std::memory_order_relaxed);
                if (app->service_running_cached) {
                    std::thread([]() {
                        aoni::ServiceIpcClient client;
                        std::string err;
                        client.trigger_cancel(err, 1500);
                    }).detach();
                }
                app->set_status("Cancelando backup en curso...");
            } else if (id == ID_BTN_SERVICE) {
                auto st = aoni::query_service_state();
                HMENU menu = CreatePopupMenu();
                std::wstring hdr_lbl = L"Estado: ";
                switch (st) {
                    case aoni::ServiceState::Running: hdr_lbl += L"En ejecución (VSS automático)"; break;
                    case aoni::ServiceState::Stopped: hdr_lbl += L"Instalado (detenido)"; break;
                    case aoni::ServiceState::Pending: hdr_lbl += L"En transición..."; break;
                    default: hdr_lbl += L"No instalado (modo aplicación)"; break;
                }
                AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, hdr_lbl.c_str());
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                if (st == aoni::ServiceState::NotInstalled) {
                    AppendMenuW(menu, MF_STRING, ID_SVC_INSTALL, L"Instalar e iniciar servicio de Windows (Admin)...");
                } else if (st == aoni::ServiceState::Stopped) {
                    AppendMenuW(menu, MF_STRING, ID_SVC_START, L"Iniciar servicio (Admin)...");
                    AppendMenuW(menu, MF_STRING, ID_SVC_UNINSTALL, L"Desinstalar servicio (Admin)...");
                } else {
                    AppendMenuW(menu, MF_STRING, ID_SVC_STOP, L"Detener servicio (Admin)...");
                    AppendMenuW(menu, MF_STRING, ID_SVC_UNINSTALL, L"Desinstalar servicio (Admin)...");
                }
                RECT br{};
                GetWindowRect(app->btn_service, &br);
                TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN, br.left, br.bottom + 2, 0, hwnd, nullptr);
                DestroyMenu(menu);
            } else if (id == ID_SVC_INSTALL) {
                app->run_service_admin_action(L"service-install", "Instalando servicio AoniBackupService");
            } else if (id == ID_SVC_START) {
                app->run_service_admin_action(L"service-start", "Iniciando servicio AoniBackupService");
            } else if (id == ID_SVC_STOP) {
                app->run_service_admin_action(L"service-stop", "Deteniendo servicio AoniBackupService");
            } else if (id == ID_SVC_UNINSTALL) {
                app->run_service_admin_action(L"service-uninstall", "Desinstalando servicio AoniBackupService");
            } else if (id == ID_BTN_TASK_DEL) {
                if (const auto* t = app->find_selected_task()) {
                    std::string tid = t->id, tname = t->name;
                    if (MessageBoxW(hwnd, (L"¿Eliminar la tarea \"" + aoni::utf8_to_wide(tname) + L"\"?").c_str(), L"Confirmar", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                        aoni::Store store(aoni::Store::default_db_path());
                        store.delete_task(tid);
                        app->selected_task_id.clear();
                        app->reload_db();
                    }
                }
            } else if (id == ID_BTN_DEST_NEW || id == ID_BTN_EXP_NEWREPO) {
                if (auto r = app->create_repo_flow(hwnd)) {
                    if (app->view_mode == ViewMode::Explorer) app->load_explorer_snapshots_async(r->id, true);
                }
            } else if (id == ID_BTN_DEST_CHECK || id == ID_BTN_DEST_CHECK_SAMPLE) {
                int sel = ListView_GetNextItem(app->lv_dests, -1, LVNI_SELECTED);
                if (sel >= 0 && static_cast<size_t>(sel) < app->repos.size()) {
                    bool sample_data = (id == ID_BTN_DEST_CHECK_SAMPLE);
                    std::string rid = app->repos[static_cast<size_t>(sel)].id;
                    std::string rname = app->repos[static_cast<size_t>(sel)].name;
                    app->set_status(sample_data
                        ? "Verificando integridad y 10% de bloques de \"" + rname + "\"..."
                        : "Verificando integridad de \"" + rname + "\"...");
                    ++app->busy_operations;
                    std::thread([app, hwnd, rid, rname, sample_data]() {
                        try {
                            auto repo = app->get_or_open_repo_cached(rid, true);
                            auto rep = repo->check(sample_data, sample_data ? 10 : 100);
                            post_ui(hwnd, [app, rname, rep, sample_data]() {
                                if (rep.ok) {
                                    std::string msg = "Integridad OK en \"" + rname + "\" (" +
                                        std::to_string(rep.snapshots_checked) + " snapshots";
                                    if (sample_data) msg += ", " + std::to_string(rep.chunks_checked) + " bloques";
                                    msg += " en " + fmt_ms(static_cast<double>(rep.duration_ms)) + ")";
                                    app->set_status(msg);
                                } else if (rep.locked) {
                                    app->set_status("No se pudo verificar \"" + rname +
                                        "\": está en uso por otro proceso o equipo. Probá de nuevo más tarde.");
                                } else {
                                    app->set_status("Error de integridad en \"" + rname + "\"");
                                    MessageBoxW(app->hwnd, aoni::utf8_to_wide(rep.details).c_str(), L"Error de integridad", MB_ICONERROR);
                                }
                            });
                        } catch (const std::exception& ex) {
                            std::string err = ex.what();
                            post_ui(hwnd, [app, err]() { app->set_status("Error al verificar: " + err); });
                        }
                        --app->busy_operations;
                    }).detach();
                }
            } else if (id == ID_BTN_DEST_NET) {
                app->edit_destination_account();
            } else if (id == ID_BTN_DEST_KEY) {
                app->show_destination_key();
            } else if (id == ID_BTN_DEST_COMPACT) {
                int sel = ListView_GetNextItem(app->lv_dests, -1, LVNI_SELECTED);
                if (sel >= 0 && static_cast<size_t>(sel) < app->repos.size()) {
                    std::string rid = app->repos[static_cast<size_t>(sel)].id;
                    std::string rname = app->repos[static_cast<size_t>(sel)].name;
                    app->set_status("Compactando packs fragmentados en \"" + rname + "\"...");
                    ++app->busy_operations;
                    std::thread([app, hwnd, rid, rname]() {
                        try {
                            auto repo = app->get_or_open_repo_cached(rid, true);
                            auto rep = repo->compact(0.35);
                            {
                                std::lock_guard<std::mutex> lk(app->repo_cache_mu);
                                app->repo_cache.erase(rid);
                            }
                            post_ui(hwnd, [app, rname, rep]() {
                                app->set_status(
                                    "Compactación OK en \"" + rname + "\": " +
                                    std::to_string(rep.packs_repacked) + " pack(s) reempaquetados, " +
                                    std::to_string(rep.packs_removed_empty) + " vacíos eliminados, " +
                                    fmt_bytes(rep.bytes_reclaimed) + " liberados en " +
                                    fmt_ms(static_cast<double>(rep.duration_ms)));
                            });
                        } catch (const std::exception& ex) {
                            std::string err = ex.what();
                            post_ui(hwnd, [app, err]() { app->set_status("Error al compactar: " + err); });
                        }
                        --app->busy_operations;
                    }).detach();
                }
            } else if (id == ID_BTN_DEST_DEL) {
                int sel = ListView_GetNextItem(app->lv_dests, -1, LVNI_SELECTED);
                if (sel >= 0 && static_cast<size_t>(sel) < app->repos.size()) {
                    const auto& r = app->repos[static_cast<size_t>(sel)];
                    if (MessageBoxW(hwnd, (L"¿Quitar destino \"" + aoni::utf8_to_wide(r.name) + L"\"? (No borra archivos del disco)").c_str(), L"Confirmar", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                        aoni::Store store(aoni::Store::default_db_path());
                        store.delete_repository(r.id);
                        app->reload_db();
                    }
                }
            } else if (id == ID_CB_EXP_REPO && code == CBN_SELCHANGE) {
                int sel = static_cast<int>(SendMessageW(app->cb_exp_repo, CB_GETCURSEL, 0, 0));
                if (sel >= 0 && static_cast<size_t>(sel) < app->repos.size()) {
                    app->load_explorer_snapshots_async(app->repos[static_cast<size_t>(sel)].id, false);
                }
            } else if (id == ID_BTN_EXP_REFRESH) {
                if (!app->exp_repo_id.empty()) app->load_explorer_snapshots_async(app->exp_repo_id, true);
            } else if (id == ID_EDIT_EXP_SEARCH && code == EN_CHANGE) {
                app->rebuild_exp_filter();
            } else if (id == ID_BTN_EXP_DIFF) {
                if (app->exp_repo_id.empty() || app->exp_snaps.size() < 2) {
                    app->set_status("Se necesitan al menos 2 snapshots en este destino para comparar.");
                } else {
                    int sel = ListView_GetNextItem(app->lv_exp_snaps, -1, LVNI_SELECTED);
                    if (sel < 0) sel = 0;
                    size_t target_idx = static_cast<size_t>(sel);
                    size_t base_idx = (target_idx + 1 < app->exp_snaps.size()) ? (target_idx + 1) : (target_idx - 1);
                    std::string rid = app->exp_repo_id;
                    std::string base_id = app->exp_snaps[base_idx].id;
                    std::string target_id = app->exp_snaps[target_idx].id;
                    app->set_status("Comparando snapshots...");
                    std::thread([app, hwnd, rid, base_id, target_id]() {
                        try {
                            auto repo = app->get_or_open_repo_cached(rid, false);
                            auto rep = repo->diff_snapshots(base_id, target_id);
                            post_ui(hwnd, [app, hwnd, rep = std::move(rep)]() {
                                app->set_status(
                                    "Diff listo: +" + std::to_string(rep.added) +
                                    " ~" + std::to_string(rep.modified) +
                                    " -" + std::to_string(rep.removed));
                                aoni::gui::show_snapshot_diff_dialog(hwnd, app->font_ui, app->font_mono, rep);
                            });
                        } catch (const std::exception& ex) {
                            std::string err = ex.what();
                            post_ui(hwnd, [app, err]() { app->set_status("Error al comparar: " + err); });
                        }
                    }).detach();
                }
            } else if (id == ID_BTN_EXP_MOUNT) {
                if (app->webdav_mount && app->webdav_mount->is_running()) {
                    app->webdav_mount->stop();
                    app->webdav_mount.reset();
                    SetWindowTextW(app->btn_exp_mount, L"Montar");
                    InvalidateRect(app->btn_exp_mount, nullptr, FALSE);
                    app->set_status("Unidad virtual WebDAV desmontada.");
                } else if (!app->exp_repo_id.empty() && !app->exp_snap_id.empty()) {
                    std::string rid = app->exp_repo_id;
                    std::string sid = app->exp_snap_id;
                    EnableWindow(app->btn_exp_mount, FALSE);
                    app->set_status("Montando snapshot como unidad virtual (solo lectura)...");
                    std::thread([app, hwnd, rid, sid]() {
                        try {
                            auto repo = app->get_or_open_repo_cached(rid, false);
                            auto mnt = std::make_unique<aoni::WebDavMount>();
                            mnt->start(repo, sid, 0);
                            std::string unc = mnt->unc_path();
                            auto* raw_mnt = mnt.release();
                            post_ui(hwnd, [app, raw_mnt, unc]() {
                                if (app->webdav_mount) app->webdav_mount->stop();
                                app->webdav_mount.reset(raw_mnt);
                                EnableWindow(app->btn_exp_mount, TRUE);
                                SetWindowTextW(app->btn_exp_mount, L"Desmontar");
                                InvalidateRect(app->btn_exp_mount, nullptr, FALSE);
                                app->set_status("Montado (solo lectura): " + unc);
                                ShellExecuteW(nullptr, L"open", aoni::utf8_to_wide(unc).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                            });
                        } catch (const std::exception& ex) {
                            std::string err = ex.what();
                            post_ui(hwnd, [app, err]() {
                                EnableWindow(app->btn_exp_mount, TRUE);
                                app->set_status("Error al montar: " + err);
                            });
                        }
                    }).detach();
                } else {
                    app->set_status("Seleccioná un destino y un snapshot para montar.");
                }
            } else if (id == ID_BTN_EXP_OPEN) {
                if (auto e = app->selected_explorer_entry(); e && !e->is_dir) {
                    app->open_file_ephemeral_async(e->path);
                }
            } else if (id == ID_BTN_EXP_RESTORE_SEL || id == ID_BTN_EXP_RESTORE_ALL) {
                if (!app->exp_repo_id.empty() && !app->exp_snap_id.empty()) {
                    std::string sub;
                    if (id == ID_BTN_EXP_RESTORE_SEL) {
                        if (auto e = app->selected_explorer_entry()) {
                            sub = e->path;
                        } else {
                            return 0;
                        }
                    }
                    if (auto opts = aoni::gui::show_restore_options_dialog(hwnd, app->font_ui, app->exp_snap_id, sub)) {
                        std::string rid = app->exp_repo_id, sid = app->exp_snap_id, dpath = opts->destination;
                        aoni::RestoreOverwrite overwrite = opts->overwrite;
                        const char* mode_lbl = (overwrite == aoni::RestoreOverwrite::Always)
                            ? "sobrescribiendo todo"
                            : ((overwrite == aoni::RestoreOverwrite::IfChanged) ? "solo modificados" : "sin sobrescribir");
                        app->set_status(std::string("Restaurando archivos (") + mode_lbl + ")...");
                        ++app->busy_operations;
                        std::thread([app, hwnd, rid, sid, sub, dpath, overwrite, mode_lbl]() {
                            try {
                                auto repo = app->get_or_open_repo_cached(rid, false);
                                auto rep = repo->restore(sid, sub, fs::path(aoni::utf8_to_wide(dpath)), overwrite);
                                post_ui(hwnd, [app, rep, mode_lbl]() {
                                    app->set_status("Restaurados " + std::to_string(rep.files_restored) + " elemento(s) (" +
                                                    fmt_bytes(rep.bytes_restored) + ", " + mode_lbl + ") en " + fmt_ms(static_cast<double>(rep.duration_ms)));
                                });
                            } catch (const std::exception& ex) {
                                std::string err = ex.what();
                                post_ui(hwnd, [app, err]() { app->set_status("Error al restaurar: " + err); });
                            }
                            --app->busy_operations;
                        }).detach();
                    }
                }
            } else if (id == ID_BTN_RUN_EXPORT) {
                if (auto dest = aoni::gui::save_json_dialog(hwnd, L"aonibackup-config.json")) {
                    try {
                        aoni::Store store(aoni::Store::default_db_path());
                        auto bundle = store.export_config();
                        nlohmann::json jr = nlohmann::json::array();
                        for (const auto& r : bundle.repositories) jr.push_back(aoni::to_json_repo(r));
                        nlohmann::json jt = nlohmann::json::array();
                        for (const auto& t : bundle.tasks) jt.push_back(aoni::to_json_task(t));
                        nlohmann::json doc = {
                            {"schema_version", bundle.schema_version},
                            {"exported_at", bundle.exported_at},
                            {"sha256", bundle.sha256},
                            {"repositories", jr},
                            {"tasks", jt},
                        };
                        std::ofstream os(fs::path(aoni::utf8_to_wide(*dest)), std::ios::binary | std::ios::trunc);
                        os << doc.dump(2);
                        app->set_status("Configuración exportada sin secretos (SHA-256: " + bundle.sha256.substr(0, 12) + "...).");
                    } catch (const std::exception& ex) {
                        MessageBoxW(hwnd, aoni::utf8_to_wide(ex.what()).c_str(), L"Error al exportar", MB_ICONERROR);
                    }
                }
            } else if (id == ID_BTN_NOTIFICATIONS) {
                try {
                    aoni::Store store(aoni::Store::default_db_path());
                    auto cur = aoni::load_notification_config(store);
                    if (auto updated = aoni::gui::show_notifications_dialog(hwnd, app->font_ui, cur)) {
                        aoni::save_notification_config(store, *updated);
                        app->set_status("Configuración de notificaciones guardada.");
                    }
                } catch (const std::exception& ex) {
                    MessageBoxW(hwnd, aoni::utf8_to_wide(ex.what()).c_str(), L"Error", MB_ICONERROR);
                }
            } else if (id == ID_BTN_RUN_IMPORT) {
                auto run_import_file = [&](const fs::path& src_path) {
                    try {
                        auto res = aoni::ImporterRegistry::default_registry().import_file(src_path);
                        if (res.tasks.empty()) {
                            std::string empty_msg = "No se encontraron tareas para importar en el archivo seleccionado.";
                            if (!res.warnings.empty()) empty_msg += "\n\n" + res.warnings.front();
                            MessageBoxW(hwnd, aoni::utf8_to_wide(empty_msg).c_str(), L"Importar tareas", MB_ICONINFORMATION);
                            return;
                        }
                        auto chosen = aoni::gui::show_import_tasks_dialog(
                            hwnd, app->font_ui, res, app->repos,
                            [app](HWND parent) { return app->create_repo_flow(parent); });
                        if (chosen && !chosen->empty()) {
                            aoni::Store store(aoni::Store::default_db_path());
                            std::unordered_set<std::string> used_names;
                            for (const auto& existing : app->tasks) used_names.insert(existing.name);
                            std::string first_id;
                            for (auto t : *chosen) {
                                t.name = aoni::make_unique_imported_task_name(t.name, used_names);
                                used_names.insert(t.name);
                                store.upsert_task(t);
                                if (first_id.empty()) first_id = t.id;
                            }
                            app->selected_task_id = first_id;
                            app->set_view_mode(ViewMode::Dashboard);
                            app->reload_db();
                            app->set_status(
                                "Importadas " + std::to_string(chosen->size()) +
                                " tarea(s) desde " + res.provider_name + ".");
                        }
                    } catch (const std::exception& ex) {
                        MessageBoxW(hwnd, aoni::utf8_to_wide(ex.what()).c_str(), L"Error al importar", MB_ICONERROR);
                    }
                };

                auto discovered = aoni::ImporterRegistry::default_registry().discover_default_sources();
                if (discovered.empty()) {
                    if (auto src = aoni::gui::pick_import_file_dialog(hwnd)) {
                        run_import_file(fs::path(aoni::utf8_to_wide(*src)));
                    }
                } else {
                    HMENU menu = CreatePopupMenu();
                    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"Detectado en este equipo");
                    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

                    std::vector<fs::path> direct_files;
                    for (const auto& d : discovered) {
                        for (const auto& f : d.files) {
                            if (direct_files.size() >= 8) break;
                            UINT cmd_id = 1000u + static_cast<UINT>(direct_files.size());
                            std::wstring item_lbl =
                                L"Importar: " + aoni::utf8_to_wide(d.label) +
                                L" \u2014 " + f.filename().wstring();
                            AppendMenuW(menu, MF_STRING, cmd_id, item_lbl.c_str());
                            direct_files.push_back(f);
                        }
                    }
                    if (!direct_files.empty()) {
                        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                    }
                    for (size_t i = 0; i < discovered.size(); ++i) {
                        UINT cmd_id = 2000u + static_cast<UINT>(i);
                        std::wstring item_lbl =
                            L"Abrir carpeta de " + aoni::utf8_to_wide(discovered[i].label) + L"...";
                        AppendMenuW(menu, MF_STRING, cmd_id, item_lbl.c_str());
                    }
                    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                    AppendMenuW(menu, MF_STRING, 3000u, L"Buscar archivo en otra carpeta...");

                    RECT br{};
                    GetWindowRect(app->btn_run_import, &br);
                    UINT cmd = static_cast<UINT>(TrackPopupMenu(
                        menu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD,
                        br.left, br.bottom + 2, 0, hwnd, nullptr));
                    DestroyMenu(menu);

                    if (cmd >= 1000u && cmd < 1000u + static_cast<UINT>(direct_files.size())) {
                        run_import_file(direct_files[cmd - 1000u]);
                    } else if (cmd >= 2000u && cmd < 2000u + static_cast<UINT>(discovered.size())) {
                        const auto& chosen_dir = discovered[cmd - 2000u];
                        if (auto src = aoni::gui::pick_import_file_dialog(
                                hwnd, chosen_dir.directory, chosen_dir.provider_id, false)) {
                            run_import_file(fs::path(aoni::utf8_to_wide(*src)));
                        }
                    } else if (cmd == 3000u) {
                        if (auto src = aoni::gui::pick_import_file_dialog(
                                hwnd, std::nullopt, "", false)) {
                            run_import_file(fs::path(aoni::utf8_to_wide(*src)));
                        }
                    }
                }
            }
            return 0;
        }

        case WM_SETCURSOR:
            if (app && LOWORD(lp) == HTCLIENT && app->view_mode == ViewMode::Explorer) {
                if (app->exp_drag_split != 0) {
                    SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
                    return TRUE;
                }
                POINT pt{};
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                if (app->hit_test_exp_splitter(pt) != 0) {
                    SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
                    return TRUE;
                }
            }
            break;

        case WM_LBUTTONDOWN:
            if (app && app->view_mode == ViewMode::Explorer) {
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                int hit = app->hit_test_exp_splitter(pt);
                if (hit != 0) {
                    app->exp_drag_split = hit;
                    app->exp_drag_start_x = pt.x;
                    app->exp_drag_orig_w = (hit == 1) ? app->exp_cur_snap_w : app->exp_cur_prev_w;
                    SetCapture(hwnd);
                    SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
                    InvalidateRect(hwnd, (hit == 1) ? &app->exp_split1_rc : &app->exp_split2_rc, FALSE);
                    return 0;
                }
            }
            break;

        case WM_LBUTTONDBLCLK:
            if (app && app->view_mode == ViewMode::Explorer) {
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                int hit = app->hit_test_exp_splitter(pt);
                if (hit != 0) {
                    if (hit == 1) app->exp_snap_w_pref = 0;
                    else app->exp_prev_w_pref = 0;
                    aoni::gui::set_explorer_pane_widths(app->exp_snap_w_pref, app->exp_prev_w_pref);
                    app->layout_explorer_panes();
                    RECT area{app->exp_area_x, app->exp_area_y, app->exp_area_x + app->exp_area_w, app->exp_area_y + app->exp_area_h};
                    InvalidateRect(hwnd, &area, FALSE);
                    return 0;
                }
            }
            break;

        case WM_MOUSEMOVE:
            if (app && app->view_mode == ViewMode::Explorer) {
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                if (app->exp_drag_split != 0) {
                    int dx = pt.x - app->exp_drag_start_x;
                    if (app->exp_drag_split == 1) {
                        app->exp_snap_w_pref = std::max(140, app->exp_drag_orig_w + dx);
                    } else {
                        app->exp_prev_w_pref = std::max(180, app->exp_drag_orig_w - dx);
                    }
                    app->layout_explorer_panes();
                    RECT area{app->exp_area_x, app->exp_area_y, app->exp_area_x + app->exp_area_w, app->exp_area_y + app->exp_area_h};
                    InvalidateRect(hwnd, &area, FALSE);
                    UpdateWindow(hwnd);
                    return 0;
                }
                int hov = app->hit_test_exp_splitter(pt);
                if (hov != app->exp_hover_split) {
                    app->exp_hover_split = hov;
                    if (hov != 0) {
                        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                        TrackMouseEvent(&tme);
                    }
                    InvalidateRect(hwnd, &app->exp_split1_rc, FALSE);
                    InvalidateRect(hwnd, &app->exp_split2_rc, FALSE);
                }
            }
            break;

        case WM_MOUSELEAVE:
            if (app && app->exp_hover_split != 0) {
                app->exp_hover_split = 0;
                InvalidateRect(hwnd, &app->exp_split1_rc, FALSE);
                InvalidateRect(hwnd, &app->exp_split2_rc, FALSE);
            }
            return 0;

        case WM_LBUTTONUP:
        case WM_CAPTURECHANGED:
            if (app && app->exp_drag_split != 0) {
                if (app->exp_drag_split == 1) app->exp_snap_w_pref = app->exp_cur_snap_w;
                else app->exp_prev_w_pref = app->exp_cur_prev_w;
                aoni::gui::set_explorer_pane_widths(app->exp_snap_w_pref, app->exp_prev_w_pref);
                int prev_drag = app->exp_drag_split;
                app->exp_drag_split = 0;
                if (msg == WM_LBUTTONUP && GetCapture() == hwnd) {
                    ReleaseCapture();
                }
                InvalidateRect(hwnd, (prev_drag == 1) ? &app->exp_split1_rc : &app->exp_split2_rc, FALSE);
                return 0;
            }
            break;

        case WM_CONTEXTMENU:
            if (app && app->view_mode == ViewMode::Explorer &&
                GET_X_LPARAM(lp) == -1 && GET_Y_LPARAM(lp) == -1) {
                HWND src = reinterpret_cast<HWND>(wp);
                if (src == app->tv_exp_tree) {
                    HTREEITEM sel = TreeView_GetSelection(app->tv_exp_tree);
                    if (sel) {
                        RECT rc{};
                        if (TreeView_GetItemRect(app->tv_exp_tree, sel, &rc, TRUE)) {
                            POINT pt{rc.left + 8, rc.bottom};
                            ClientToScreen(app->tv_exp_tree, &pt);
                            app->show_explorer_context_menu(pt, true, sel);
                            return 0;
                        }
                    }
                } else if (src == app->lv_exp_files) {
                    int sel = ListView_GetNextItem(app->lv_exp_files, -1, LVNI_SELECTED);
                    if (sel >= 0) {
                        RECT rc{};
                        if (ListView_GetItemRect(app->lv_exp_files, sel, &rc, LVIR_BOUNDS)) {
                            POINT pt{rc.left + 16, rc.bottom};
                            ClientToScreen(app->lv_exp_files, &pt);
                            app->show_explorer_context_menu(pt, false, nullptr);
                            return 0;
                        }
                    }
                }
            }
            break;

        case WM_CLOSE:
            if (app && !app->allow_exit && app->tray_added) {
                ShowWindow(hwnd, SW_HIDE);
                return 0;
            }
            if (app && !app->allow_exit) {
                bool busy = app->busy_operations > 0;
                if (!busy && !app->service_running_cached) {
                    std::lock_guard<std::mutex> lk(app->active_mu);
                    busy = !app->active_task_ids.empty();
                }
                if (busy && MessageBoxW(
                        hwnd, L"Hay una operación en curso y se va a interrumpir. ¿Cerrar igual?",
                        L"AoniBackup", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) {
                    return 0;
                }
            }
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            if (app) {
                app->stop_scheduler = true;
                if (app->webdav_mount) {
                    app->webdav_mount->stop();
                    app->webdav_mount.reset();
                }
                if (app->tray_added) Shell_NotifyIconW(NIM_DELETE, &app->nid);
                if (app->scheduler_thread.joinable()) app->scheduler_thread.join();
                if (app->exp_tree_icons) {
                    ImageList_Destroy(app->exp_tree_icons);
                    app->exp_tree_icons = nullptr;
                }
                if (app->lv_row_28) {
                    ImageList_Destroy(app->lv_row_28);
                    app->lv_row_28 = nullptr;
                }
                if (app->lv_row_24) {
                    ImageList_Destroy(app->lv_row_24);
                    app->lv_row_24 = nullptr;
                }
            }
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hinst, HINSTANCE, PWSTR cmdline, int show_cmd) {
    const std::wstring args = cmdline ? cmdline : L"";
    // In service mode the logon entry only needs the monitor, elevated or not.
    if (args.find(L"--minimized") != std::wstring::npos && aoni::is_service_installed()) {
        return aoni::gui::run_tray_monitor(hinst);
    }
    // Used by the installer, run as the logged-on user so the entry lands in their profile.
    if (args.find(L"--enable-autostart") != std::wstring::npos) {
        wchar_t exe[MAX_PATH]{};
        DWORD len = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        if (len == 0 || len >= MAX_PATH) return 1;
        return aoni::set_autostart_entry(false, true, exe) ? 0 : 1;
    }
    if (args.find(L"--monitor") != std::wstring::npos) {
        return aoni::is_service_installed() ? aoni::gui::run_tray_monitor(hinst) : 0;
    }

    // In Service Mode, %ProgramData%\AoniBackup and the service Named Pipe are restricted
    // to SYSTEM + Administrators to prevent local privilege escalation via hooks/keys.
    if (aoni::is_service_installed() && !aoni::is_process_elevated()) {
        int ans = MessageBoxW(
            nullptr,
            L"AoniBackup está instalado en modo Servicio de Windows.\n\n"
            L"Por seguridad, la configuración y el control del servicio requieren permisos de Administrador.\n\n"
            L"¿Querés abrir AoniBackup como Administrador?",
            L"AoniBackup — Permisos requeridos",
            MB_YESNO | MB_ICONWARNING);
        if (ans == IDYES) {
            wchar_t self_path[MAX_PATH]{};
            GetModuleFileNameW(nullptr, self_path, MAX_PATH);
            ShellExecuteW(nullptr, L"runas", self_path, cmdline, nullptr, SW_SHOWNORMAL);
        }
        return 0;
    }

    HANDLE single_mutex = CreateMutexW(nullptr, TRUE, L"Local\\AoniBackupSingleInstanceMutex");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND prev = FindWindowW(L"AoniBackupMainWin", nullptr)) {
            ShowWindow(prev, SW_RESTORE);
            SetForegroundWindow(prev);
        }
        return 0;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_TREEVIEW_CLASSES | ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    ULONG_PTR gdiplus_token = 0;
    Gdiplus::GdiplusStartupInput gdiplus_input;
    Gdiplus::GdiplusStartup(&gdiplus_token, &gdiplus_input, nullptr);

    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = main_wnd_proc;
    wc.hInstance = hinst;
    wc.hIcon = static_cast<HICON>(LoadImageW(hinst, MAKEINTRESOURCEW(IDI_AONI_APP), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR));
    wc.hIconSm = static_cast<HICON>(LoadImageW(hinst, MAKEINTRESOURCEW(IDI_AONI_APP), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_SHIELD);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"AoniBackupMainWin";
    RegisterClassExW(&wc);

    MainApp app;
    app.icon_app = wc.hIcon;
    app.icon_small = wc.hIconSm ? wc.hIconSm : wc.hIcon;
    const wchar_t* ui_face = aoni::gui::pick_font_face(L"Segoe UI Variable Text", L"Segoe UI");
    const wchar_t* small_face = aoni::gui::pick_font_face(L"Segoe UI Variable Small", L"Segoe UI");
    const wchar_t* disp_face = aoni::gui::pick_font_face(L"Segoe UI Variable Display", L"Segoe UI");
    const wchar_t* mono_face = aoni::gui::pick_font_face(L"Cascadia Mono", L"Consolas");
    app.font_ui = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, ui_face);
    app.font_bold = CreateFontW(-13, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, ui_face);
    app.font_brand = CreateFontW(-16, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, disp_face);
    app.font_mono = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, FIXED_PITCH, mono_face);
    app.font_tb = CreateFontW(-11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, small_face);
    app.font_tb_bold = CreateFontW(-11, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, small_face);

    app.hwnd = CreateWindowExW(
        0, L"AoniBackupMainWin", L"AoniBackup",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 1280, 780,
        nullptr, nullptr, hinst, nullptr);
    SetWindowLongPtrW(app.hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&app));

    auto make_btn = [&](const wchar_t* label, int id, DWORD extra_style = 0) {
        HWND b = CreateWindowW(
            L"BUTTON", label,
            WS_CHILD | BS_OWNERDRAW | WS_TABSTOP | extra_style,
            0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hinst, nullptr);
        aoni::gui::make_flat_button(b);
        return b;
    };

    // 1. Top Dark Header Bar
    app.service_running_cached = aoni::is_service_running();
    app.btn_service = make_btn(app.service_running_cached ? L"● Servicio activo" : L"Servicio", ID_BTN_SERVICE, WS_VISIBLE);
    app.autostart_enabled = aoni::gui::get_autostart();
    app.btn_options = make_btn(L"", ID_BTN_OPTIONS, WS_VISIBLE);

    // 2. Left Dark Sidebar Navigation
    app.btn_nav_dash = make_btn(L"Panel de tareas", ID_BTN_NAV_DASH, WS_VISIBLE);
    app.btn_flt_all = make_btn(L"• Todas las tareas", ID_BTN_FLT_ALL, WS_VISIBLE);
    app.btn_flt_issues = make_btn(L"• Con errores / avisos", ID_BTN_FLT_ISSUES, WS_VISIBLE);
    app.btn_flt_stale = make_btn(L"• Sin backup > 48h", ID_BTN_FLT_STALE, WS_VISIBLE);
    app.btn_flt_sched = make_btn(L"• Programadas", ID_BTN_FLT_SCHED, WS_VISIBLE);
    app.btn_nav_explorer = make_btn(L"Explorador", ID_BTN_NAV_EXPLORER, WS_VISIBLE);
    app.btn_nav_dests = make_btn(L"Destinos", ID_BTN_NAV_DESTS, WS_VISIBLE);
    app.btn_run_import = make_btn(L"Importar tareas...", ID_BTN_RUN_IMPORT, WS_VISIBLE);
    app.btn_run_export = make_btn(L"Exportar config...", ID_BTN_RUN_EXPORT, WS_VISIBLE);
    app.btn_notifications = make_btn(L"Notificaciones...", ID_BTN_NOTIFICATIONS, WS_VISIBLE);

    // 3. Bottom Status Bar
    const wchar_t* initial_status = aoni::is_service_installed()
        ? L"  Modo servicio · El monitor de bandeja sigue activo al cerrar · Ctrl+D tema · Ctrl+F explorador"
        : L"  Planificador activo · Cerrar minimiza a la bandeja · Ctrl+D tema · Ctrl+F explorador";
    app.status_bar = CreateWindowW(L"STATIC", initial_status, WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, 0, 0, 100, 24, app.hwnd, nullptr, hinst, nullptr);
    app.status_counters = CreateWindowW(L"STATIC", L"Tareas: 0  ·  En curso: 0", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE | SS_RIGHT, 0, 0, 178, 24, app.hwnd, nullptr, hinst, nullptr);
    app.progress_bar = CreateWindowW(PROGRESS_CLASSW, L"", WS_CHILD | PBS_SMOOTH, 0, 0, 100, 18, app.hwnd, nullptr, hinst, nullptr);
    SendMessageW(app.progress_bar, PBM_SETRANGE, 0, MAKELPARAM(0, 100));

    // 4. Dashboard Action Bar + Search
    app.btn_task_new = make_btn(L"Nueva", ID_BTN_TASK_NEW, WS_VISIBLE);
    app.btn_task_run = make_btn(L"Respaldar", ID_BTN_TASK_RUN, WS_VISIBLE);
    app.btn_task_cancel = make_btn(L"Cancelar", ID_BTN_TASK_CANCEL, WS_VISIBLE | WS_DISABLED);
    app.btn_task_edit = make_btn(L"Editar", ID_BTN_TASK_EDIT, WS_VISIBLE);
    app.btn_task_dup = make_btn(L"Duplicar", ID_BTN_TASK_DUP, WS_VISIBLE);
    app.btn_task_del = make_btn(L"Eliminar", ID_BTN_TASK_DEL, WS_VISIBLE);
    app.edit_task_search = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_EDIT_TASK_SEARCH), hinst, nullptr);
    SendMessageW(app.edit_task_search, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Buscar tarea u origen..."));
    app.btn_reset_filter = make_btn(L"Limpiar", ID_BTN_RESET_FILTER, WS_VISIBLE);

    app.lv_row_28 = ImageList_Create(1, 28, ILC_COLOR32, 1, 1);
    app.lv_row_24 = ImageList_Create(1, 24, ILC_COLOR32, 1, 1);

    // 5. Task Table (status strip + 14-run sparkline, flat modern rows)
    app.lv_tasks = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | WS_BORDER | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_LV_TASKS), hinst, nullptr);
    ListView_SetExtendedListViewStyle(app.lv_tasks, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    if (app.lv_row_28) ListView_SetImageList(app.lv_tasks, app.lv_row_28, LVSIL_SMALL);
    lv_add_col(app.lv_tasks, 0, L"Tarea", 185);
    lv_add_col(app.lv_tasks, 1, L"Orígenes", 190);
    lv_add_col(app.lv_tasks, 2, L"Tamaño", 88);
    lv_add_col(app.lv_tasks, 3, L"Últimas ejecuciones", 156);
    lv_add_col(app.lv_tasks, 4, L"Estado", 98);
    lv_add_col(app.lv_tasks, 5, L"Errores", 58);
    lv_add_col(app.lv_tasks, 6, L"Último exitoso", 150);

    // 6. Lower Detail / Runs / Logs Split Pane
    app.edit_task_detail = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_EDIT_TASK_DETAIL), hinst, nullptr);
    app.lv_runs = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | WS_BORDER | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_LV_RUNS), hinst, nullptr);
    ListView_SetExtendedListViewStyle(app.lv_runs, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    if (app.lv_row_24) ListView_SetImageList(app.lv_runs, app.lv_row_24, LVSIL_SMALL);
    lv_add_col(app.lv_runs, 0, L"Inicio", 140);
    lv_add_col(app.lv_runs, 1, L"Estado", 82);
    lv_add_col(app.lv_runs, 2, L"Resumen", 260);
    app.edit_run_logs = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_HSCROLL, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_EDIT_RUN_LOGS), hinst, nullptr);
    app.btn_save_log = make_btn(L"Guardar log", ID_BTN_SAVE_LOG, WS_VISIBLE);

    // 7. Explorer View
    app.cb_exp_repo = CreateWindowW(L"COMBOBOX", L"", WS_CHILD | CBS_DROPDOWNLIST, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_CB_EXP_REPO), hinst, nullptr);
    app.btn_exp_refresh = make_btn(L"Actualizar", ID_BTN_EXP_REFRESH);
    app.btn_exp_newrepo = make_btn(L"Nuevo destino", ID_BTN_EXP_NEWREPO);
    app.btn_exp_diff = make_btn(L"Comparar", ID_BTN_EXP_DIFF);
    app.btn_exp_mount = make_btn(L"Montar", ID_BTN_EXP_MOUNT);
    app.btn_exp_open = make_btn(L"Abrir", ID_BTN_EXP_OPEN);
    app.btn_exp_restore_sel = make_btn(L"Restaurar", ID_BTN_EXP_RESTORE_SEL);
    app.btn_exp_restore_all = make_btn(L"Restaurar todo", ID_BTN_EXP_RESTORE_ALL);

    app.lv_exp_snaps = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | WS_BORDER | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_LV_EXP_SNAPS), hinst, nullptr);
    ListView_SetExtendedListViewStyle(app.lv_exp_snaps, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    if (app.lv_row_24) ListView_SetImageList(app.lv_exp_snaps, app.lv_row_24, LVSIL_SMALL);
    lv_add_col(app.lv_exp_snaps, 0, L"Fecha", 125);
    lv_add_col(app.lv_exp_snaps, 1, L"Tarea", 70);
    lv_add_col(app.lv_exp_snaps, 2, L"Arch", 42);
    lv_add_col(app.lv_exp_snaps, 3, L"Tamaño", 68);

    app.edit_exp_search = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_EDIT_EXP_SEARCH), hinst, nullptr);
    SendMessageW(app.edit_exp_search, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Buscar archivo o carpeta (Ctrl+F · doble clic para abrir)..."));

    app.lv_exp_files = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | WS_BORDER | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_OWNERDATA, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_LV_EXP_FILES), hinst, nullptr);
    ListView_SetExtendedListViewStyle(app.lv_exp_files, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    if (app.lv_row_24) ListView_SetImageList(app.lv_exp_files, app.lv_row_24, LVSIL_SMALL);
    lv_add_col(app.lv_exp_files, 0, L"Ruta", 320);
    lv_add_col(app.lv_exp_files, 1, L"Tamaño", 85);

    app.tv_exp_tree = CreateWindowExW(
        0, WC_TREEVIEWW, L"",
        WS_CHILD | WS_BORDER | TVS_HASBUTTONS | TVS_HASLINES | TVS_LINESATROOT | TVS_SHOWSELALWAYS | TVS_FULLROWSELECT,
        0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_TV_EXP_TREE), hinst, nullptr);
    TreeView_SetItemHeight(app.tv_exp_tree, 24);
    app.exp_tree_icons = ImageList_Create(16, 16, ILC_COLOR32 | ILC_MASK, 4, 1);
    if (app.exp_tree_icons) {
        const SHSTOCKICONID stock_ids[4] = {
            SIID_DRIVEFIXED, SIID_FOLDER, SIID_FOLDEROPEN, SIID_DOCNOASSOC
        };
        for (SHSTOCKICONID sid : stock_ids) {
            SHSTOCKICONINFO sii{sizeof(sii)};
            if (SUCCEEDED(SHGetStockIconInfo(sid, SHGSI_ICON | SHGSI_SMALLICON, &sii)) && sii.hIcon) {
                ImageList_AddIcon(app.exp_tree_icons, sii.hIcon);
                DestroyIcon(sii.hIcon);
            } else {
                ImageList_AddIcon(app.exp_tree_icons, LoadIconW(nullptr, IDI_APPLICATION));
            }
        }
        TreeView_SetImageList(app.tv_exp_tree, app.exp_tree_icons, TVSIL_NORMAL);
    }

    app.edit_exp_preview = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_BORDER | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_HSCROLL, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_EDIT_EXP_PREVIEW), hinst, nullptr);

    // 8. Destinations View
    app.btn_dest_new = make_btn(L"Nuevo destino", ID_BTN_DEST_NEW);
    app.btn_dest_check = make_btn(L"Integridad", ID_BTN_DEST_CHECK);
    app.btn_dest_check_sample = make_btn(L"Verificar 10%", ID_BTN_DEST_CHECK_SAMPLE);
    app.btn_dest_compact = make_btn(L"Compactar", ID_BTN_DEST_COMPACT);
    app.btn_dest_del = make_btn(L"Quitar", ID_BTN_DEST_DEL);
    app.btn_dest_key = make_btn(L"Recovery Key", ID_BTN_DEST_KEY);
    app.btn_dest_net = make_btn(L"Usuario red", ID_BTN_DEST_NET);
    app.lv_dests = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | WS_BORDER | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_LV_DESTS), hinst, nullptr);
    ListView_SetExtendedListViewStyle(app.lv_dests, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    if (app.lv_row_28) ListView_SetImageList(app.lv_dests, app.lv_row_28, LVSIL_SMALL);
    lv_add_col(app.lv_dests, 0, L"Nombre", 150);
    lv_add_col(app.lv_dests, 1, L"Ubicación", 320);
    lv_add_col(app.lv_dests, 2, L"Protección", 165);
    lv_add_col(app.lv_dests, 3, L"Espacio mín", 95);
    lv_add_col(app.lv_dests, 4, L"Creado", 150);

    // Apply fonts
    EnumChildWindows(app.hwnd, [](HWND c, LPARAM f) -> BOOL {
        SendMessageW(c, WM_SETFONT, static_cast<WPARAM>(f), TRUE);
        return TRUE;
    }, reinterpret_cast<LPARAM>(app.font_ui));
    SendMessageW(app.edit_exp_preview, WM_SETFONT, reinterpret_cast<WPARAM>(app.font_mono), TRUE);
    SendMessageW(app.edit_run_logs, WM_SETFONT, reinterpret_cast<WPARAM>(app.font_mono), TRUE);
    for (HWND ed : {app.edit_task_detail, app.edit_run_logs, app.edit_exp_preview, app.edit_task_search, app.edit_exp_search}) {
        if (ed) SendMessageW(ed, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(8, 8));
    }

    // Native tooltips for icon toolbar buttons
    app.tooltip_hwnd = CreateWindowExW(
        WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
        CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
        app.hwnd, nullptr, hinst, nullptr);
    if (app.tooltip_hwnd) {
        SendMessageW(app.tooltip_hwnd, TTM_SETMAXTIPWIDTH, 0, 280);
        auto add_tip = [&](HWND ctrl, const wchar_t* tip) {
            if (!ctrl) return;
            TOOLINFOW ti{sizeof(ti)};
            ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
            ti.hwnd = app.hwnd;
            ti.uId = reinterpret_cast<UINT_PTR>(ctrl);
            ti.lpszText = const_cast<LPWSTR>(tip);
            SendMessageW(app.tooltip_hwnd, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
        };
        add_tip(app.btn_task_new, L"Crear una nueva tarea de respaldo");
        add_tip(app.btn_task_run, L"Ejecutar respaldo de la tarea seleccionada");
        add_tip(app.btn_task_cancel, L"Cancelar la ejecución en curso");
        add_tip(app.btn_task_edit, L"Editar la tarea seleccionada");
        add_tip(app.btn_task_dup, L"Duplicar la tarea seleccionada");
        add_tip(app.btn_task_del, L"Eliminar la tarea seleccionada");
        add_tip(app.btn_reset_filter, L"Limpiar búsqueda y filtros activos");
        add_tip(app.btn_save_log, L"Guardar el log de ejecución en un archivo de texto");

        add_tip(app.btn_exp_refresh, L"Actualizar lista de snapshots del destino");
        add_tip(app.btn_exp_newrepo, L"Agregar o abrir un destino de respaldo");
        add_tip(app.btn_exp_diff, L"Comparar cambios con el snapshot anterior");
        add_tip(app.btn_exp_mount, L"Montar o desmontar snapshot como unidad virtual de solo lectura");
        add_tip(app.btn_exp_open, L"Abrir el archivo seleccionado sin extraer todo el backup");
        add_tip(app.btn_exp_restore_sel, L"Restaurar el archivo o carpeta seleccionada");
        add_tip(app.btn_exp_restore_all, L"Restaurar el snapshot completo");

        add_tip(app.btn_dest_new, L"Crear o registrar un nuevo destino de respaldo");
        add_tip(app.btn_dest_check, L"Verificar integridad estructural del destino");
        add_tip(app.btn_dest_check_sample, L"Verificar integridad leyendo un 10% de los datos");
        add_tip(app.btn_dest_compact, L"Compactar y liberar espacio no utilizado en el destino");
        add_tip(app.btn_dest_key, L"Ver o copiar la Recovery Key del destino");
        add_tip(app.btn_dest_net, L"Configurar credenciales de usuario de red (SMB)");
        add_tip(app.btn_dest_del, L"Quitar destino de la lista (no borra los archivos)");

        add_tip(app.btn_service, L"Ver estado o configurar el Servicio de Windows");
        add_tip(app.btn_options, L"Opciones (tema, inicio automático e interfaz)");
    }

    app.sync_tray();
    app.apply_theme(aoni::gui::get_dark_mode());
    auto [saved_snap_w, saved_prev_w] = aoni::gui::get_explorer_pane_widths();
    app.exp_snap_w_pref = saved_snap_w;
    app.exp_prev_w_pref = saved_prev_w;
    app.reload_db();
    app.set_view_mode(ViewMode::Dashboard);

    RECT rc{};
    GetClientRect(app.hwnd, &rc);
    app.layout(rc.right - rc.left, rc.bottom - rc.top);

    bool minimized = (cmdline && wcsstr(cmdline, L"--minimized") != nullptr);
    if (!minimized) {
        ShowWindow(app.hwnd, show_cmd);
        UpdateWindow(app.hwnd);
    }

    app.start_scheduler_loop();
    if (!minimized) app.show_mode_notice();

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && GetActiveWindow() == app.hwnd) {
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            if (ctrl && (msg.wParam == 'D' || msg.wParam == 'd')) {
                SendMessageW(app.hwnd, WM_COMMAND, ID_BTN_THEME, 0);
                continue;
            }
            if (ctrl && (msg.wParam == 'F' || msg.wParam == 'f')) {
                if (app.view_mode != ViewMode::Explorer) app.set_view_mode(ViewMode::Explorer);
                SetFocus(app.edit_exp_search);
                continue;
            }
            if (ctrl && (msg.wParam == 'N' || msg.wParam == 'n')) {
                if (app.view_mode == ViewMode::Destinations) SendMessageW(app.hwnd, WM_COMMAND, ID_BTN_DEST_NEW, 0);
                else SendMessageW(app.hwnd, WM_COMMAND, ID_BTN_TASK_NEW, 0);
                continue;
            }
            if (msg.wParam == VK_F1) {
                aoni::gui::show_about_dialog(app.hwnd, app.dark_mode);
                continue;
            }
            if (msg.wParam == VK_F5) {
                if (app.view_mode == ViewMode::Explorer) SendMessageW(app.hwnd, WM_COMMAND, ID_BTN_EXP_REFRESH, 0);
                else app.reload_db();
                continue;
            }
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (app.br_bg) DeleteObject(app.br_bg);
    if (app.br_bar) DeleteObject(app.br_bar);
    if (app.br_topbar) DeleteObject(app.br_topbar);
    if (app.br_surface) DeleteObject(app.br_surface);
    DeleteObject(app.font_ui);
    DeleteObject(app.font_bold);
    DeleteObject(app.font_brand);
    DeleteObject(app.font_mono);
    Gdiplus::GdiplusShutdown(gdiplus_token);
    CoUninitialize();
    CloseHandle(single_mutex);
    return 0;
}
