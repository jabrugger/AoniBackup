#include "core/crypto.hpp"
#include "core/importers.hpp"
#include "core/models.hpp"
#include "core/repo.hpp"
#include "core/runner.hpp"
#include "core/scheduler.hpp"
#include "core/service.hpp"
#include "core/store.hpp"
#include "core/webdav.hpp"
#include "gui/dialogs.hpp"
#include "gui/resource.h"
#include "gui/theme.hpp"

#include <windows.h>
#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <uxtheme.h>

#include <algorithm>
#include <atomic>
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

constexpr UINT WM_APP_TRAY = WM_APP + 1;
constexpr UINT WM_APP_UI_CALLBACK = WM_APP + 2;

enum class RightMode {
    TaskDetail = 0,
    Explorer = 1,
    Destinations = 2,
};

enum ControlIds : int {
    // Top toolbar
    ID_BTN_TASK_NEW = 1001,
    ID_BTN_TASK_RUN = 1002,
    ID_BTN_TASK_CANCEL = 1003,
    ID_BTN_TASK_EDIT = 1004,
    ID_BTN_TASK_DEL = 1005,
    ID_BTN_MODE_EXPLORER = 1006,
    ID_BTN_MODE_DESTS = 1007,
    ID_BTN_RUN_EXPORT = 1008,
    ID_BTN_RUN_IMPORT = 1011,
    ID_BTN_SERVICE = 1012,
    ID_CHK_AUTOSTART = 1009,
    ID_BTN_THEME = 1010,

    // Left sidebar
    ID_LV_TASKS = 1101,

    // Right pane: Task Detail + Runs + Logs
    ID_EDIT_TASK_DETAIL = 1201,
    ID_LV_RUNS = 1202,
    ID_EDIT_RUN_LOGS = 1203,

    // Right pane: Explorer
    ID_CB_EXP_REPO = 1301,
    ID_BTN_EXP_REFRESH = 1302,
    ID_BTN_EXP_NEWREPO = 1303,
    ID_BTN_EXP_MOUNT = 1311,
    ID_BTN_EXP_OPEN = 1304,
    ID_BTN_EXP_RESTORE_SEL = 1305,
    ID_BTN_EXP_RESTORE_ALL = 1306,
    ID_LV_EXP_SNAPS = 1307,
    ID_EDIT_EXP_SEARCH = 1308,
    ID_LV_EXP_FILES = 1309,
    ID_EDIT_EXP_PREVIEW = 1310,

    // Right pane: Destinations
    ID_BTN_DEST_NEW = 1401,
    ID_BTN_DEST_CHECK = 1402,
    ID_BTN_DEST_DEL = 1403,
    ID_LV_DESTS = 1404,

    // Tray menu
    ID_TRAY_SHOW = 2001,
    ID_TRAY_QUIT = 2002,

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

struct MainApp {
    HWND hwnd = nullptr;
    HFONT font_ui = nullptr;
    HFONT font_bold = nullptr;
    HFONT font_mono = nullptr;
    HICON icon_app = nullptr;
    HICON icon_small = nullptr;

    bool dark_mode = false;
    aoni::gui::UiPalette pal = aoni::gui::make_palette(false);
    HBRUSH br_bg = nullptr;
    HBRUSH br_bar = nullptr;
    HBRUSH br_surface = nullptr;

    NOTIFYICONDATAW nid{};
    bool tray_added = false;
    bool allow_exit = false;
    std::atomic<bool> stop_scheduler{false};
    std::thread scheduler_thread;

    // Layout constants
    static constexpr int TOOLBAR_H = 44;
    static constexpr int STATUS_H = 30;
    static constexpr int LEFT_W = 280;

    // Toolbar controls
    HWND btn_task_new = nullptr, btn_task_run = nullptr, btn_task_cancel = nullptr;
    HWND btn_task_edit = nullptr, btn_task_del = nullptr;
    HWND btn_mode_explorer = nullptr, btn_mode_dests = nullptr, btn_run_export = nullptr, btn_run_import = nullptr;
    HWND btn_service = nullptr;
    HWND chk_autostart = nullptr, btn_theme = nullptr;
    bool service_running_cached = false;
    uint64_t last_svc_seq = 0;

    // Bottom status bar
    HWND status_bar = nullptr;
    HWND progress_bar = nullptr;

    // Left sidebar (Master task list — Cobian style)
    HWND lv_tasks = nullptr;

    // Right pane: Task Detail + Runs + Logs
    HWND edit_task_detail = nullptr;
    HWND lv_runs = nullptr;
    HWND edit_run_logs = nullptr;

    // Right pane: Explorer
    HWND cb_exp_repo = nullptr, btn_exp_refresh = nullptr, btn_exp_newrepo = nullptr;
    HWND btn_exp_mount = nullptr, btn_exp_open = nullptr, btn_exp_restore_sel = nullptr, btn_exp_restore_all = nullptr;
    HWND lv_exp_snaps = nullptr, edit_exp_search = nullptr, lv_exp_files = nullptr, edit_exp_preview = nullptr;
    std::unique_ptr<aoni::WebDavMount> webdav_mount;

    // Right pane: Destinations
    HWND btn_dest_new = nullptr, btn_dest_check = nullptr, btn_dest_del = nullptr;
    HWND lv_dests = nullptr;

    RightMode right_mode = RightMode::TaskDetail;
    bool suppress_task_sel = false;

    // App data
    std::vector<aoni::RepositoryConfig> repos;
    std::vector<aoni::TaskConfig> tasks;
    std::vector<aoni::TaskRunRecord> runs;
    std::string selected_task_id;
    std::vector<size_t> task_runs_idx; // indices into `runs` for selected task

    std::mutex active_mu;
    std::unordered_set<std::string> active_task_ids;
    std::atomic<bool> cancel_active_backup{false};
    std::mutex backup_serial_mu;

    // In-memory cached repo handles for instant Explorer clicks
    std::mutex repo_cache_mu;
    std::unordered_map<std::string, std::shared_ptr<aoni::AoniRepo>> repo_cache;

    // Explorer view state
    std::string exp_repo_id;
    std::vector<aoni::SnapshotSummary> exp_snaps;
    std::string exp_snap_id;
    std::vector<aoni::FileEntry> exp_files;
    std::vector<size_t> exp_filtered;
    std::wstring exp_cache_text;

