#pragma once

#include "core/importers.hpp"
#include "core/models.hpp"
#include "core/notify.hpp"
#include "core/repo.hpp"

#include <windows.h>

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace aoni::gui {

std::optional<std::string> pick_folder_dialog(HWND owner, const wchar_t* title);
std::optional<std::string> pick_file_dialog(HWND owner, const wchar_t* title);
std::optional<std::string> pick_import_file_dialog(
    HWND owner,
    const std::optional<std::filesystem::path>& initial_dir = std::nullopt,
    const std::string& provider_id_hint = "",
    bool auto_discover_if_empty = true);
std::optional<std::string> save_json_dialog(HWND owner, const wchar_t* default_name);
std::optional<std::string> save_text_dialog(HWND owner, const wchar_t* default_name);
void copy_text_to_clipboard(HWND owner, const std::string& text);

bool get_autostart();
bool set_autostart(bool enabled);
bool get_dark_mode();
void set_dark_mode(bool dark);
std::pair<int, int> get_explorer_pane_widths();
void set_explorer_pane_widths(int snap_w, int prev_w);

struct NewRepoFormResult {
    std::string name;
    std::string path;
    int zstd_level = 3;
    std::optional<uint64_t> min_free_bytes;
    std::optional<std::string> existing_key;
    std::string net_user;     // optional account for a \\server\share destination
    std::string net_password;
};

/// Modal dialog to add a generic storage destination (Local/USB, SMB/UNC, Cloud mounted).
std::optional<NewRepoFormResult> show_add_repo_dialog(HWND owner, HFONT font);

struct NetworkAccount {
    std::string user; // empty = use the Windows session's access
    std::string password;
};

/// Asks for the account of an existing network destination.
std::optional<NetworkAccount> show_network_account_dialog(
    HWND owner, HFONT font, const std::string& repo_name, const std::string& current_user);

/// Modal dialog displaying a destination's Recovery Key with Copy button.
/// `newly_created` selects the text shown right after creating a destination vs. viewing it later.
void show_recovery_key_dialog(
    HWND owner, HFONT font, const std::string& repo_name, const std::string& key, bool newly_created = true);

/// Modal dialog to configure Pre-backup and Post-backup hooks (commands, args, exit code 2 = partial).
bool show_hooks_editor_dialog(
    HWND owner,
    HFONT font,
    std::vector<HookConfig>& pre_hooks,
    std::vector<HookConfig>& post_hooks);

struct TaskEditorOutcome {
    TaskConfig task;
    bool run_immediately = false;
};

/// Modal dialog to create or edit a task, with inline "+ Nuevo destino", catch-up toggle,
/// exclusion presets, and optional "Guardar y ejecutar".
std::optional<TaskEditorOutcome> show_task_editor_dialog(
    HWND owner,
    HFONT font,
    const std::optional<TaskConfig>& existing,
    std::vector<RepositoryConfig>& repos,
    const std::function<std::optional<RepositoryConfig>(HWND)>& on_create_repo_inline);

/// Modal dialog showing added, modified, and removed files between two snapshots.
void show_snapshot_diff_dialog(
    HWND owner,
    HFONT font,
    HFONT font_mono,
    const SnapshotDiffReport& report);

struct RestoreDialogResult {
    std::string destination;
    RestoreOverwrite overwrite = RestoreOverwrite::Never;
};

/// Compact modal dialog to choose destination folder and overwrite policy before restoring.
std::optional<RestoreDialogResult> show_restore_options_dialog(
    HWND owner,
    HFONT font,
    const std::string& snapshot_id,
    const std::string& subpath);

/// Modal preview & selection dialog for importing backup tasks from supported formats.
std::optional<std::vector<TaskConfig>> show_import_tasks_dialog(
    HWND owner,
    HFONT font,
    const ImportResult& imported,
    std::vector<RepositoryConfig>& repos,
    const std::function<std::optional<RepositoryConfig>(HWND)>& on_create_repo_inline);

/// Modal dialog to configure Windows desktop notifications and optional HTTP/JSON webhook alerts.
std::optional<NotificationConfig> show_notifications_dialog(
    HWND owner,
    HFONT font,
    const NotificationConfig& current);

struct OptionsDialogResult {
    bool dark_mode = false;
    bool autostart = false;
    bool reset_explorer_panes = false;
};

/// Modal options dialog (appearance theme, Windows autostart, and Explorer layout reset).
std::optional<OptionsDialogResult> show_options_dialog(
    HWND owner,
    HFONT font,
    bool current_dark_mode,
    bool current_autostart,
    bool service_mode);

/// Modal "Acerca de" dialog: name, build version, author, website, license and third-party notices.
void show_about_dialog(HWND owner, bool dark);

} // namespace aoni::gui
