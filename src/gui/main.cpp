#include "core/crypto.hpp"
#include "core/models.hpp"
#include "core/repo.hpp"
#include "core/runner.hpp"
#include "core/scheduler.hpp"
#include "core/store.hpp"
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

enum ControlIds : int {
    ID_NAV_TASKS = 1000,
    ID_NAV_EXPLORER = 1001,
    ID_NAV_DESTS = 1002,
    ID_NAV_RUNS = 1003,
    ID_CHK_AUTOSTART = 1004,
    ID_BTN_THEME = 1005,

    // Tasks tab
    ID_BTN_TASK_NEW = 1101,
    ID_BTN_TASK_RUN = 1102,
    ID_BTN_TASK_CANCEL = 1106,
    ID_BTN_TASK_EDIT = 1103,
    ID_BTN_TASK_DEL = 1104,
    ID_LV_TASKS = 1105,

    // Explorer tab
    ID_CB_EXP_REPO = 1201,
    ID_BTN_EXP_REFRESH = 1202,
    ID_BTN_EXP_NEWREPO = 1203,
    ID_BTN_EXP_OPEN = 1204,
    ID_BTN_EXP_RESTORE_SEL = 1205,
    ID_BTN_EXP_RESTORE_ALL = 1206,
    ID_LV_EXP_SNAPS = 1207,
    ID_EDIT_EXP_SEARCH = 1208,
    ID_LV_EXP_FILES = 1209,
    ID_EDIT_EXP_PREVIEW = 1210,

    // Destinations tab
    ID_BTN_DEST_NEW = 1301,
    ID_BTN_DEST_CHECK = 1302,
    ID_BTN_DEST_DEL = 1303,
    ID_LV_DESTS = 1304,

    // Runs & Logs tab
    ID_BTN_RUN_REFRESH = 1401,
    ID_BTN_RUN_EXPORT = 1402,
    ID_LV_RUNS = 1403,
    ID_EDIT_RUN_LOGS = 1404,

    // Tray menu
    ID_TRAY_SHOW = 2001,
    ID_TRAY_QUIT = 2002,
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
            return "Semanal " + pad2(s.hour) + ":" + pad2(s.minute);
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
    HFONT font_title = nullptr;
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

    // Top bar & bottom status controls
    HWND btn_nav[4]{};
    HWND btn_theme = nullptr;
    HWND status_bar = nullptr;
    HWND progress_bar = nullptr;
    HWND chk_autostart = nullptr;

    // Tab 0: Tasks
    HWND btn_task_new = nullptr, btn_task_run = nullptr, btn_task_cancel = nullptr, btn_task_edit = nullptr, btn_task_del = nullptr;
    HWND lv_tasks = nullptr;

    // Tab 1: Explorer
    HWND cb_exp_repo = nullptr, btn_exp_refresh = nullptr, btn_exp_newrepo = nullptr;
    HWND btn_exp_open = nullptr, btn_exp_restore_sel = nullptr, btn_exp_restore_all = nullptr;
    HWND lv_exp_snaps = nullptr, edit_exp_search = nullptr, lv_exp_files = nullptr, edit_exp_preview = nullptr;

    // Tab 2: Destinations
    HWND btn_dest_new = nullptr, btn_dest_check = nullptr, btn_dest_del = nullptr;
    HWND lv_dests = nullptr;

    // Tab 3: Runs & Logs
    HWND btn_run_refresh = nullptr, btn_run_export = nullptr;
    HWND lv_runs = nullptr, edit_run_logs = nullptr;

    int active_tab = 0;

    // App data
    std::vector<aoni::RepositoryConfig> repos;
    std::vector<aoni::TaskConfig> tasks;
    std::vector<aoni::TaskRunRecord> runs;

    std::mutex active_mu;
    std::unordered_set<std::string> active_task_ids;
    std::atomic<bool> cancel_active_backup{false};
    std::mutex backup_serial_mu;