    void set_status(const std::string& msg) {
        std::wstring w = L"  " + aoni::utf8_to_wide(msg);
        SetWindowTextW(status_bar, w.c_str());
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
            runs = store.list_runs("", 100);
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

    void refresh_tasks_lv() {
        suppress_task_sel = true;
        ListView_DeleteAllItems(lv_tasks);
        int sel_row = -1;
        {
            std::lock_guard<std::mutex> lk(active_mu);
            for (size_t i = 0; i < tasks.size(); ++i) {
                const auto& t = tasks[i];
                std::string status = !t.enabled ? "Pausada" : "Sin ejecutar";
                if (active_task_ids.count(t.id)) {
                    status = "Respaldando...";
                } else {
                    for (const auto& r : runs) {
                        if (r.task_id == t.id) {
                            status = aoni::run_status_str(r.status);
                            break;
                        }
                    }
                }
                lv_set_row(lv_tasks, static_cast<int>(i), {
                    aoni::utf8_to_wide(t.name),
                    aoni::utf8_to_wide(status),
                });
                if (t.id == selected_task_id) sel_row = static_cast<int>(i);
            }
        }
        if (sel_row >= 0) {
            ListView_SetItemState(lv_tasks, sel_row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        }
        suppress_task_sel = false;

        bool has_sel = (sel_row >= 0);
        EnableWindow(btn_task_run, has_sel ? TRUE : FALSE);
        EnableWindow(btn_task_edit, has_sel ? TRUE : FALSE);
        EnableWindow(btn_task_del, has_sel ? TRUE : FALSE);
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
                L"Hacé clic en \"+ Nueva\" en la barra superior para crear tu primera tarea de backup.");
            SetWindowTextW(edit_run_logs, L"");
            return;
        }

        std::unordered_map<std::string, std::string> rmap;
        for (const auto& r : repos) rmap[r.id] = r.name + " (" + r.path + ")";

        std::ostringstream os;
        os << "Tarea: " << t->name << (t->enabled ? "  [Activa]" : "  [Pausada]") << "\r\n";
        os << "Programación: " << describe_schedule(t->schedule)
           << "   ·   Retención: " << t->retention.daily_min_days << " días + "
           << t->retention.monthly_distinct_keep << " mensuales distintas"
           << "   ·   VSS: " << (t->use_vss ? "Sí" : "No") << "\r\n";

        os << "Orígenes (" << t->sources.size() << "): ";
        for (size_t i = 0; i < t->sources.size(); ++i) {
            if (i > 0) os << " ; ";
            os << t->sources[i];
        }
        os << "\r\n";

        os << "Destinos (" << t->repository_ids.size() << "): ";
        for (size_t i = 0; i < t->repository_ids.size(); ++i) {
            if (i > 0) os << " ; ";
            auto it = rmap.find(t->repository_ids[i]);
            os << (it != rmap.end() ? it->second : t->repository_ids[i]);
        }
        os << "\r\n";

        if (!t->pre_hooks.empty() || !t->post_hooks.empty()) {
            os << "Hooks: " << t->pre_hooks.size() << " Pre-backup, " << t->post_hooks.size() << " Post-backup";
            if (!t->excludes.empty()) os << "   ·   ";
        }
        if (!t->excludes.empty()) {
            os << "Exclusiones: ";
            for (size_t i = 0; i < t->excludes.size() && i < 6; ++i) {
                if (i > 0) os << ", ";
                os << t->excludes[i];
            }
            if (t->excludes.size() > 6) os << " (+" << (t->excludes.size() - 6) << ")";
        }

        SetWindowTextW(edit_task_detail, aoni::utf8_to_wide(os.str()).c_str());

        // Populate runs filtered to this task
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
            SetWindowTextW(edit_run_logs, L"Esta tarea todavía no tiene ejecuciones registradas.\r\nPresioná \"▶ Respaldar\" en la barra superior para ejecutarla ahora.");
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
                aoni::utf8_to_wide("AES-256-GCM + zstd:" + std::to_string(r.zstd_level)),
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

    void rebuild_exp_filter() {
        int len = GetWindowTextLengthW(edit_exp_search);
        std::wstring wq(static_cast<size_t>(std::max(0, len)), L'\0');
        if (len > 0) GetWindowTextW(edit_exp_search, wq.data(), len + 1);
        std::string q = aoni::wide_to_utf8(wq);
        std::transform(q.begin(), q.end(), q.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

        exp_filtered.clear();
        exp_filtered.reserve(exp_files.size());
        for (size_t i = 0; i < exp_files.size(); ++i) {
            if (q.empty()) {
                exp_filtered.push_back(i);
            } else {
                std::string p = exp_files[i].path;
                std::transform(p.begin(), p.end(), p.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (p.find(q) != std::string::npos) exp_filtered.push_back(i);
            }
        }
        ListView_SetItemCountEx(lv_exp_files, static_cast<int>(exp_filtered.size()), LVSICF_NOSCROLL);
        InvalidateRect(lv_exp_files, nullptr, TRUE);
    }

    void load_explorer_snapshots_async(const std::string& repo_id, bool force_reopen = false) {
        if (repo_id.empty()) return;
        exp_repo_id = repo_id;
        set_status("Cargando snapshots...");
        HWND h = hwnd;
        std::thread([this, h, repo_id, force_reopen]() {
            try {
                auto repo = get_or_open_repo_cached(repo_id, force_reopen);
                auto snaps = repo->list_snapshots();
                post_ui(h, [this, repo_id, snaps = std::move(snaps)]() mutable {
                    if (exp_repo_id != repo_id) return;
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
                        ListView_SetItemState(lv_exp_snaps, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
                        load_explorer_files_async(repo_id, exp_snaps[0].id);
                    } else {
                        exp_snap_id.clear();
                        exp_files.clear();
                        rebuild_exp_filter();
                        SetWindowTextW(edit_exp_preview, L"Este destino todavía no tiene snapshots.");
                    }
                });
            } catch (const std::exception& ex) {
                std::string err = ex.what();
                post_ui(h, [this, err]() { set_status("Error al abrir destino: " + err); });
            }
        }).detach();
    }

    void load_explorer_files_async(const std::string& repo_id, const std::string& snap_id) {
        exp_snap_id = snap_id;
        set_status("Cargando árbol de archivos...");
        HWND h = hwnd;
        std::thread([this, h, repo_id, snap_id]() {
            try {
                auto t0 = std::chrono::steady_clock::now();
                auto repo = get_or_open_repo_cached(repo_id, false);
                auto full = repo->load_snapshot(snap_id);
                double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                post_ui(h, [this, snap_id, entries = std::move(full.entries), ms]() mutable {
                    if (exp_snap_id != snap_id) return;
                    exp_files = std::move(entries);
                    rebuild_exp_filter();
                    set_status("Listados " + std::to_string(exp_files.size()) + " elementos en " + fmt_ms(ms) + " (doble clic para abrir sin extraer)");
                    SetWindowTextW(edit_exp_preview, L"Hacé clic en un archivo para previsualizarlo en memoria (0 escrituras en disco), o doble clic para abrirlo con su programa asociado.");
                });
            } catch (const std::exception& ex) {
                std::string err = ex.what();
                post_ui(h, [this, err]() { set_status("Error al listar archivos: " + err); });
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
                    body = "[Archivo binario — hacé doble clic o presioná 'Abrir archivo' para abrirlo con su aplicación asociada]";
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
            SetWindowTextW(btn_service, running ? L"● Servicio" : L"Servicio");
            InvalidateRect(btn_service, nullptr, FALSE);
        }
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
        sei.lpParameters = verb_arg;
        sei.nShow = SW_HIDE;
        if (!ShellExecuteExW(&sei)) {
            set_status("Acción de servicio cancelada.");
            return;
        }
        set_status(label + "...");
        HANDLE proc = sei.hProcess;
        HWND h = hwnd;
        std::thread([this, h, proc, label]() {
            if (proc) {
                WaitForSingleObject(proc, 25000);
                DWORD exit_code = 1;
                GetExitCodeProcess(proc, &exit_code);
                CloseHandle(proc);
                bool running_now = aoni::is_service_running();
                post_ui(h, [this, running_now, exit_code, label]() {
                    refresh_service_button_ui(running_now);
                    reload_db();
                    if (exit_code == 0) {
                        set_status(label + " — OK.");
                    } else {
                        set_status(label + " — error (código " + std::to_string(exit_code) + ").");
                    }
                });
            }
        }).detach();
    }

    void run_task_async(const std::string& task_id, bool scheduled) {
        // When Windows Service mode is active, delegate manual runs over Named Pipe IPC
        // so VSS works automatically with zero UAC prompt and runs survive closing the GUI.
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
            if (!active_task_ids.insert(task_id).second) return;
        }
        cancel_active_backup.store(false, std::memory_order_relaxed);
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
                    os << "[" << p.destination_name << "] " << pct << "% · "
                       << p.files_done << "/" << p.files_total << " arch · "
                       << fmt_bytes(p.bytes_done) << "/" << fmt_bytes(p.bytes_total) << " · "
                       << std::fixed << std::setprecision(1) << mibs << " MiB/s";
                    if (!p.current_file.empty()) {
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
            post_ui(h, [this, final_msg, any_left]() {
                reload_db();
                if (!any_left) {
                    EnableWindow(btn_task_cancel, FALSE);
                    ShowWindow(progress_bar, SW_HIDE);
                }
                set_status(final_msg);
            });
        }).detach();
    }

    std::optional<aoni::RepositoryConfig> create_repo_flow(HWND parent_win) {
        auto form = aoni::gui::show_add_repo_dialog(parent_win, font_ui);
        if (!form) return std::nullopt;
        try {
            aoni::Store store(aoni::Store::default_db_path());
            auto creds = aoni::create_default_credential_store();
            auto [cfg, key] = aoni::register_repository(
                store, *creds, form->name, form->path, form->zstd_level, form->min_free_bytes, form->existing_key);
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
        if (br_surface) DeleteObject(br_surface);
        br_bg = CreateSolidBrush(pal.bg);
        br_bar = CreateSolidBrush(pal.bar);
        br_surface = CreateSolidBrush(pal.surface);

        aoni::gui::apply_dwm_window_theme(hwnd, dark, pal);
        if (btn_theme) SetWindowTextW(btn_theme, dark ? L"☀ Claro" : L"☾ Oscuro");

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
        if (chk_autostart) SetWindowTheme(chk_autostart, dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);

        RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    }

    void set_right_mode(RightMode mode) {
        right_mode = mode;
        auto show = [](HWND h, bool v) { ShowWindow(h, v ? SW_SHOW : SW_HIDE); };

        bool m_det = (mode == RightMode::TaskDetail);
        bool m_exp = (mode == RightMode::Explorer);
        bool m_dst = (mode == RightMode::Destinations);

        show(edit_task_detail, m_det);
        show(lv_runs, m_det);
        show(edit_run_logs, m_det);

        show(cb_exp_repo, m_exp); show(btn_exp_refresh, m_exp); show(btn_exp_newrepo, m_exp);
        show(btn_exp_mount, m_exp); show(btn_exp_open, m_exp); show(btn_exp_restore_sel, m_exp); show(btn_exp_restore_all, m_exp);
        show(lv_exp_snaps, m_exp); show(edit_exp_search, m_exp); show(lv_exp_files, m_exp); show(edit_exp_preview, m_exp);

        show(btn_dest_new, m_dst); show(btn_dest_check, m_dst); show(btn_dest_del, m_dst); show(lv_dests, m_dst);

        if (m_exp) {
            // Auto-select the first destination of the currently selected task if available
            if (const auto* t = find_selected_task(); t && !t->repository_ids.empty()) {
                exp_repo_id = t->repository_ids.front();
                refresh_explorer_combo();
            }
            if (!exp_repo_id.empty()) {
                load_explorer_snapshots_async(exp_repo_id, false);
            }
        }

        InvalidateRect(btn_mode_explorer, nullptr, FALSE);
        InvalidateRect(btn_mode_dests, nullptr, FALSE);
        InvalidateRect(hwnd, nullptr, TRUE);
    }

    void layout(int w, int h) {
        // 1. Top Toolbar (Chucao-inspired clean flat bar)
        int tx = 40;
        MoveWindow(btn_task_new, tx, 7, 74, 30, TRUE); tx += 79;
        MoveWindow(btn_task_run, tx, 7, 96, 30, TRUE); tx += 101;
        MoveWindow(btn_task_cancel, tx, 7, 82, 30, TRUE); tx += 92; // +divider gap
        MoveWindow(btn_task_edit, tx, 7, 58, 30, TRUE); tx += 63;
        MoveWindow(btn_task_del, tx, 7, 66, 30, TRUE); tx += 76;    // +divider gap
        MoveWindow(btn_mode_explorer, tx, 7, 86, 30, TRUE); tx += 91;
        MoveWindow(btn_mode_dests, tx, 7, 74, 30, TRUE); tx += 79;
        MoveWindow(btn_run_export, tx, 7, 72, 30, TRUE); tx += 77;
        MoveWindow(btn_run_import, tx, 7, 72, 30, TRUE); tx += 82;  // +divider gap
        MoveWindow(btn_service, tx, 7, 92, 30, TRUE);

        MoveWindow(btn_theme, w - 94, 7, 86, 30, TRUE);
        MoveWindow(chk_autostart, w - 252, 11, 152, 22, TRUE);

        // 2. Bottom status bar
        int sy = h - STATUS_H;
        MoveWindow(status_bar, 10, sy + 2, std::max(100, w - 220), STATUS_H - 4, TRUE);
        MoveWindow(progress_bar, w - 208, sy + 6, 196, 18, TRUE);

        // 3. Left Sidebar: Task List (Cobian style)
        int body_top = TOOLBAR_H;
        int body_h = std::max(120, h - TOOLBAR_H - STATUS_H);
        MoveWindow(lv_tasks, 10, body_top + 32, LEFT_W - 20, body_h - 42, TRUE);

        // 4. Right Pane (Detail / Explorer / Destinations)
        int rx = LEFT_W + 14;
        int ry = body_top + 12;
        int rw = std::max(280, w - LEFT_W - 26);
        int rh = std::max(160, body_h - 24);

        // RightMode::TaskDetail
        int detail_h = 112;
        int runs_top = ry + 24 + detail_h + 24;
        int rem_h = std::max(120, rh - (runs_top - ry));
        int runs_h = std::max(80, (rem_h * 38) / 100);
        int logs_top = runs_top + runs_h + 24;
        int logs_h = std::max(80, (ry + rh) - logs_top);

        MoveWindow(edit_task_detail, rx, ry + 22, rw, detail_h, TRUE);
        MoveWindow(lv_runs, rx, runs_top, rw, runs_h, TRUE);
        MoveWindow(edit_run_logs, rx, logs_top, rw, logs_h, TRUE);

        // RightMode::Explorer (responsive: never overlaps at any window width)
        const int w_ref = 78, w_new = 122, w_mnt = 96, w_open = 96, w_rsel = 132, w_rall = 132;
        const int right_grp = w_mnt + 6 + w_open + 6 + w_rsel + 6 + w_rall; // 474
        const int left_btns = w_ref + 6 + w_new;                            // 206
        const int gap = 12;
        int py = ry + 38;

        if (rw >= left_btns + right_grp + gap + 140) {
            int cb_w = std::clamp(rw - left_btns - right_grp - gap - 12, 140, 280);
            MoveWindow(cb_exp_repo, rx, ry + 3, cb_w, 200, TRUE);
            MoveWindow(btn_exp_refresh, rx + cb_w + 6, ry, w_ref, 30, TRUE);
            MoveWindow(btn_exp_newrepo, rx + cb_w + 6 + w_ref + 6, ry, w_new, 30, TRUE);

            int r4 = rx + rw - w_rall;
            int r3 = r4 - 6 - w_rsel;
            int r2 = r3 - 6 - w_open;
            int r1 = r2 - 6 - w_mnt;
            MoveWindow(btn_exp_mount, r1, ry, w_mnt, 30, TRUE);
            MoveWindow(btn_exp_open, r2, ry, w_open, 30, TRUE);
            MoveWindow(btn_exp_restore_sel, r3, ry, w_rsel, 30, TRUE);
            MoveWindow(btn_exp_restore_all, r4, ry, w_rall, 30, TRUE);
        } else {
            // Two clean rows on narrow windows
            int cb_w = std::max(120, rw - left_btns - 12);
            MoveWindow(cb_exp_repo, rx, ry + 3, cb_w, 200, TRUE);
            MoveWindow(btn_exp_refresh, rx + cb_w + 6, ry, w_ref, 30, TRUE);
            MoveWindow(btn_exp_newrepo, rx + cb_w + 6 + w_ref + 6, ry, w_new, 30, TRUE);

            int ry2 = ry + 36;
            MoveWindow(btn_exp_mount, rx, ry2, w_mnt, 28, TRUE);
            MoveWindow(btn_exp_open, rx + w_mnt + 6, ry2, w_open, 28, TRUE);
            MoveWindow(btn_exp_restore_sel, rx + w_mnt + 6 + w_open + 6, ry2, w_rsel, 28, TRUE);
            MoveWindow(btn_exp_restore_all, rx + w_mnt + 6 + w_open + 6 + w_rsel + 6, ry2, w_rall, 28, TRUE);
            py = ry2 + 36;
        }

        int ph = std::max(100, (ry + rh) - py);
        int snap_w = std::min(250, rw / 4);
        int prev_w = std::min(320, rw / 3);
        int mid_w = std::max(180, rw - snap_w - prev_w - 16);
        MoveWindow(lv_exp_snaps, rx, py, snap_w, ph, TRUE);
        MoveWindow(edit_exp_search, rx + snap_w + 8, py, mid_w, 26, TRUE);
        MoveWindow(lv_exp_files, rx + snap_w + 8, py + 32, mid_w, ph - 32, TRUE);
        MoveWindow(edit_exp_preview, rx + snap_w + 8 + mid_w + 8, py, prev_w, ph, TRUE);

        // RightMode::Destinations
        MoveWindow(btn_dest_new, rx, ry, 134, 30, TRUE);
        MoveWindow(btn_dest_check, rx + 142, ry, 148, 30, TRUE);
        MoveWindow(btn_dest_del, rx + 298, ry, 84, 30, TRUE);
        MoveWindow(lv_dests, rx, ry + 38, rw, rh - 38, TRUE);

        InvalidateRect(hwnd, nullptr, TRUE);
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

    void start_scheduler_loop() {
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
                    // Service owns scheduling; sync live progress & completion events into the GUI.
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
                            os << "[Servicio · " << p.destination_name << "] " << p.pct << "% · "
                               << p.files_done << "/" << p.files_total << " arch · "
                               << fmt_bytes(p.bytes_done) << "/" << fmt_bytes(p.bytes_total);
                            if (!p.current_file.empty()) {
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
                                {
                                    std::lock_guard<std::mutex> lk(repo_cache_mu);
                                    repo_cache.clear();
                                }
                                post_ui(h, [this, fmsg = std::move(fmsg)]() {
                                    reload_db();
                                    EnableWindow(btn_task_cancel, FALSE);
                                    ShowWindow(progress_bar, SW_HIDE);
                                    set_status(fmsg);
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

                // Standalone user-app mode: run local scheduler every 30s.
                if (ticks_since_local_sched >= 30) {
                    ticks_since_local_sched = 0;
                    try {
                        aoni::Store store(aoni::Store::default_db_path());
                        auto all_tasks = store.list_tasks();
                        int64_t now = aoni::now_unix_secs();
                        for (const auto& t : all_tasks) {
                            if (!t.enabled) continue;
                            auto rlist = store.list_runs(t.id, 1);
                            std::optional<int64_t> last_u = rlist.empty() ? std::nullopt : std::optional<int64_t>(rlist[0].started_unix);
                            if (aoni::schedule_is_due(t.schedule, last_u, 0, now)) {
                                run_task_async(t.id, true);
                            }
                        }
                    } catch (...) {}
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
            HDC dc = BeginPaint(hwnd, &ps);
            if (app) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                const int w = rc.right, h = rc.bottom;
                const int tb_h = MainApp::TOOLBAR_H;
                const int st_h = MainApp::STATUS_H;
                const int lw = MainApp::LEFT_W;

                // Top Toolbar background
                RECT hdr{0, 0, w, tb_h};
                SetDCBrushColor(dc, app->pal.bar);
                FillRect(dc, &hdr, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

                // App icon in top-left of toolbar
                if (app->icon_app) {
                    DrawIconEx(dc, 12, 11, app->icon_app, 22, 22, 0, nullptr, DI_NORMAL);
                }

                // Subtle 1px vertical toolbar dividers (Chucao style)
                auto draw_vdiv = [&](int vx) {
                    RECT dv{vx, 11, vx + 1, tb_h - 11};
                    SetDCBrushColor(dc, app->pal.border);
                    FillRect(dc, &dv, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
                };
                draw_vdiv(307);
                draw_vdiv(446);
                draw_vdiv(775);

                // 1px divider under toolbar
                RECT line_top{0, tb_h - 1, w, tb_h};
                SetDCBrushColor(dc, app->pal.border);
                FillRect(dc, &line_top, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

                // Left sidebar background (Cobian task list panel)
                RECT left_bg{0, tb_h, lw, h - st_h};
                SetDCBrushColor(dc, app->pal.bar);
                FillRect(dc, &left_bg, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

                // 1px vertical divider between sidebar and right pane
                RECT vsep{lw, tb_h, lw + 1, h - st_h};
                SetDCBrushColor(dc, app->pal.border);
                FillRect(dc, &vsep, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

                // Right pane background
                RECT right_bg{lw + 1, tb_h, w, h - st_h};
                SetDCBrushColor(dc, app->pal.bg);
                FillRect(dc, &right_bg, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

                // Section labels
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, app->pal.ink);
                HGDIOBJ old_f = SelectObject(dc, app->font_bold);
                std::wstring tasks_hdr = L"Tareas (" + std::to_wstring(app->tasks.size()) + L")";
                RECT th_rc{12, tb_h + 6, lw - 10, tb_h + 28};
                DrawTextW(dc, tasks_hdr.c_str(), -1, &th_rc, DT_SINGLELINE | DT_VCENTER);

                if (app->right_mode == RightMode::TaskDetail) {
                    int rx = lw + 14;
                    int ry = tb_h + 12;
                    int rh = std::max(160, (h - tb_h - st_h) - 24);
                    int detail_h = 112;
                    int runs_top = ry + 24 + detail_h + 24;
                    int rem_h = std::max(120, rh - (runs_top - ry));
                    int runs_h = std::max(80, (rem_h * 38) / 100);
                    int logs_top = runs_top + runs_h + 24;

                    RECT l1{rx, ry, w - 14, ry + 20};
                    DrawTextW(dc, L"Detalles de la tarea", -1, &l1, DT_SINGLELINE | DT_VCENTER);

                    RECT l2{rx, runs_top - 22, w - 14, runs_top - 2};
                    DrawTextW(dc, L"Historial de ejecuciones", -1, &l2, DT_SINGLELINE | DT_VCENTER);

                    RECT l3{rx, logs_top - 22, w - 14, logs_top - 2};
                    DrawTextW(dc, L"Logs", -1, &l3, DT_SINGLELINE | DT_VCENTER);
                }
                SelectObject(dc, old_f);

                // 1px divider above status bar
                RECT line_bot{0, h - st_h, w, h - st_h + 1};
                SetDCBrushColor(dc, app->pal.border);
                FillRect(dc, &line_bot, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

                // Bottom status bar background
                RECT bot{0, h - st_h + 1, w, h};
                SetDCBrushColor(dc, app->pal.bar);
                FillRect(dc, &bot, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            }
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_DRAWITEM: {
            if (!app) break;
            auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
            int id = static_cast<int>(dis->CtlID);
            using aoni::gui::FlatBtnVariant;
            FlatBtnVariant var = FlatBtnVariant::Secondary;
            bool active_nav = false;
            if (id == ID_BTN_TASK_NEW || id == ID_BTN_DEST_NEW || id == ID_BTN_EXP_NEWREPO ||
                (id == ID_BTN_SERVICE && app->service_running_cached)) {
                var = FlatBtnVariant::Primary;
            } else if (id == ID_BTN_TASK_CANCEL || id == ID_BTN_TASK_DEL || id == ID_BTN_DEST_DEL ||
                       (id == ID_BTN_EXP_MOUNT && app->webdav_mount && app->webdav_mount->is_running())) {
                var = FlatBtnVariant::Danger;
            } else if (id == ID_BTN_MODE_EXPLORER) {
                var = FlatBtnVariant::NavTab;
                active_nav = (app->right_mode == RightMode::Explorer);
            } else if (id == ID_BTN_MODE_DESTS) {
                var = FlatBtnVariant::NavTab;
                active_nav = (app->right_mode == RightMode::Destinations);
            } else if (id == ID_BTN_THEME || id == ID_BTN_TASK_RUN || id == ID_BTN_TASK_EDIT ||
                       id == ID_BTN_RUN_EXPORT || id == ID_BTN_RUN_IMPORT || id == ID_BTN_SERVICE) {
                var = FlatBtnVariant::Ghost;
            }
            aoni::gui::paint_flat_button(*dis, app->pal, var, active_nav, app->font_ui, app->font_bold);
            return TRUE;
        }

        case WM_CTLCOLORSTATIC: {
            if (!app) break;
            HDC dc = reinterpret_cast<HDC>(wp);
            HWND ctrl = reinterpret_cast<HWND>(lp);
            if (ctrl == app->status_bar || ctrl == app->chk_autostart) {
                SetTextColor(dc, ctrl == app->status_bar ? app->pal.muted : app->pal.ink);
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

        case WM_CTLCOLORBTN: {
            if (!app) break;
            HDC dc = reinterpret_cast<HDC>(wp);
            HWND ctrl = reinterpret_cast<HWND>(lp);
            if (ctrl == app->chk_autostart) {
                SetTextColor(dc, app->pal.ink);
                SetBkColor(dc, app->pal.bar);
                return reinterpret_cast<LRESULT>(app->br_bar);
            }
            return reinterpret_cast<LRESULT>(app->br_bg);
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
            if ((hdr->idFrom == ID_LV_TASKS || hdr->idFrom == ID_LV_RUNS) && hdr->code == NM_CUSTOMDRAW) {
                auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(lp);
                if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
                if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) return CDRF_NOTIFYSUBITEMDRAW;
                if (cd->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM)) {
                    int status_col = 1; // col 1 in both lv_tasks and lv_runs!
                    if (cd->iSubItem == status_col) {
                        wchar_t buf[64]{};
                        ListView_GetItemText(hdr->hwndFrom, static_cast<int>(cd->nmcd.dwItemSpec), status_col, buf, 64);
                        std::wstring s(buf);
                        if (s == L"success") cd->clrText = app->pal.ok_text;
                        else if (s == L"partial") cd->clrText = app->pal.warn_text;
                        else if (s == L"failed") cd->clrText = app->pal.err_text;
                        else if (s == L"Respaldando..." || s == L"running") cd->clrText = app->pal.accent;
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
                    if ((nm->uNewState & LVIS_SELECTED) && nm->iItem >= 0 && static_cast<size_t>(nm->iItem) < app->tasks.size()) {
                        app->selected_task_id = app->tasks[nm->iItem].id;
                        if (app->right_mode != RightMode::TaskDetail) {
                            app->set_right_mode(RightMode::TaskDetail);
                        }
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
                    app->show_run_logs(app->runs[app->task_runs_idx[nm->iItem]]);
                }
            } else if (hdr->idFrom == ID_LV_EXP_SNAPS && hdr->code == LVN_ITEMCHANGED) {
                auto* nm = reinterpret_cast<NMLISTVIEW*>(lp);
                if ((nm->uNewState & LVIS_SELECTED) && nm->iItem >= 0 && static_cast<size_t>(nm->iItem) < app->exp_snaps.size()) {
                    app->load_explorer_files_async(app->exp_repo_id, app->exp_snaps[nm->iItem].id);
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
                    const auto& e = app->exp_files[app->exp_filtered[nm->iItem]];
                    if (!e.is_dir) app->preview_file_async(e.path);
                }
            } else if (hdr->idFrom == ID_LV_EXP_FILES && hdr->code == NM_DBLCLK) {
                int sel = ListView_GetNextItem(app->lv_exp_files, -1, LVNI_SELECTED);
                if (sel >= 0 && static_cast<size_t>(sel) < app->exp_filtered.size()) {
                    const auto& e = app->exp_files[app->exp_filtered[sel]];
                    if (!e.is_dir) app->open_file_ephemeral_async(e.path);
                }
            }
            return 0;
        }

        case WM_COMMAND: {
            if (!app) break;
            int id = LOWORD(wp);
            int code = HIWORD(wp);

            if (id == ID_BTN_MODE_EXPLORER) {
                app->set_right_mode(app->right_mode == RightMode::Explorer ? RightMode::TaskDetail : RightMode::Explorer);
            } else if (id == ID_BTN_MODE_DESTS) {
                app->set_right_mode(app->right_mode == RightMode::Destinations ? RightMode::TaskDetail : RightMode::Destinations);
            } else if (id == ID_BTN_THEME) {
                bool next_dark = !app->dark_mode;
                aoni::gui::set_dark_mode(next_dark);
                app->apply_theme(next_dark);
            } else if (id == ID_TRAY_SHOW) {
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
            } else if (id == ID_TRAY_QUIT) {
                app->allow_exit = true;
                DestroyWindow(hwnd);
            } else if (id == ID_CHK_AUTOSTART) {
                bool want = (SendMessageW(app->chk_autostart, BM_GETCHECK, 0, 0) == BST_CHECKED);
                if (aoni::gui::set_autostart(want)) {
                    app->set_status(want ? "Inicio automático con Windows activado." : "Inicio automático desactivado.");
                }
            } else if (id == ID_BTN_TASK_NEW) {
                auto created = aoni::gui::show_task_editor_dialog(
                    hwnd, app->font_ui, std::nullopt, app->repos,
                    [app](HWND parent) { return app->create_repo_flow(parent); });
                if (created) {
                    try {
                        aoni::Store store(aoni::Store::default_db_path());
                        store.upsert_task(*created);
                        app->selected_task_id = created->id;
                        app->set_right_mode(RightMode::TaskDetail);
                        app->reload_db();
                        app->set_status("Tarea \"" + created->name + "\" creada.");
                    } catch (const std::exception& ex) {
                        MessageBoxW(hwnd, aoni::utf8_to_wide(ex.what()).c_str(), L"Error", MB_ICONERROR);
                    }
                }
            } else if (id == ID_BTN_TASK_EDIT) {
                if (const auto* t = app->find_selected_task()) {
                    auto edited = aoni::gui::show_task_editor_dialog(
                        hwnd, app->font_ui, *t, app->repos,
                        [app](HWND parent) { return app->create_repo_flow(parent); });
                    if (edited) {
                        try {
                            aoni::Store store(aoni::Store::default_db_path());
                            store.upsert_task(*edited);
                            app->selected_task_id = edited->id;
                            app->reload_db();
                            app->set_status("Tarea \"" + edited->name + "\" actualizada.");
                        } catch (const std::exception& ex) {
                            MessageBoxW(hwnd, aoni::utf8_to_wide(ex.what()).c_str(), L"Error", MB_ICONERROR);
                        }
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
                    if (app->right_mode == RightMode::Explorer) app->load_explorer_snapshots_async(r->id, true);
                }
            } else if (id == ID_BTN_DEST_CHECK) {
                int sel = ListView_GetNextItem(app->lv_dests, -1, LVNI_SELECTED);
                if (sel >= 0 && static_cast<size_t>(sel) < app->repos.size()) {
                    std::string rid = app->repos[sel].id;
                    std::string rname = app->repos[sel].name;
                    app->set_status("Verificando integridad de \"" + rname + "\"...");
                    std::thread([app, hwnd, rid, rname]() {
                        try {
                            auto repo = app->get_or_open_repo_cached(rid, true);
                            auto rep = repo->check(false);
                            post_ui(hwnd, [app, rname, rep]() {
                                app->set_status(rep.ok
                                    ? "Integridad OK en \"" + rname + "\" (" + std::to_string(rep.snapshots_checked) + " snapshots en " + fmt_ms(static_cast<double>(rep.duration_ms)) + ")"
                                    : "Error de integridad en \"" + rname + "\"");
                            });
                        } catch (const std::exception& ex) {
                            std::string err = ex.what();
                            post_ui(hwnd, [app, err]() { app->set_status("Error al verificar: " + err); });
                        }
                    }).detach();
                }
            } else if (id == ID_BTN_DEST_DEL) {
                int sel = ListView_GetNextItem(app->lv_dests, -1, LVNI_SELECTED);
                if (sel >= 0 && static_cast<size_t>(sel) < app->repos.size()) {
                    const auto& r = app->repos[sel];
                    if (MessageBoxW(hwnd, (L"¿Quitar destino \"" + aoni::utf8_to_wide(r.name) + L"\"? (No borra archivos del disco)").c_str(), L"Confirmar", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                        aoni::Store store(aoni::Store::default_db_path());
                        store.delete_repository(r.id);
                        app->reload_db();
                    }
                }
            } else if (id == ID_CB_EXP_REPO && code == CBN_SELCHANGE) {
                int sel = static_cast<int>(SendMessageW(app->cb_exp_repo, CB_GETCURSEL, 0, 0));
                if (sel >= 0 && static_cast<size_t>(sel) < app->repos.size()) {
                    app->load_explorer_snapshots_async(app->repos[sel].id, false);
                }
            } else if (id == ID_BTN_EXP_REFRESH) {
                if (!app->exp_repo_id.empty()) app->load_explorer_snapshots_async(app->exp_repo_id, true);
            } else if (id == ID_EDIT_EXP_SEARCH && code == EN_CHANGE) {
                app->rebuild_exp_filter();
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
                                SetWindowTextW(app->btn_exp_mount, L"■ Desmontar");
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
                int sel = ListView_GetNextItem(app->lv_exp_files, -1, LVNI_SELECTED);
                if (sel >= 0 && static_cast<size_t>(sel) < app->exp_filtered.size()) {
                    const auto& e = app->exp_files[app->exp_filtered[sel]];
                    if (!e.is_dir) app->open_file_ephemeral_async(e.path);
                }
            } else if (id == ID_BTN_EXP_RESTORE_SEL || id == ID_BTN_EXP_RESTORE_ALL) {
                if (!app->exp_repo_id.empty() && !app->exp_snap_id.empty()) {
                    std::string sub;
                    if (id == ID_BTN_EXP_RESTORE_SEL) {
                        int sel = ListView_GetNextItem(app->lv_exp_files, -1, LVNI_SELECTED);
                        if (sel >= 0 && static_cast<size_t>(sel) < app->exp_filtered.size()) {
                            sub = app->exp_files[app->exp_filtered[sel]].path;
                        } else {
                            return 0;
                        }
                    }
                    if (auto dest = aoni::gui::pick_folder_dialog(hwnd, L"Elegir carpeta destino para restaurar")) {
                        std::string rid = app->exp_repo_id, sid = app->exp_snap_id, dpath = *dest;
                        app->set_status("Restaurando archivos...");
                        std::thread([app, hwnd, rid, sid, sub, dpath]() {
                            try {
                                auto repo = app->get_or_open_repo_cached(rid, false);
                                auto rep = repo->restore(sid, sub, fs::path(aoni::utf8_to_wide(dpath)));
                                post_ui(hwnd, [app, rep]() {
                                    app->set_status("Restaurados " + std::to_string(rep.files_restored) + " archivo(s) (" +
                                                    fmt_bytes(rep.bytes_restored) + ") en " + fmt_ms(static_cast<double>(rep.duration_ms)));
                                });
                            } catch (const std::exception& ex) {
                                std::string err = ex.what();
                                post_ui(hwnd, [app, err]() { app->set_status("Error al restaurar: " + err); });
                            }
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
            } else if (id == ID_BTN_RUN_IMPORT) {
                if (auto src = aoni::gui::pick_import_file_dialog(hwnd)) {
                    try {
                        auto res = aoni::ImporterRegistry::default_registry().import_file(
                            fs::path(aoni::utf8_to_wide(*src)));
                        if (res.tasks.empty()) {
                            std::string empty_msg = "No se encontraron tareas para importar en el archivo seleccionado.";
                            if (!res.warnings.empty()) empty_msg += "\n\n" + res.warnings.front();
                            MessageBoxW(hwnd, aoni::utf8_to_wide(empty_msg).c_str(), L"Importar tareas", MB_ICONINFORMATION);
                            return 0;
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
                                if (used_names.count(t.name)) {
                                    std::string candidate = t.name + " (importada)";
                                    int n = 2;
                                    while (used_names.count(candidate)) {
                                        candidate = t.name + " (importada " + std::to_string(n++) + ")";
                                    }
                                    t.name = std::move(candidate);
                                }
                                used_names.insert(t.name);
                                store.upsert_task(t);
                                if (first_id.empty()) first_id = t.id;
                            }
                            app->selected_task_id = first_id;
                            app->set_right_mode(RightMode::TaskDetail);
                            app->reload_db();
                            app->set_status(
                                "Importadas " + std::to_string(chosen->size()) +
                                " tarea(s) desde " + res.provider_name + ".");
                        }
                    } catch (const std::exception& ex) {
                        MessageBoxW(hwnd, aoni::utf8_to_wide(ex.what()).c_str(), L"Error al importar", MB_ICONERROR);
                    }
                }
            }
            return 0;
        }

        case WM_CLOSE:
            if (app && !app->allow_exit && app->tray_added) {
                ShowWindow(hwnd, SW_HIDE);
                return 0;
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
            }
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hinst, HINSTANCE, PWSTR cmdline, int show_cmd) {
    HANDLE single_mutex = CreateMutexW(nullptr, TRUE, L"Local\\AoniBackupSingleInstanceMutex");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND prev = FindWindowW(L"AoniBackupMainWin", nullptr)) {
            ShowWindow(prev, SW_RESTORE);
            SetForegroundWindow(prev);
        }
        return 0;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc{sizeof(wc)};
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
    app.font_ui = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    app.font_bold = CreateFontW(-14, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    app.font_mono = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");

    app.hwnd = CreateWindowExW(
        0, L"AoniBackupMainWin", L"AoniBackup",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 1180, 740,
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

    // 1. Top Toolbar
    app.btn_task_new = make_btn(L"+ Nueva", ID_BTN_TASK_NEW, WS_VISIBLE);
    app.btn_task_run = make_btn(L"▶ Respaldar", ID_BTN_TASK_RUN, WS_VISIBLE);
    app.btn_task_cancel = make_btn(L"■ Cancelar", ID_BTN_TASK_CANCEL, WS_VISIBLE | WS_DISABLED);
    app.btn_task_edit = make_btn(L"Editar", ID_BTN_TASK_EDIT, WS_VISIBLE);
    app.btn_task_del = make_btn(L"Eliminar", ID_BTN_TASK_DEL, WS_VISIBLE);
    app.btn_mode_explorer = make_btn(L"Explorador", ID_BTN_MODE_EXPLORER, WS_VISIBLE);
    app.btn_mode_dests = make_btn(L"Destinos", ID_BTN_MODE_DESTS, WS_VISIBLE);
    app.btn_run_export = make_btn(L"Exportar", ID_BTN_RUN_EXPORT, WS_VISIBLE);
    app.btn_run_import = make_btn(L"Importar", ID_BTN_RUN_IMPORT, WS_VISIBLE);
    app.service_running_cached = aoni::is_service_running();
    app.btn_service = make_btn(app.service_running_cached ? L"● Servicio" : L"Servicio", ID_BTN_SERVICE, WS_VISIBLE);
    app.chk_autostart = CreateWindowW(L"BUTTON", L"Iniciar con Windows", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 0, 160, 22, app.hwnd, reinterpret_cast<HMENU>(ID_CHK_AUTOSTART), hinst, nullptr);
    SendMessageW(app.chk_autostart, BM_SETCHECK, aoni::gui::get_autostart() ? BST_CHECKED : BST_UNCHECKED, 0);
    app.btn_theme = make_btn(L"☾ Oscuro", ID_BTN_THEME, WS_VISIBLE);

    // 2. Bottom Status Bar
    app.status_bar = CreateWindowW(L"STATIC", L"  Planificador activo · Cerrar minimiza a la bandeja · Ctrl+D tema", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, 0, 0, 100, 24, app.hwnd, nullptr, hinst, nullptr);
    app.progress_bar = CreateWindowW(PROGRESS_CLASSW, L"", WS_CHILD | PBS_SMOOTH, 0, 0, 100, 18, app.hwnd, nullptr, hinst, nullptr);
    SendMessageW(app.progress_bar, PBM_SETRANGE, 0, MAKELPARAM(0, 100));

    // 3. Left Sidebar: Task List (Cobian style)
    app.lv_tasks = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_LV_TASKS), hinst, nullptr);
    ListView_SetExtendedListViewStyle(app.lv_tasks, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    lv_add_col(app.lv_tasks, 0, L"Tarea", 160);
    lv_add_col(app.lv_tasks, 1, L"Estado", 92);

    // 4. Right Pane: Task Detail + Runs + Logs
    app.edit_task_detail = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_EDIT_TASK_DETAIL), hinst, nullptr);
    app.lv_runs = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_LV_RUNS), hinst, nullptr);
    ListView_SetExtendedListViewStyle(app.lv_runs, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    lv_add_col(app.lv_runs, 0, L"Inicio", 160);
    lv_add_col(app.lv_runs, 1, L"Estado", 95);
    lv_add_col(app.lv_runs, 2, L"Resumen", 540);
    app.edit_run_logs = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_HSCROLL, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_EDIT_RUN_LOGS), hinst, nullptr);

    // 5. Right Pane: Explorer
    app.cb_exp_repo = CreateWindowW(L"COMBOBOX", L"", WS_CHILD | CBS_DROPDOWNLIST, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_CB_EXP_REPO), hinst, nullptr);
    app.btn_exp_refresh = make_btn(L"Actualizar", ID_BTN_EXP_REFRESH);
    app.btn_exp_newrepo = make_btn(L"+ Nuevo destino", ID_BTN_EXP_NEWREPO);
    app.btn_exp_mount = make_btn(L"Montar", ID_BTN_EXP_MOUNT);
    app.btn_exp_open = make_btn(L"Abrir archivo", ID_BTN_EXP_OPEN);
    app.btn_exp_restore_sel = make_btn(L"Restaurar selección", ID_BTN_EXP_RESTORE_SEL);
    app.btn_exp_restore_all = make_btn(L"Restaurar snapshot", ID_BTN_EXP_RESTORE_ALL);

    app.lv_exp_snaps = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_LV_EXP_SNAPS), hinst, nullptr);
    ListView_SetExtendedListViewStyle(app.lv_exp_snaps, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    lv_add_col(app.lv_exp_snaps, 0, L"Fecha", 125);
    lv_add_col(app.lv_exp_snaps, 1, L"Tarea", 70);
    lv_add_col(app.lv_exp_snaps, 2, L"Arch", 42);
    lv_add_col(app.lv_exp_snaps, 3, L"Tamaño", 68);

    app.edit_exp_search = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_EDIT_EXP_SEARCH), hinst, nullptr);
    SendMessageW(app.edit_exp_search, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Buscar archivo o carpeta (Ctrl+F · doble clic para abrir)..."));

    app.lv_exp_files = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_OWNERDATA, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_LV_EXP_FILES), hinst, nullptr);
    ListView_SetExtendedListViewStyle(app.lv_exp_files, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    lv_add_col(app.lv_exp_files, 0, L"Ruta", 320);
    lv_add_col(app.lv_exp_files, 1, L"Tamaño", 85);

    app.edit_exp_preview = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_HSCROLL, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_EDIT_EXP_PREVIEW), hinst, nullptr);

    // 6. Right Pane: Destinations
    app.btn_dest_new = make_btn(L"+ Nuevo destino", ID_BTN_DEST_NEW);
    app.btn_dest_check = make_btn(L"Verificar integridad", ID_BTN_DEST_CHECK);
    app.btn_dest_del = make_btn(L"Quitar", ID_BTN_DEST_DEL);
    app.lv_dests = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_LV_DESTS), hinst, nullptr);
    ListView_SetExtendedListViewStyle(app.lv_dests, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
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

    app.setup_tray();
    app.apply_theme(aoni::gui::get_dark_mode());
    app.reload_db();
    app.set_right_mode(RightMode::TaskDetail);

    RECT rc{};
    GetClientRect(app.hwnd, &rc);
    app.layout(rc.right - rc.left, rc.bottom - rc.top);

    bool minimized = (cmdline && wcsstr(cmdline, L"--minimized") != nullptr);
    if (!minimized) {
        ShowWindow(app.hwnd, show_cmd);
        UpdateWindow(app.hwnd);
    }

    app.start_scheduler_loop();

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && GetActiveWindow() == app.hwnd) {
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            if (ctrl && (msg.wParam == 'D' || msg.wParam == 'd')) {
                SendMessageW(app.hwnd, WM_COMMAND, ID_BTN_THEME, 0);
                continue;
            }
            if (ctrl && (msg.wParam == 'F' || msg.wParam == 'f')) {
                if (app.right_mode != RightMode::Explorer) app.set_right_mode(RightMode::Explorer);
                SetFocus(app.edit_exp_search);
                continue;
            }
            if (ctrl && (msg.wParam == 'N' || msg.wParam == 'n')) {
                if (app.right_mode == RightMode::Destinations) SendMessageW(app.hwnd, WM_COMMAND, ID_BTN_DEST_NEW, 0);
                else SendMessageW(app.hwnd, WM_COMMAND, ID_BTN_TASK_NEW, 0);
                continue;
            }
            if (msg.wParam == VK_F5) {
                if (app.right_mode == RightMode::Explorer) SendMessageW(app.hwnd, WM_COMMAND, ID_BTN_EXP_REFRESH, 0);
                else app.reload_db();
                continue;
            }
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (app.br_bg) DeleteObject(app.br_bg);
    if (app.br_bar) DeleteObject(app.br_bar);
    if (app.br_surface) DeleteObject(app.br_surface);
    DeleteObject(app.font_ui);
    DeleteObject(app.font_bold);
    DeleteObject(app.font_mono);
    CoUninitialize();
    CloseHandle(single_mutex);
    return 0;
}