    // In-memory cached repo handles for instant Explorer clicks!
    std::mutex repo_cache_mu;
    std::unordered_map<std::string, std::shared_ptr<aoni::AoniRepo>> repo_cache;

    // Explorer view state
    std::string exp_repo_id;
    std::vector<aoni::SnapshotSummary> exp_snaps;
    std::string exp_snap_id;
    std::vector<aoni::FileEntry> exp_files;
    std::vector<size_t> exp_filtered;
    std::wstring exp_cache_text; // buffer for LVN_GETDISPINFO

    void set_status(const std::string& msg) {
        std::wstring w = L"  " + aoni::utf8_to_wide(msg);
        SetWindowTextW(status_bar, w.c_str());
    }

    std::shared_ptr<aoni::AoniRepo> get_or_open_repo_cached(const std::string& repo_id, bool force_reopen = false) {
        std::lock_guard<std::mutex> lk(repo_cache_mu);
        if (force_reopen) repo_cache.erase(repo_id);
        auto it = repo_cache.find(repo_id);
        if (it != repo_cache.end()) return it->second;

        aoni::Store store(aoni::Store::default_db_path());
        auto rcfg = store.get_repository(repo_id);
        if (!rcfg) throw std::runtime_error("Destino no encontrado");
        aoni::WindowsCredentialStore creds;
        std::shared_ptr<aoni::AoniRepo> opened = aoni::open_repo_for_config(*rcfg, creds);
        repo_cache[repo_id] = opened;
        return opened;
    }

    void reload_db() {
        try {
            aoni::Store store(aoni::Store::default_db_path());
            repos = store.list_repositories();
            tasks = store.list_tasks();
            runs = store.list_runs("", 50);
        } catch (const std::exception& ex) {
            set_status(std::string("Error SQLite: ") + ex.what());
        }
        refresh_tasks_lv();
        refresh_dests_lv();
        refresh_runs_lv();
        refresh_explorer_combo();
    }

    void refresh_tasks_lv() {
        ListView_DeleteAllItems(lv_tasks);
        std::unordered_map<std::string, std::string> rmap;
        for (const auto& r : repos) rmap[r.id] = r.name;

        std::lock_guard<std::mutex> lk(active_mu);
        for (size_t i = 0; i < tasks.size(); ++i) {
            const auto& t = tasks[i];
            std::string status = !t.enabled ? "Pausada" : "Sin ejecutar";
            std::string last_str = "—";
            if (active_task_ids.count(t.id)) {
                status = "Respaldando...";
            } else {
                for (const auto& r : runs) {
                    if (r.task_id == t.id) {
                        status = aoni::run_status_str(r.status);
                        last_str = aoni::format_unix_local(r.started_unix);
                        break;
                    }
                }
            }
            std::string srcs, dests;
            for (size_t j = 0; j < t.sources.size(); ++j) {
                if (j > 0) srcs += " ; ";
                srcs += t.sources[j];
            }
            for (size_t j = 0; j < t.repository_ids.size(); ++j) {
                if (j > 0) dests += ", ";
                auto it = rmap.find(t.repository_ids[j]);
                dests += (it != rmap.end() ? it->second : t.repository_ids[j]);
            }
            std::string ret = std::to_string(t.retention.daily_min_days) + "d + " +
                              std::to_string(t.retention.monthly_distinct_keep) + " mens.";
            lv_set_row(lv_tasks, static_cast<int>(i), {
                aoni::utf8_to_wide(t.name),
                aoni::utf8_to_wide(status),
                aoni::utf8_to_wide(srcs),
                aoni::utf8_to_wide(dests),
                aoni::utf8_to_wide(describe_schedule(t.schedule)),
                aoni::utf8_to_wide(ret),
                aoni::utf8_to_wide(last_str),
            });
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

    void refresh_runs_lv() {
        ListView_DeleteAllItems(lv_runs);
        for (size_t i = 0; i < runs.size(); ++i) {
            const auto& r = runs[i];
            lv_set_row(lv_runs, static_cast<int>(i), {
                aoni::utf8_to_wide(r.task_name),
                aoni::utf8_to_wide(aoni::format_unix_local(r.started_unix)),
                aoni::utf8_to_wide(aoni::run_status_str(r.status)),
                aoni::utf8_to_wide(r.summary.value_or("")),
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
                    // Normalize LF to CRLF for Win32 multiline EDIT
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

    void run_task_async(const std::string& task_id, bool scheduled) {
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
                aoni::WindowsCredentialStore creds;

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

                auto run = aoni::run_task(store, creds, task_id, on_prog, &cancel_active_backup);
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
                // Invalidate cached repo indexes so Explorer sees new snapshots immediately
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
            aoni::WindowsCredentialStore creds;
            auto [cfg, key] = aoni::register_repository(
                store, creds, form->name, form->path, form->zstd_level, form->min_free_bytes, form->existing_key);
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
        if (btn_theme) {
            SetWindowTextW(btn_theme, dark ? L"☀ Claro" : L"☾ Oscuro");
        }

        const wchar_t* lv_theme = dark ? L"DarkMode_Explorer" : L"Explorer";
        HWND lvs[] = {lv_tasks, lv_exp_snaps, lv_exp_files, lv_dests, lv_runs};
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

    void switch_tab(int idx) {
        active_tab = idx;
        auto show = [](HWND h, bool v) { ShowWindow(h, v ? SW_SHOW : SW_HIDE); };

        bool t0 = (idx == 0), t1 = (idx == 1), t2 = (idx == 2), t3 = (idx == 3);
        show(btn_task_new, t0); show(btn_task_run, t0); show(btn_task_cancel, t0); show(btn_task_edit, t0); show(btn_task_del, t0); show(lv_tasks, t0);
        show(cb_exp_repo, t1); show(btn_exp_refresh, t1); show(btn_exp_newrepo, t1);
        show(btn_exp_open, t1); show(btn_exp_restore_sel, t1); show(btn_exp_restore_all, t1);
        show(lv_exp_snaps, t1); show(edit_exp_search, t1); show(lv_exp_files, t1); show(edit_exp_preview, t1);
        show(btn_dest_new, t2); show(btn_dest_check, t2); show(btn_dest_del, t2); show(lv_dests, t2);
        show(btn_run_refresh, t3); show(btn_run_export, t3); show(lv_runs, t3); show(edit_run_logs, t3);

        for (int i = 0; i < 4; ++i) {
            if (btn_nav[i]) InvalidateRect(btn_nav[i], nullptr, FALSE);
        }

        if (t1 && !exp_repo_id.empty() && exp_snaps.empty()) {
            load_explorer_snapshots_async(exp_repo_id, false);
        }
    }

    void layout(int w, int h) {
        const int header_h = 48;
        const int status_h = 30;
        const int pad = 14;

        // Top navigation bar (Chucao-inspired)
        int nx = 152;
        int nav_w[4] = {88, 108, 94, 96};
        for (int i = 0; i < 4; ++i) {
            MoveWindow(btn_nav[i], nx, 0, nav_w[i], header_h - 1, TRUE);
            nx += nav_w[i] + 4;
        }
        MoveWindow(btn_theme, w - 102, 9, 88, 30, TRUE);
        MoveWindow(chk_autostart, w - 266, 13, 156, 22, TRUE);

        // Bottom status bar
        int sy = h - status_h;
        MoveWindow(status_bar, pad, sy + 2, std::max(100, w - 210 - pad * 2), status_h - 4, TRUE);
        MoveWindow(progress_bar, w - 196 - pad, sy + 6, 196, 18, TRUE);

        // Main content area
        int x = pad, y = header_h + 12, cw = std::max(200, w - pad * 2), ch = std::max(120, h - header_h - status_h - 24);

        // Tab 0: Tasks
        MoveWindow(btn_task_new, x, y, 128, 32, TRUE);
        MoveWindow(btn_task_run, x + 136, y, 146, 32, TRUE);
        MoveWindow(btn_task_cancel, x + 290, y, 94, 32, TRUE);
        MoveWindow(btn_task_edit, x + 392, y, 86, 32, TRUE);
        MoveWindow(btn_task_del, x + 486, y, 86, 32, TRUE);
        MoveWindow(lv_tasks, x, y + 42, cw, ch - 42, TRUE);

        // Tab 1: Explorer
        MoveWindow(cb_exp_repo, x, y + 3, 290, 200, TRUE);
        MoveWindow(btn_exp_refresh, x + 298, y, 88, 30, TRUE);
        MoveWindow(btn_exp_newrepo, x + 394, y, 126, 30, TRUE);
        MoveWindow(btn_exp_restore_all, x + cw - 140, y, 140, 30, TRUE);
        MoveWindow(btn_exp_restore_sel, x + cw - 288, y, 140, 30, TRUE);
        MoveWindow(btn_exp_open, x + cw - 404, y, 108, 30, TRUE);

        int py = y + 40, ph = ch - 40;
        int left_w = std::min(300, cw / 4);
        int right_w = std::min(380, cw / 3);
        int mid_w = std::max(220, cw - left_w - right_w - 16);
        MoveWindow(lv_exp_snaps, x, py, left_w, ph, TRUE);
        MoveWindow(edit_exp_search, x + left_w + 8, py, mid_w, 26, TRUE);
        MoveWindow(lv_exp_files, x + left_w + 8, py + 32, mid_w, ph - 32, TRUE);
        MoveWindow(edit_exp_preview, x + left_w + 8 + mid_w + 8, py, right_w, ph, TRUE);

        // Tab 2: Destinations
        MoveWindow(btn_dest_new, x, y, 136, 32, TRUE);
        MoveWindow(btn_dest_check, x + 144, y, 152, 32, TRUE);
        MoveWindow(btn_dest_del, x + 304, y, 90, 32, TRUE);
        MoveWindow(lv_dests, x, y + 42, cw, ch - 42, TRUE);

        // Tab 3: Runs & Logs
        MoveWindow(btn_run_refresh, x, y, 102, 32, TRUE);
        MoveWindow(btn_run_export, x + 110, y, 232, 32, TRUE);
        int top_h = (ch - 50) / 2;
        MoveWindow(lv_runs, x, y + 42, cw, top_h, TRUE);
        MoveWindow(edit_run_logs, x, y + 50 + top_h, cw, ch - 50 - top_h, TRUE);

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
            for (int i = 0; i < 15 && !stop_scheduler; ++i) std::this_thread::sleep_for(std::chrono::seconds(1));
            while (!stop_scheduler) {
                try {
                    aoni::Store store(aoni::Store::default_db_path());
                    auto all_tasks = store.list_tasks();
                    int64_t now = aoni::now_unix_secs();
                    for (const auto& t : all_tasks) {
                        if (!t.enabled) continue;
                        auto rlist = store.list_runs(t.id, 1);
                        std::optional<int64_t> last_u = rlist.empty() ? std::nullopt : std::optional<int64_t>(rlist[0].started_unix);
                        // Use 0 as created_unix fallback if older than now
                        if (aoni::schedule_is_due(t.schedule, last_u, 0, now)) {
                            run_task_async(t.id, true);
                        }
                    }
                } catch (...) {}
                for (int i = 0; i < 30 && !stop_scheduler; ++i) std::this_thread::sleep_for(std::chrono::seconds(1));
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
                const int header_h = 48;
                const int status_h = 30;

                // Top header bar
                RECT hdr{0, 0, rc.right, header_h};
                SetDCBrushColor(dc, app->pal.bar);
                FillRect(dc, &hdr, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

                // App icon + brand title in top-left (Chucao-inspired)
                if (app->icon_app) {
                    DrawIconEx(dc, 14, 12, app->icon_app, 24, 24, 0, nullptr, DI_NORMAL);
                }
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, app->pal.ink);
                HGDIOBJ old_f = SelectObject(dc, app->font_title);
                RECT title_rc{46, 0, 150, header_h};
                DrawTextW(dc, L"AoniBackup", -1, &title_rc, DT_SINGLELINE | DT_VCENTER);
                SelectObject(dc, old_f);

                // 1px subtle divider under header
                RECT line_top{0, header_h - 1, rc.right, header_h};
                SetDCBrushColor(dc, app->pal.border);
                FillRect(dc, &line_top, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

                // Main content background
                RECT body{0, header_h, rc.right, rc.bottom - status_h};
                SetDCBrushColor(dc, app->pal.bg);
                FillRect(dc, &body, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

                // 1px subtle divider above status bar
                RECT line_bot{0, rc.bottom - status_h, rc.right, rc.bottom - status_h + 1};
                SetDCBrushColor(dc, app->pal.border);
                FillRect(dc, &line_bot, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

                // Bottom status bar background
                RECT bot{0, rc.bottom - status_h + 1, rc.right, rc.bottom};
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
            if (id >= ID_NAV_TASKS && id <= ID_NAV_RUNS) {
                var = FlatBtnVariant::NavTab;
                active_nav = (app->active_tab == (id - ID_NAV_TASKS));
            } else if (id == ID_BTN_THEME) {
                var = FlatBtnVariant::Ghost;
            } else if (id == ID_BTN_TASK_NEW || id == ID_BTN_TASK_RUN || id == ID_BTN_DEST_NEW || id == ID_BTN_EXP_NEWREPO) {
                var = FlatBtnVariant::Primary;
            } else if (id == ID_BTN_TASK_CANCEL || id == ID_BTN_TASK_DEL || id == ID_BTN_DEST_DEL) {
                var = FlatBtnVariant::Danger;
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
            if (ctrl == app->edit_exp_preview || ctrl == app->edit_run_logs) {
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
                    int status_col = (hdr->idFrom == ID_LV_TASKS) ? 1 : 2;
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
            } else if (hdr->idFrom == ID_LV_RUNS && hdr->code == LVN_ITEMCHANGED) {
                auto* nm = reinterpret_cast<NMLISTVIEW*>(lp);
                if ((nm->uNewState & LVIS_SELECTED) && nm->iItem >= 0 && static_cast<size_t>(nm->iItem) < app->runs.size()) {
                    const auto& r = app->runs[nm->iItem];
                    std::ostringstream os;
                    os << "Tarea: " << r.task_name << " (" << aoni::run_status_str(r.status) << ")\r\n";
                    for (const auto& d : r.destination_results) {
                        os << "  * " << d.repository_name << ": " << aoni::run_status_str(d.status);
                        if (d.error_message) os << " — " << *d.error_message;
                        else os << " (nuevos=" << d.files_new << ", modif=" << d.files_changed
                                << ", sin cambios=" << d.files_unmodified
                                << ", escrito=" << fmt_bytes(d.data_added_packed_bytes)
                                << ", " << fmt_ms(static_cast<double>(d.duration_ms)) << ")";
                        os << "\r\n";
                    }
                    os << "------------------------------------------------------------\r\n";
                    try {
                        aoni::Store store(aoni::Store::default_db_path());
                        for (const auto& l : store.list_logs(r.id)) {
                            os << "[" << l.timestamp << "] " << l.level << "  " << l.message << "\r\n";
                        }
                    } catch (...) {}
                    SetWindowTextW(app->edit_run_logs, aoni::utf8_to_wide(os.str()).c_str());
                }
            }
            return 0;
        }

        case WM_COMMAND: {
            if (!app) break;
            int id = LOWORD(wp);
            int code = HIWORD(wp);

            if (id >= ID_NAV_TASKS && id <= ID_NAV_RUNS) {
                app->switch_tab(id - ID_NAV_TASKS);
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
                        app->reload_db();
                        app->set_status("Tarea \"" + created->name + "\" creada.");
                    } catch (const std::exception& ex) {
                        MessageBoxW(hwnd, aoni::utf8_to_wide(ex.what()).c_str(), L"Error", MB_ICONERROR);
                    }
                }
            } else if (id == ID_BTN_TASK_EDIT) {
                int sel = ListView_GetNextItem(app->lv_tasks, -1, LVNI_SELECTED);
                if (sel >= 0 && static_cast<size_t>(sel) < app->tasks.size()) {
                    auto edited = aoni::gui::show_task_editor_dialog(
                        hwnd, app->font_ui, app->tasks[sel], app->repos,
                        [app](HWND parent) { return app->create_repo_flow(parent); });
                    if (edited) {
                        try {
                            aoni::Store store(aoni::Store::default_db_path());
                            store.upsert_task(*edited);
                            app->reload_db();
                            app->set_status("Tarea \"" + edited->name + "\" actualizada.");
                        } catch (const std::exception& ex) {
                            MessageBoxW(hwnd, aoni::utf8_to_wide(ex.what()).c_str(), L"Error", MB_ICONERROR);
                        }
                    }
                }
            } else if (id == ID_BTN_TASK_RUN) {
                int sel = ListView_GetNextItem(app->lv_tasks, -1, LVNI_SELECTED);
                if (sel >= 0 && static_cast<size_t>(sel) < app->tasks.size()) {
                    app->run_task_async(app->tasks[sel].id, false);
                }
            } else if (id == ID_BTN_TASK_CANCEL) {
                app->cancel_active_backup.store(true, std::memory_order_relaxed);
                app->set_status("Cancelando backup en curso...");
            } else if (id == ID_BTN_TASK_DEL) {
                int sel = ListView_GetNextItem(app->lv_tasks, -1, LVNI_SELECTED);
                if (sel >= 0 && static_cast<size_t>(sel) < app->tasks.size()) {
                    const auto& t = app->tasks[sel];
                    if (MessageBoxW(hwnd, (L"¿Eliminar la tarea \"" + aoni::utf8_to_wide(t.name) + L"\"?").c_str(), L"Confirmar", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                        aoni::Store store(aoni::Store::default_db_path());
                        store.delete_task(t.id);
                        app->reload_db();
                    }
                }
            } else if (id == ID_BTN_DEST_NEW || id == ID_BTN_EXP_NEWREPO) {
                if (auto r = app->create_repo_flow(hwnd)) {
                    if (app->active_tab == 1) app->load_explorer_snapshots_async(r->id, true);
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
            } else if (id == ID_BTN_RUN_REFRESH) {
                app->reload_db();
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
    // Single-instance mutex (prevents double scheduler)
    HANDLE single_mutex = CreateMutexW(nullptr, TRUE, L"Local\\AoniBackupSingleInstanceMutex");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND prev = FindWindowW(L"AoniBackupMainWin", nullptr)) {
            ShowWindow(prev, SW_RESTORE);
            SetForegroundWindow(prev);
        }
        return 0;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_TAB_CLASSES | ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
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
    app.font_title = CreateFontW(-16, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    app.font_mono = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");

    app.hwnd = CreateWindowExW(
        0, L"AoniBackupMainWin", L"AoniBackup",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 1160, 750,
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

    // Chucao-inspired Top Navigation Bar
    app.btn_nav[0] = make_btn(L"Tareas", ID_NAV_TASKS, WS_VISIBLE);
    app.btn_nav[1] = make_btn(L"Explorador", ID_NAV_EXPLORER, WS_VISIBLE);
    app.btn_nav[2] = make_btn(L"Destinos", ID_NAV_DESTS, WS_VISIBLE);
    app.btn_nav[3] = make_btn(L"Historial", ID_NAV_RUNS, WS_VISIBLE);
    app.btn_theme = make_btn(L"☾ Oscuro", ID_BTN_THEME, WS_VISIBLE);

    app.status_bar = CreateWindowW(L"STATIC", L"  Planificador activo · Cerrar minimiza a la bandeja · Ctrl+1..4 tabs · Ctrl+D tema", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, 0, 0, 100, 24, app.hwnd, nullptr, hinst, nullptr);
    app.progress_bar = CreateWindowW(PROGRESS_CLASSW, L"", WS_CHILD | PBS_SMOOTH, 0, 0, 100, 18, app.hwnd, nullptr, hinst, nullptr);
    SendMessageW(app.progress_bar, PBM_SETRANGE, 0, MAKELPARAM(0, 100));
    app.chk_autostart = CreateWindowW(L"BUTTON", L"Iniciar con Windows", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 0, 160, 22, app.hwnd, reinterpret_cast<HMENU>(ID_CHK_AUTOSTART), hinst, nullptr);
    SendMessageW(app.chk_autostart, BM_SETCHECK, aoni::gui::get_autostart() ? BST_CHECKED : BST_UNCHECKED, 0);

    // Tab 0: Tasks
    app.btn_task_new = make_btn(L"+ Nueva tarea", ID_BTN_TASK_NEW, WS_VISIBLE);
    app.btn_task_run = make_btn(L"▶ Respaldar ahora", ID_BTN_TASK_RUN, WS_VISIBLE);
    app.btn_task_cancel = make_btn(L"Cancelar", ID_BTN_TASK_CANCEL, WS_VISIBLE | WS_DISABLED);
    app.btn_task_edit = make_btn(L"Editar", ID_BTN_TASK_EDIT, WS_VISIBLE);
    app.btn_task_del = make_btn(L"Eliminar", ID_BTN_TASK_DEL, WS_VISIBLE);
    app.lv_tasks = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_LV_TASKS), hinst, nullptr);
    ListView_SetExtendedListViewStyle(app.lv_tasks, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    lv_add_col(app.lv_tasks, 0, L"Tarea", 155);
    lv_add_col(app.lv_tasks, 1, L"Estado", 105);
    lv_add_col(app.lv_tasks, 2, L"Orígenes", 260);
    lv_add_col(app.lv_tasks, 3, L"Destinos", 160);
    lv_add_col(app.lv_tasks, 4, L"Programación", 115);
    lv_add_col(app.lv_tasks, 5, L"Retención", 110);
    lv_add_col(app.lv_tasks, 6, L"Última ejecución", 145);

    // Tab 1: Explorer
    app.cb_exp_repo = CreateWindowW(L"COMBOBOX", L"", WS_CHILD | CBS_DROPDOWNLIST, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_CB_EXP_REPO), hinst, nullptr);
    app.btn_exp_refresh = make_btn(L"Actualizar", ID_BTN_EXP_REFRESH);
    app.btn_exp_newrepo = make_btn(L"+ Nuevo destino", ID_BTN_EXP_NEWREPO);
    app.btn_exp_open = make_btn(L"Abrir archivo", ID_BTN_EXP_OPEN);
    app.btn_exp_restore_sel = make_btn(L"Restaurar selección", ID_BTN_EXP_RESTORE_SEL);
    app.btn_exp_restore_all = make_btn(L"Restaurar snapshot", ID_BTN_EXP_RESTORE_ALL);

    app.lv_exp_snaps = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_LV_EXP_SNAPS), hinst, nullptr);
    ListView_SetExtendedListViewStyle(app.lv_exp_snaps, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    lv_add_col(app.lv_exp_snaps, 0, L"Fecha", 130);
    lv_add_col(app.lv_exp_snaps, 1, L"Tarea", 80);
    lv_add_col(app.lv_exp_snaps, 2, L"Arch", 45);
    lv_add_col(app.lv_exp_snaps, 3, L"Tamaño", 70);

    app.edit_exp_search = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_EDIT_EXP_SEARCH), hinst, nullptr);
    SendMessageW(app.edit_exp_search, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Buscar archivo o carpeta (Ctrl+F · doble clic para abrir sin extraer)..."));

    app.lv_exp_files = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_OWNERDATA, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_LV_EXP_FILES), hinst, nullptr);
    ListView_SetExtendedListViewStyle(app.lv_exp_files, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    lv_add_col(app.lv_exp_files, 0, L"Ruta", 340);
    lv_add_col(app.lv_exp_files, 1, L"Tamaño", 90);

    app.edit_exp_preview = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_HSCROLL, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_EDIT_EXP_PREVIEW), hinst, nullptr);

    // Tab 2: Destinations
    app.btn_dest_new = make_btn(L"+ Nuevo destino", ID_BTN_DEST_NEW);
    app.btn_dest_check = make_btn(L"Verificar integridad", ID_BTN_DEST_CHECK);
    app.btn_dest_del = make_btn(L"Quitar", ID_BTN_DEST_DEL);
    app.lv_dests = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_LV_DESTS), hinst, nullptr);
    ListView_SetExtendedListViewStyle(app.lv_dests, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    lv_add_col(app.lv_dests, 0, L"Nombre", 160);
    lv_add_col(app.lv_dests, 1, L"Ubicación", 360);
    lv_add_col(app.lv_dests, 2, L"Protección", 180);
    lv_add_col(app.lv_dests, 3, L"Espacio mín", 100);
    lv_add_col(app.lv_dests, 4, L"Creado", 160);

    // Tab 3: Runs & Logs
    app.btn_run_refresh = make_btn(L"Actualizar", ID_BTN_RUN_REFRESH);
    app.btn_run_export = make_btn(L"Exportar configuración (sin claves)", ID_BTN_RUN_EXPORT);
    app.lv_runs = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_LV_RUNS), hinst, nullptr);
    ListView_SetExtendedListViewStyle(app.lv_runs, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    lv_add_col(app.lv_runs, 0, L"Tarea", 180);
    lv_add_col(app.lv_runs, 1, L"Inicio", 160);
    lv_add_col(app.lv_runs, 2, L"Estado", 100);
    lv_add_col(app.lv_runs, 3, L"Resumen", 460);
    app.edit_run_logs = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_HSCROLL, 0, 0, 10, 10, app.hwnd, reinterpret_cast<HMENU>(ID_EDIT_RUN_LOGS), hinst, nullptr);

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
    app.switch_tab(0);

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
        // Global keyboard shortcuts (Ctrl+1..4, Ctrl+N, Ctrl+F, Ctrl+D, F5)
        if (msg.message == WM_KEYDOWN && GetActiveWindow() == app.hwnd) {
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            if (ctrl && msg.wParam >= '1' && msg.wParam <= '4') {
                app.switch_tab(static_cast<int>(msg.wParam - '1'));
                continue;
            }
            if (ctrl && (msg.wParam == 'D' || msg.wParam == 'd')) {
                SendMessageW(app.hwnd, WM_COMMAND, ID_BTN_THEME, 0);
                continue;
            }
            if (ctrl && (msg.wParam == 'F' || msg.wParam == 'f')) {
                if (app.active_tab != 1) app.switch_tab(1);
                SetFocus(app.edit_exp_search);
                continue;
            }
            if (ctrl && (msg.wParam == 'N' || msg.wParam == 'n')) {
                if (app.active_tab == 2) SendMessageW(app.hwnd, WM_COMMAND, ID_BTN_DEST_NEW, 0);
                else SendMessageW(app.hwnd, WM_COMMAND, ID_BTN_TASK_NEW, 0);
                continue;
            }
            if (msg.wParam == VK_F5) {
                if (app.active_tab == 1) SendMessageW(app.hwnd, WM_COMMAND, ID_BTN_EXP_REFRESH, 0);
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
    DeleteObject(app.font_title);
    DeleteObject(app.font_mono);
    CoUninitialize();
    CloseHandle(single_mutex);
    return 0;
}
