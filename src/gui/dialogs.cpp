#include "gui/dialogs.hpp"
#include "core/autostart.hpp"
#include "core/service.hpp"
#include "core/crypto.hpp"
#include "gui/resource.h"
#include "gui/theme.hpp"

#include <commctrl.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <algorithm>
#include <sstream>

namespace aoni::gui {

namespace {

std::string get_win_text(HWND h) {
    int len = GetWindowTextLengthW(h);
    if (len <= 0) return {};
    std::wstring w(static_cast<size_t>(len), L'\0');
    GetWindowTextW(h, w.data(), len + 1);
    return wide_to_utf8(w);
}

void set_font_all(HWND parent, HFONT font) {
    EnumChildWindows(
        parent,
        [](HWND child, LPARAM lp) -> BOOL {
            SendMessageW(child, WM_SETFONT, static_cast<WPARAM>(lp), TRUE);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(font));
}

void center_window(HWND hwnd, HWND owner) {
    RECT rc{}, orc{};
    GetWindowRect(hwnd, &rc);
    if (owner && GetWindowRect(owner, &orc)) {
        int x = orc.left + ((orc.right - orc.left) - (rc.right - rc.left)) / 2;
        int y = orc.top + ((orc.bottom - orc.top) - (rc.bottom - rc.top)) / 2;
        SetWindowPos(hwnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    }
}

void run_modal_loop(HWND dlg, HWND owner, bool& running) {
    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOW);
    UpdateWindow(dlg);

    MSG msg{};
    while (running && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (owner) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
    DestroyWindow(dlg);
}

} // namespace

std::optional<std::string> pick_folder_dialog(HWND owner, const wchar_t* title) {
    IFileOpenDialog* pfd = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pfd)))) {
        return std::nullopt;
    }
    DWORD opts = 0;
    pfd->GetOptions(&opts);
    pfd->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    if (title) pfd->SetTitle(title);

    std::optional<std::string> result;
    if (SUCCEEDED(pfd->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(pfd->GetResult(&item))) {
            PWSTR psz = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &psz))) {
                result = wide_to_utf8(psz);
                CoTaskMemFree(psz);
            }
            item->Release();
        }
    }
    pfd->Release();
    return result;
}

std::optional<std::string> pick_file_dialog(HWND owner, const wchar_t* title) {
    IFileOpenDialog* pfd = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pfd)))) {
        return std::nullopt;
    }
    DWORD opts = 0;
    pfd->GetOptions(&opts);
    pfd->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
    COMDLG_FILTERSPEC spec[] = {
        {L"Scripts y ejecutables (*.exe;*.ps1;*.bat;*.cmd)", L"*.exe;*.ps1;*.bat;*.cmd"},
        {L"Todos los archivos (*.*)", L"*.*"}
    };
    pfd->SetFileTypes(2, spec);
    if (title) pfd->SetTitle(title);

    std::optional<std::string> result;
    if (SUCCEEDED(pfd->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(pfd->GetResult(&item))) {
            PWSTR psz = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &psz))) {
                result = wide_to_utf8(psz);
                CoTaskMemFree(psz);
            }
            item->Release();
        }
    }
    pfd->Release();
    return result;
}

std::optional<std::string> pick_import_file_dialog(
    HWND owner,
    const std::optional<std::filesystem::path>& initial_dir,
    const std::string& provider_id_hint,
    bool auto_discover_if_empty) {
    IFileOpenDialog* pfd = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pfd)))) {
        return std::nullopt;
    }
    DWORD opts = 0;
    pfd->GetOptions(&opts);
    pfd->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
    COMDLG_FILTERSPEC spec[] = {
        {L"Formatos soportados (*.lst;*.bkp;*.kls;*.kbp;*.xml;*.json)", L"*.lst;*.bkp;*.kls;*.kbp;*.xml;*.json"},
        {L"Cobian Reflector / Backup 11 (*.lst)", L"*.lst"},
        {L"KLS Backup (*.bkp;*.kls;*.kbp;*.xml)", L"*.bkp;*.kls;*.kbp;*.xml"},
        {L"AoniBackup JSON (*.json)", L"*.json"},
        {L"Todos los archivos (*.*)", L"*.*"}
    };
    pfd->SetFileTypes(5, spec);
    if (provider_id_hint == "cobian") pfd->SetFileTypeIndex(2);
    else if (provider_id_hint == "kls") pfd->SetFileTypeIndex(3);
    else if (provider_id_hint == "aoni") pfd->SetFileTypeIndex(4);
    else pfd->SetFileTypeIndex(1);

    std::optional<std::filesystem::path> target_dir;
    std::error_code ec;
    if (initial_dir && !initial_dir->empty() && std::filesystem::is_directory(*initial_dir, ec) && !ec) {
        target_dir = *initial_dir;
    } else if (auto_discover_if_empty) {
        target_dir = ImporterRegistry::default_registry().best_default_directory(provider_id_hint);
    }
    if (target_dir) {
        IShellItem* folder_item = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(target_dir->c_str(), nullptr, IID_PPV_ARGS(&folder_item)))) {
            pfd->SetFolder(folder_item);
            folder_item->Release();
        }
    }

    pfd->SetTitle(L"Importar tareas de backup (Cobian, KLS, AoniBackup)");

    std::optional<std::string> result;
    if (SUCCEEDED(pfd->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(pfd->GetResult(&item))) {
            PWSTR psz = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &psz))) {
                result = wide_to_utf8(psz);
                CoTaskMemFree(psz);
            }
            item->Release();
        }
    }
    pfd->Release();
    return result;
}

std::optional<std::string> save_json_dialog(HWND owner, const wchar_t* default_name) {
    IFileSaveDialog* pfd = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pfd)))) {
        return std::nullopt;
    }
    COMDLG_FILTERSPEC spec[] = {{L"JSON (*.json)", L"*.json"}};
    pfd->SetFileTypes(1, spec);
    pfd->SetDefaultExtension(L"json");
    if (default_name) pfd->SetFileName(default_name);

    std::optional<std::string> result;
    if (SUCCEEDED(pfd->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(pfd->GetResult(&item))) {
            PWSTR psz = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &psz))) {
                result = wide_to_utf8(psz);
                CoTaskMemFree(psz);
            }
            item->Release();
        }
    }
    pfd->Release();
    return result;
}

std::optional<std::string> save_text_dialog(HWND owner, const wchar_t* default_name) {
    IFileSaveDialog* pfd = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pfd)))) {
        return std::nullopt;
    }
    COMDLG_FILTERSPEC spec[] = {
        {L"Archivo de texto (*.txt)", L"*.txt"},
        {L"Todos los archivos (*.*)", L"*.*"}
    };
    pfd->SetFileTypes(2, spec);
    pfd->SetDefaultExtension(L"txt");
    if (default_name) pfd->SetFileName(default_name);

    std::optional<std::string> result;
    if (SUCCEEDED(pfd->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(pfd->GetResult(&item))) {
            PWSTR psz = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &psz))) {
                result = wide_to_utf8(psz);
                CoTaskMemFree(psz);
            }
            item->Release();
        }
    }
    pfd->Release();
    return result;
}

void copy_text_to_clipboard(HWND owner, const std::string& text) {
    std::wstring w = utf8_to_wide(text);
    if (!OpenClipboard(owner)) return;
    EmptyClipboard();
    size_t bytes = (w.size() + 1) * sizeof(wchar_t);
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hg) {
        void* p = GlobalLock(hg);
        if (p) {
            std::memcpy(p, w.c_str(), bytes);
            GlobalUnlock(hg);
            SetClipboardData(CF_UNICODETEXT, hg);
        }
    }
    CloseClipboard();
}

bool get_autostart() {
    return aoni::autostart_enabled(aoni::is_service_installed());
}

bool set_autostart(bool enabled) {
    wchar_t exe[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return false;
    return aoni::set_autostart_entry(aoni::is_service_installed(), enabled, exe);
}

bool get_dark_mode() {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\AoniBackup", 0, KEY_READ, &hk) != ERROR_SUCCESS) {
        return false;
    }
    DWORD val = 0, sz = sizeof(val);
    bool dark = (RegQueryValueExW(hk, L"DarkMode", nullptr, nullptr, reinterpret_cast<LPBYTE>(&val), &sz) == ERROR_SUCCESS && val != 0);
    RegCloseKey(hk);
    return dark;
}

void set_dark_mode(bool dark) {
    HKEY hk = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\AoniBackup", 0, nullptr, 0, KEY_WRITE, nullptr, &hk, nullptr) == ERROR_SUCCESS) {
        DWORD val = dark ? 1 : 0;
        RegSetValueExW(hk, L"DarkMode", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
        RegCloseKey(hk);
    }
}

std::pair<int, int> get_explorer_pane_widths() {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\AoniBackup", 0, KEY_READ, &hk) != ERROR_SUCCESS) {
        return {0, 0};
    }
    DWORD snap = 0, prev = 0, sz = sizeof(DWORD);
    if (RegQueryValueExW(hk, L"ExplorerSnapWidth", nullptr, nullptr, reinterpret_cast<LPBYTE>(&snap), &sz) != ERROR_SUCCESS) {
        snap = 0;
    }
    sz = sizeof(DWORD);
    if (RegQueryValueExW(hk, L"ExplorerPreviewWidth", nullptr, nullptr, reinterpret_cast<LPBYTE>(&prev), &sz) != ERROR_SUCCESS) {
        prev = 0;
    }
    RegCloseKey(hk);
    return {static_cast<int>(snap), static_cast<int>(prev)};
}

void set_explorer_pane_widths(int snap_w, int prev_w) {
    HKEY hk = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\AoniBackup", 0, nullptr, 0, KEY_WRITE, nullptr, &hk, nullptr) == ERROR_SUCCESS) {
        DWORD s = static_cast<DWORD>(std::max(0, snap_w));
        DWORD p = static_cast<DWORD>(std::max(0, prev_w));
        RegSetValueExW(hk, L"ExplorerSnapWidth", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&s), sizeof(s));
        RegSetValueExW(hk, L"ExplorerPreviewWidth", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&p), sizeof(p));
        RegCloseKey(hk);
    }
}

// ============================================================================
// Modal 1: Add Destination Repository (generic storage types)
// ============================================================================

namespace {
struct AddRepoState {
    bool running = true;
    bool accepted = false;
    NewRepoFormResult res;
    HWND combo_kind = nullptr;
    HWND lbl_hint = nullptr;
    HWND edit_path = nullptr;
    HWND edit_name = nullptr;
    HWND edit_zstd = nullptr;
    HWND edit_minfree = nullptr;
    HWND edit_key = nullptr;
    HWND edit_user = nullptr;
    HWND edit_pass = nullptr;
};

const wchar_t* storage_hint(int idx) {
    switch (idx) {
        case 1: return L"Carpeta compartida en otro equipo o NAS de tu red (ej: \\\\servidor\\backups\\AoniBackup).";
        case 2: return L"Cualquier unidad o carpeta sincronizada en la nube montada en Windows.";
        default: return L"Disco interno, disco externo USB o partición local (ej: D:\\Backups\\AoniBackup).";
    }
}

LRESULT CALLBACK add_repo_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<AddRepoState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);
            if (!st) break;
            if (id == 101 && code == CBN_SELCHANGE) {
                int sel = static_cast<int>(SendMessageW(st->combo_kind, CB_GETCURSEL, 0, 0));
                SetWindowTextW(st->lbl_hint, storage_hint(sel));
            } else if (id == 102) {
                if (auto p = pick_folder_dialog(hwnd, L"Elegir carpeta destino del almacenamiento")) {
                    SetWindowTextW(st->edit_path, utf8_to_wide(*p).c_str());
                    if (get_win_text(st->edit_name).empty()) {
                        size_t slash = p->find_last_of("\\/");
                        std::string def_name = (slash != std::string::npos && slash + 1 < p->size()) ? p->substr(slash + 1) : "Destino";
                        SetWindowTextW(st->edit_name, utf8_to_wide(def_name).c_str());
                    }
                }
            } else if (id == IDOK) {
                std::string name = get_win_text(st->edit_name);
                std::string path = get_win_text(st->edit_path);
                if (name.empty() || path.empty()) {
                    MessageBoxW(hwnd, L"Completá el nombre y la ubicación del destino.", L"AoniBackup", MB_ICONWARNING);
                    return 0;
                }
                st->res.name = name;
                st->res.path = path;
                try { st->res.zstd_level = std::clamp(std::stoi(get_win_text(st->edit_zstd)), 0, 22); } catch (...) { st->res.zstd_level = 3; }
                try {
                    uint64_t mib = std::stoull(get_win_text(st->edit_minfree));
                    if (mib > 0) st->res.min_free_bytes = mib * 1024ULL * 1024ULL;
                } catch (...) {}
                std::string k = get_win_text(st->edit_key);
                if (!k.empty()) st->res.existing_key = k;
                st->res.net_user = get_win_text(st->edit_user);
                if (!st->res.net_user.empty()) {
                    if (!path.starts_with("\\\\") && !path.starts_with("//")) {
                        MessageBoxW(hwnd, L"El usuario de red solo se usa con rutas \\\\servidor\\recurso.", L"AoniBackup", MB_ICONWARNING);
                        return 0;
                    }
                    st->res.net_password = get_win_text(st->edit_pass);
                }
                st->accepted = true;
                st->running = false;
            } else if (id == IDCANCEL) {
                st->running = false;
            }
            return 0;
        }
        case WM_CLOSE:
            if (st) st->running = false;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace

std::optional<NewRepoFormResult> show_add_repo_dialog(HWND owner, HFONT font) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = add_repo_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"AoniAddRepoDlg";
        RegisterClassW(&wc);
        reg = true;
    }

    AddRepoState st;
    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, L"AoniAddRepoDlg", L"Nuevo destino de almacenamiento",
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
        0, 0, 560, 445, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowLongPtrW(dlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&st));

    int y = 14;
    CreateWindowW(L"STATIC", L"Tipo de almacenamiento:", WS_CHILD | WS_VISIBLE, 16, y, 520, 18, dlg, nullptr, nullptr, nullptr);
    y += 20;
    st.combo_kind = CreateWindowW(L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_TABSTOP, 16, y, 512, 120, dlg, reinterpret_cast<HMENU>(101), nullptr, nullptr);
    SendMessageW(st.combo_kind, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Disco local / USB"));
    SendMessageW(st.combo_kind, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Red local (SMB / UNC)"));
    SendMessageW(st.combo_kind, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Unidad o carpeta en la nube"));
    SendMessageW(st.combo_kind, CB_SETCURSEL, 0, 0);
    y += 28;
    st.lbl_hint = CreateWindowW(L"STATIC", storage_hint(0), WS_CHILD | WS_VISIBLE, 16, y, 512, 30, dlg, nullptr, nullptr, nullptr);
    y += 34;

    CreateWindowW(L"STATIC", L"Ubicación:", WS_CHILD | WS_VISIBLE, 16, y, 512, 18, dlg, nullptr, nullptr, nullptr);
    y += 20;
    st.edit_path = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP, 16, y, 404, 24, dlg, nullptr, nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"Elegir...", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 428, y, 100, 24, dlg, reinterpret_cast<HMENU>(102), nullptr, nullptr);
    y += 34;

    CreateWindowW(L"STATIC", L"Nombre para identificar este destino:", WS_CHILD | WS_VISIBLE, 16, y, 512, 18, dlg, nullptr, nullptr, nullptr);
    y += 20;
    st.edit_name = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP, 16, y, 512, 24, dlg, nullptr, nullptr, nullptr);
    y += 34;

    CreateWindowW(L"STATIC", L"Compresión zstd (0=off, 3=auto, 10+=max):", WS_CHILD | WS_VISIBLE, 16, y, 260, 18, dlg, nullptr, nullptr, nullptr);
    CreateWindowW(L"STATIC", L"Espacio libre mínimo (MiB):", WS_CHILD | WS_VISIBLE, 210, y, 200, 18, dlg, nullptr, nullptr, nullptr);
    y += 20;
    st.edit_zstd = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"3", WS_CHILD | WS_VISIBLE | ES_NUMBER | WS_TABSTOP, 16, y, 120, 24, dlg, nullptr, nullptr, nullptr);
    st.edit_minfree = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"512", WS_CHILD | WS_VISIBLE | ES_NUMBER | WS_TABSTOP, 210, y, 140, 24, dlg, nullptr, nullptr, nullptr);
    y += 34;

    CreateWindowW(L"STATIC", L"Recovery Key existente (opcional — solo para conectar un backup ya creado):", WS_CHILD | WS_VISIBLE, 16, y, 512, 18, dlg, nullptr, nullptr, nullptr);
    y += 20;
    st.edit_key = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP, 16, y, 512, 24, dlg, nullptr, nullptr, nullptr);
    y += 34;

    CreateWindowW(L"STATIC", L"Usuario de red (opcional):", WS_CHILD | WS_VISIBLE, 16, y, 250, 18, dlg, nullptr, nullptr, nullptr);
    CreateWindowW(L"STATIC", L"Contraseña de red:", WS_CHILD | WS_VISIBLE, 278, y, 250, 18, dlg, nullptr, nullptr, nullptr);
    y += 20;
    st.edit_user = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP, 16, y, 250, 24, dlg, nullptr, nullptr, nullptr);
    st.edit_pass = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_PASSWORD | WS_TABSTOP, 278, y, 250, 24, dlg, nullptr, nullptr, nullptr);
    y += 38;

    CreateWindowW(L"BUTTON", L"Cancelar", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 318, y, 96, 28, dlg, reinterpret_cast<HMENU>(IDCANCEL), nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"Inicializar", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | WS_TABSTOP, 424, y, 104, 28, dlg, reinterpret_cast<HMENU>(IDOK), nullptr, nullptr);

    set_font_all(dlg, font);
    center_window(dlg, owner);
    run_modal_loop(dlg, owner, st.running);

    if (st.accepted) return st.res;
    return std::nullopt;
}

namespace {
struct NetAccountState {
    bool running = true;
    bool accepted = false;
    NetworkAccount res;
    HWND edit_user = nullptr;
    HWND edit_pass = nullptr;
};

LRESULT CALLBACK net_account_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<NetAccountState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_COMMAND && st) {
        if (LOWORD(wp) == IDOK) {
            st->res.user = get_win_text(st->edit_user);
            st->res.password = get_win_text(st->edit_pass);
            st->accepted = true;
            st->running = false;
        } else if (LOWORD(wp) == IDCANCEL) {
            st->running = false;
        }
        return 0;
    }
    if (msg == WM_CLOSE && st) {
        st->running = false;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace

std::optional<NetworkAccount> show_network_account_dialog(
    HWND owner, HFONT font, const std::string& repo_name, const std::string& current_user) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = net_account_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"AoniNetAccountDlg";
        RegisterClassW(&wc);
        reg = true;
    }
    NetAccountState st;
    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, L"AoniNetAccountDlg", L"Usuario de red del destino",
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
        0, 0, 560, 250, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowLongPtrW(dlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&st));

    std::wstring msg = L"Cuenta para acceder a \"" + utf8_to_wide(repo_name) +
        L"\". Dejá el usuario vacío para usar el acceso de la sesión de Windows.";
    CreateWindowW(L"STATIC", msg.c_str(), WS_CHILD | WS_VISIBLE, 16, 14, 512, 36, dlg, nullptr, nullptr, nullptr);
    CreateWindowW(L"STATIC", L"Usuario (ej: DOMINIO\\usuario):", WS_CHILD | WS_VISIBLE, 16, 58, 512, 18, dlg, nullptr, nullptr, nullptr);
    st.edit_user = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", utf8_to_wide(current_user).c_str(), WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP, 16, 78, 512, 24, dlg, nullptr, nullptr, nullptr);
    CreateWindowW(L"STATIC", L"Contraseña:", WS_CHILD | WS_VISIBLE, 16, 110, 512, 18, dlg, nullptr, nullptr, nullptr);
    st.edit_pass = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_PASSWORD | WS_TABSTOP, 16, 130, 512, 24, dlg, nullptr, nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"Cancelar", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 318, 168, 96, 28, dlg, reinterpret_cast<HMENU>(IDCANCEL), nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"Guardar", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | WS_TABSTOP, 424, 168, 104, 28, dlg, reinterpret_cast<HMENU>(IDOK), nullptr, nullptr);

    set_font_all(dlg, font);
    center_window(dlg, owner);
    run_modal_loop(dlg, owner, st.running);
    if (st.accepted) return st.res;
    return std::nullopt;
}

// ============================================================================
// Modal 2: Recovery Key Popup
// ============================================================================

namespace {
struct RecKeyState {
    bool running = true;
    std::string key;
};

LRESULT CALLBACK rec_key_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<RecKeyState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_COMMAND && st) {
        if (LOWORD(wp) == 201) {
            copy_text_to_clipboard(hwnd, st->key);
            MessageBoxW(hwnd, L"Recovery Key copiada al portapapeles.", L"AoniBackup", MB_ICONINFORMATION);
        } else if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL) {
            st->running = false;
        }
        return 0;
    }
    if (msg == WM_CLOSE && st) {
        st->running = false;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace

void show_recovery_key_dialog(
    HWND owner, HFONT font, const std::string& repo_name, const std::string& key, bool newly_created) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = rec_key_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"AoniRecKeyDlg";
        RegisterClassW(&wc);
        reg = true;
    }

    RecKeyState st;
    st.key = key;
    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, L"AoniRecKeyDlg", newly_created ? L"Guardá tu Recovery Key" : L"Recovery Key",
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
        0, 0, 560, 220, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowLongPtrW(dlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&st));

    std::wstring msg = L"El destino \"" + utf8_to_wide(repo_name) +
        (newly_created
            ? L"\" quedó cifrado y su clave ya se guardó en este equipo. "
              L"Copiá esta Recovery Key en un lugar seguro para recuperar tus backups desde otro equipo:"
            : L"\" se abre con esta clave. Quien la tenga y acceda al destino puede leer los backups. "
              L"Guardala en un lugar seguro, fuera de este equipo:");
    CreateWindowW(L"STATIC", msg.c_str(), WS_CHILD | WS_VISIBLE, 16, 14, 512, 52, dlg, nullptr, nullptr, nullptr);

    std::wstring wide_key = utf8_to_wide(key);
    CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", wide_key.c_str(),
        WS_CHILD | WS_VISIBLE | ES_READONLY | ES_AUTOHSCROLL,
        16, 74, 512, 26, dlg, nullptr, nullptr, nullptr);

    CreateWindowW(L"BUTTON", L"Copiar clave", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 304, 126, 110, 28, dlg, reinterpret_cast<HMENU>(201), nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"Continuar", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | WS_TABSTOP, 424, 126, 104, 28, dlg, reinterpret_cast<HMENU>(IDOK), nullptr, nullptr);

    set_font_all(dlg, font);
    center_window(dlg, owner);
    run_modal_loop(dlg, owner, st.running);
    SecureZeroMemory(wide_key.data(), wide_key.size() * sizeof(wchar_t));
    SecureZeroMemory(st.key.data(), st.key.size());
}

// ============================================================================
// Modal 3: Visual Pre/Post Hook Editor
// ============================================================================

namespace {
struct HookRow {
    bool is_post = false;
    HookConfig cfg;
};

std::vector<std::string> split_args_string(const std::string& input) {
    std::vector<std::string> out;
    std::string cur;
    bool in_quotes = false;
    for (char c : input) {
        if (c == '"') {
            in_quotes = !in_quotes;
        } else if ((c == ' ' || c == '\t') && !in_quotes) {
            if (!cur.empty()) {
                out.push_back(cur);
                cur.clear();
            }
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

std::string join_args_string(const std::vector<std::string>& args) {
    std::string s;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i > 0) s += ' ';
        bool needs_q = args[i].find(' ') != std::string::npos;
        if (needs_q) s += '"';
        s += args[i];
        if (needs_q) s += '"';
    }
    return s;
}

struct HooksDlgState {
    bool running = true;
    bool accepted = false;
    std::vector<HookRow> rows;

    HWND lv_hooks = nullptr;
    HWND combo_phase = nullptr;
    HWND edit_cmd = nullptr;
    HWND edit_args = nullptr;
    HWND edit_timeout = nullptr;
    HWND chk_cancel_err = nullptr;
    HWND chk_skip_err = nullptr;
};

void refresh_hooks_lv(HooksDlgState* st) {
    ListView_DeleteAllItems(st->lv_hooks);
    for (size_t i = 0; i < st->rows.size(); ++i) {
        const auto& r = st->rows[i];
        std::wstring phase = r.is_post ? L"Post-backup" : L"Pre-backup";
        std::wstring cmd = utf8_to_wide(r.cfg.command);
        std::wstring args = utf8_to_wide(join_args_string(r.cfg.args));
        std::wstring tmo = std::to_wstring(r.cfg.timeout_secs) + L" s";
        std::wstring opts = r.is_post
            ? (r.cfg.skip_on_error ? L"Omitir si falla" : L"Ejecutar siempre")
            : (r.cfg.cancel_on_error ? L"Cancelar si falla · Parcial=2" : L"Continuar si falla · Parcial=2");

        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = static_cast<int>(i);
        item.pszText = phase.data();
        ListView_InsertItem(st->lv_hooks, &item);
        ListView_SetItemText(st->lv_hooks, static_cast<int>(i), 1, cmd.data());
        ListView_SetItemText(st->lv_hooks, static_cast<int>(i), 2, args.data());
        ListView_SetItemText(st->lv_hooks, static_cast<int>(i), 3, tmo.data());
        ListView_SetItemText(st->lv_hooks, static_cast<int>(i), 4, opts.data());
    }
}

LRESULT CALLBACK hooks_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<HooksDlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_COMMAND: {
            if (!st) break;
            int id = LOWORD(wp);
            if (id == 401) { // Pick script/exe
                if (auto p = pick_file_dialog(hwnd, L"Elegir script o ejecutable para el hook")) {
                    // If user picked a .ps1 file, wrap with pwsh/powershell automatically for convenience
                    std::string low = *p;
                    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (low.size() >= 4 && low.substr(low.size() - 4) == ".ps1") {
                        SetWindowTextW(st->edit_cmd, L"powershell.exe");
                        std::string a = "-NoProfile -ExecutionPolicy Bypass -File \"" + *p + "\"";
                        SetWindowTextW(st->edit_args, utf8_to_wide(a).c_str());
                    } else {
                        SetWindowTextW(st->edit_cmd, utf8_to_wide(*p).c_str());
                    }
                }
            } else if (id == 402) { // Add hook
                std::string cmd = get_win_text(st->edit_cmd);
                if (cmd.empty()) {
                    MessageBoxW(hwnd, L"Ingresá un comando o elegí un script.", L"AoniBackup", MB_ICONWARNING);
                    return 0;
                }
                HookRow row;
                row.is_post = (SendMessageW(st->combo_phase, CB_GETCURSEL, 0, 0) == 1);
                row.cfg.command = cmd;
                row.cfg.args = split_args_string(get_win_text(st->edit_args));
                try { row.cfg.timeout_secs = std::max<uint64_t>(5, std::stoull(get_win_text(st->edit_timeout))); } catch (...) { row.cfg.timeout_secs = 300; }
                row.cfg.partial_exit_codes = {2};
                row.cfg.cancel_on_error = (SendMessageW(st->chk_cancel_err, BM_GETCHECK, 0, 0) == BST_CHECKED);
                row.cfg.skip_on_error = (SendMessageW(st->chk_skip_err, BM_GETCHECK, 0, 0) == BST_CHECKED);
                st->rows.push_back(std::move(row));
                refresh_hooks_lv(st);
                SetWindowTextW(st->edit_cmd, L"");
                SetWindowTextW(st->edit_args, L"");
            } else if (id == 403) { // Remove selected
                int sel = ListView_GetNextItem(st->lv_hooks, -1, LVNI_SELECTED);
                if (sel >= 0 && static_cast<size_t>(sel) < st->rows.size()) {
                    st->rows.erase(st->rows.begin() + sel);
                    refresh_hooks_lv(st);
                }
            } else if (id == IDOK) {
                st->accepted = true;
                st->running = false;
            } else if (id == IDCANCEL) {
                st->running = false;
            }
            return 0;
        }
        case WM_CLOSE:
            if (st) st->running = false;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace

bool show_hooks_editor_dialog(
    HWND owner,
    HFONT font,
    std::vector<HookConfig>& pre_hooks,
    std::vector<HookConfig>& post_hooks) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = hooks_dlg_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"AoniHooksDlg";
        RegisterClassW(&wc);
        reg = true;
    }

    HooksDlgState st;
    for (const auto& h : pre_hooks) st.rows.push_back({false, h});
    for (const auto& h : post_hooks) st.rows.push_back({true, h});

    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, L"AoniHooksDlg", L"Hooks Pre / Post Backup",
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
        0, 0, 680, 440, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowLongPtrW(dlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&st));

    int y = 12;
    CreateWindowW(
        L"STATIC",
        L"Variables disponibles en argumentos: {TASK_ID}, {TASK_NAME}, {RUN_ID}, {STATUS} · Exit code 2 = Parcial (no rota).",
        WS_CHILD | WS_VISIBLE, 16, y, 636, 18, dlg, nullptr, nullptr, nullptr);
    y += 24;

    st.lv_hooks = CreateWindowExW(
        WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
        16, y, 636, 160, dlg, nullptr, nullptr, nullptr);
    ListView_SetExtendedListViewStyle(st.lv_hooks, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);
    auto add_col = [&](int idx, const wchar_t* title, int w) {
        LVCOLUMNW c{};
        c.mask = LVCF_TEXT | LVCF_WIDTH;
        c.pszText = const_cast<wchar_t*>(title);
        c.cx = w;
        ListView_InsertColumn(st.lv_hooks, idx, &c);
    };
    add_col(0, L"Momento", 90);
    add_col(1, L"Comando", 145);
    add_col(2, L"Argumentos", 180);
    add_col(3, L"Timeout", 65);
    add_col(4, L"Comportamiento", 145);
    refresh_hooks_lv(&st);
    y += 168;

    CreateWindowW(L"STATIC", L"Momento:", WS_CHILD | WS_VISIBLE, 16, y + 3, 64, 18, dlg, nullptr, nullptr, nullptr);
    st.combo_phase = CreateWindowW(L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_TABSTOP, 84, y, 165, 90, dlg, nullptr, nullptr, nullptr);
    SendMessageW(st.combo_phase, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Pre-backup (antes)"));
    SendMessageW(st.combo_phase, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Post-backup (después)"));
    SendMessageW(st.combo_phase, CB_SETCURSEL, 0, 0);

    CreateWindowW(L"STATIC", L"Timeout (seg):", WS_CHILD | WS_VISIBLE, 268, y + 3, 92, 18, dlg, nullptr, nullptr, nullptr);
    st.edit_timeout = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"300", WS_CHILD | WS_VISIBLE | ES_NUMBER | WS_TABSTOP, 364, y, 76, 24, dlg, nullptr, nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"Quitar seleccionado", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 502, y, 150, 24, dlg, reinterpret_cast<HMENU>(403), nullptr, nullptr);
    y += 32;

    CreateWindowW(L"STATIC", L"Comando:", WS_CHILD | WS_VISIBLE, 16, y + 3, 64, 18, dlg, nullptr, nullptr, nullptr);
    st.edit_cmd = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP, 84, y, 470, 24, dlg, nullptr, nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"Elegir...", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 562, y, 90, 24, dlg, reinterpret_cast<HMENU>(401), nullptr, nullptr);
    y += 30;

    CreateWindowW(L"STATIC", L"Args:", WS_CHILD | WS_VISIBLE, 16, y + 3, 64, 18, dlg, nullptr, nullptr, nullptr);
    st.edit_args = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP, 84, y, 470, 24, dlg, nullptr, nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"+ Agregar", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 562, y, 90, 24, dlg, reinterpret_cast<HMENU>(402), nullptr, nullptr);
    y += 32;

    st.chk_cancel_err = CreateWindowW(L"BUTTON", L"Pre-hook: cancelar backup si falla", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP, 16, y, 250, 22, dlg, nullptr, nullptr, nullptr);
    SendMessageW(st.chk_cancel_err, BM_SETCHECK, BST_CHECKED, 0);
    st.chk_skip_err = CreateWindowW(L"BUTTON", L"Post-hook: omitir si el backup falló", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP, 280, y, 260, 22, dlg, nullptr, nullptr, nullptr);
    SendMessageW(st.chk_skip_err, BM_SETCHECK, BST_CHECKED, 0);
    y += 36;

    CreateWindowW(L"BUTTON", L"Cancelar", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 444, y, 98, 28, dlg, reinterpret_cast<HMENU>(IDCANCEL), nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"Aplicar hooks", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | WS_TABSTOP, 550, y, 102, 28, dlg, reinterpret_cast<HMENU>(IDOK), nullptr, nullptr);

    set_font_all(dlg, font);
    center_window(dlg, owner);
    run_modal_loop(dlg, owner, st.running);

    if (st.accepted) {
        pre_hooks.clear();
        post_hooks.clear();
        for (const auto& r : st.rows) {
            if (r.is_post) post_hooks.push_back(r.cfg);
            else pre_hooks.push_back(r.cfg);
        }
        return true;
    }
    return false;
}

// ============================================================================
// Modal 4: Task Editor (with inline "+ Nuevo destino" & Hooks Editor!)
// ============================================================================

namespace {
struct TaskDlgState {
    bool running = true;
    bool accepted = false;
    bool run_immediately = false;
    TaskConfig result;
    std::optional<TaskConfig> existing;
    std::vector<HookConfig> pre_hooks;
    std::vector<HookConfig> post_hooks;
    std::vector<RepositoryConfig>* repos = nullptr;
    const std::function<std::optional<RepositoryConfig>(HWND)>* on_create_repo = nullptr;
    HFONT font = nullptr;

    HWND edit_name = nullptr;
    HWND chk_paused = nullptr;
    HWND edit_new_src = nullptr;
    HWND list_sources = nullptr;
    HWND list_dests = nullptr;
    HWND combo_sched = nullptr;
    HWND edit_hour = nullptr;
    HWND edit_min = nullptr;
    HWND edit_interval = nullptr;
    HWND chk_catchup = nullptr;
    HWND edit_daily = nullptr;
    HWND edit_monthly = nullptr;
    HWND btn_hooks = nullptr;
    HWND chk_vss = nullptr;
    HWND edit_excludes = nullptr;
};

void refresh_dest_checklist(TaskDlgState* st, const std::vector<std::string>& selected_ids) {
    ListView_DeleteAllItems(st->list_dests);
    for (size_t i = 0; i < st->repos->size(); ++i) {
        const auto& r = (*st->repos)[i];
        std::wstring label = utf8_to_wide(r.name + "  (" + r.path + ")");
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = static_cast<int>(i);
        item.pszText = label.data();
        ListView_InsertItem(st->list_dests, &item);
        bool checked = std::find(selected_ids.begin(), selected_ids.end(), r.id) != selected_ids.end();
        ListView_SetCheckState(st->list_dests, static_cast<int>(i), checked ? TRUE : FALSE);
    }
}

std::vector<std::string> get_checked_dest_ids(TaskDlgState* st) {
    std::vector<std::string> ids;
    for (size_t i = 0; i < st->repos->size(); ++i) {
        if (ListView_GetCheckState(st->list_dests, static_cast<int>(i))) {
            ids.push_back((*st->repos)[i].id);
        }
    }
    return ids;
}

LRESULT CALLBACK task_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<TaskDlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_COMMAND: {
            if (!st) break;
            int id = LOWORD(wp);
            if (id == 301) { // Add manual source
                std::string s = get_win_text(st->edit_new_src);
                if (!s.empty()) {
                    SendMessageW(st->list_sources, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(utf8_to_wide(s).c_str()));
                    SetWindowTextW(st->edit_new_src, L"");
                }
            } else if (id == 302) { // Pick folder source
                if (auto p = pick_folder_dialog(hwnd, L"Elegir carpeta de origen a respaldar")) {
                    SendMessageW(st->list_sources, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(utf8_to_wide(*p).c_str()));
                }
            } else if (id == 303) { // Remove selected source
                int sel = static_cast<int>(SendMessageW(st->list_sources, LB_GETCURSEL, 0, 0));
                if (sel >= 0) SendMessageW(st->list_sources, LB_DELETESTRING, sel, 0);
            } else if (id == 304) { // Inline "+ Nuevo destino"!
                if (st->on_create_repo && *st->on_create_repo) {
                    auto checked = get_checked_dest_ids(st);
                    if (auto new_repo = (*st->on_create_repo)(hwnd)) {
                        checked.push_back(new_repo->id);
                        refresh_dest_checklist(st, checked);
                    }
                }
            } else if (id == 305) { // Pre/Post Hooks Editor
                if (show_hooks_editor_dialog(hwnd, st->font, st->pre_hooks, st->post_hooks)) {
                    size_t total_h = st->pre_hooks.size() + st->post_hooks.size();
                    std::wstring lbl = L"Hooks (" + std::to_wstring(total_h) + L")...";
                    SetWindowTextW(st->btn_hooks, lbl.c_str());
                }
            } else if (id == 306) { // + Preset Windows exclusions
                std::string cur = get_win_text(st->edit_excludes);
                std::vector<std::string> existing_lines;
                {
                    std::istringstream iss(cur);
                    std::string line;
                    while (std::getline(iss, line)) {
                        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                        if (!line.empty()) existing_lines.push_back(line);
                    }
                }
                for (const auto& p : default_windows_exclude_presets()) {
                    if (std::find(existing_lines.begin(), existing_lines.end(), p) == existing_lines.end()) {
                        existing_lines.push_back(p);
                    }
                }
                std::string joined;
                for (size_t i = 0; i < existing_lines.size(); ++i) {
                    if (i > 0) joined += "\r\n";
                    joined += existing_lines[i];
                }
                SetWindowTextW(st->edit_excludes, utf8_to_wide(joined).c_str());
            } else if (id == IDOK || id == 307) {
                std::string name = get_win_text(st->edit_name);
                if (name.empty()) {
                    MessageBoxW(hwnd, L"Ingresá un nombre para la tarea.", L"AoniBackup", MB_ICONWARNING);
                    return 0;
                }
                std::vector<std::string> sources;
                int cnt = static_cast<int>(SendMessageW(st->list_sources, LB_GETCOUNT, 0, 0));
                for (int i = 0; i < cnt; ++i) {
                    int len = static_cast<int>(SendMessageW(st->list_sources, LB_GETTEXTLEN, i, 0));
                    std::wstring buf(static_cast<size_t>(len), L'\0');
                    SendMessageW(st->list_sources, LB_GETTEXT, i, reinterpret_cast<LPARAM>(buf.data()));
                    sources.push_back(wide_to_utf8(buf));
                }
                if (sources.empty()) {
                    MessageBoxW(hwnd, L"Agregá al menos una carpeta de origen.", L"AoniBackup", MB_ICONWARNING);
                    return 0;
                }
                auto dest_ids = get_checked_dest_ids(st);
                if (dest_ids.empty()) {
                    MessageBoxW(hwnd, L"Marcá o creá al menos un destino de almacenamiento.", L"AoniBackup", MB_ICONWARNING);
                    return 0;
                }

                TaskConfig t;
                std::string now = now_utc_iso();
                if (st->existing) {
                    t = *st->existing;
                    t.updated_at = now;
                } else {
                    t.id = generate_uuid_v4();
                    t.created_at = now;
                    t.updated_at = now;
                }
                t.name = name;
                t.enabled = (SendMessageW(st->chk_paused, BM_GETCHECK, 0, 0) == BST_UNCHECKED);
                t.use_vss = (SendMessageW(st->chk_vss, BM_GETCHECK, 0, 0) == BST_CHECKED);
                t.pre_hooks = st->pre_hooks;
                t.post_hooks = st->post_hooks;
                t.sources = std::move(sources);
                t.repository_ids = std::move(dest_ids);

                int sk = static_cast<int>(SendMessageW(st->combo_sched, CB_GETCURSEL, 0, 0));
                t.schedule = ScheduleConfig{};
                t.schedule.run_if_missed = (SendMessageW(st->chk_catchup, BM_GETCHECK, 0, 0) == BST_CHECKED);
                try { t.schedule.hour = std::clamp(std::stoi(get_win_text(st->edit_hour)), 0, 23); } catch (...) {}
                try { t.schedule.minute = std::clamp(std::stoi(get_win_text(st->edit_min)), 0, 59); } catch (...) {}
                try { t.schedule.interval_minutes = std::max(5, std::stoi(get_win_text(st->edit_interval))); } catch (...) {}
                if (sk == 0) t.schedule.kind = ScheduleKind::Daily;
                else if (sk == 1) {
                    t.schedule.kind = ScheduleKind::Weekly;
                    t.schedule.days = st->existing && st->existing->schedule.kind == ScheduleKind::Weekly
                        ? st->existing->schedule.days : std::vector<int>{1,2,3,4,5};
                }
                else if (sk == 2) t.schedule.kind = ScheduleKind::Interval;
                else t.schedule.kind = ScheduleKind::Manual;

                try { t.retention.daily_min_days = std::max(1u, static_cast<uint32_t>(std::stoul(get_win_text(st->edit_daily)))); } catch (...) {}
                try { t.retention.monthly_distinct_keep = static_cast<uint32_t>(std::stoul(get_win_text(st->edit_monthly))); } catch (...) {}

                t.excludes.clear();
                std::istringstream iss(get_win_text(st->edit_excludes));
                std::string line;
                while (std::getline(iss, line)) {
                    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                    if (!line.empty()) t.excludes.push_back(line);
                }

                st->result = std::move(t);
                st->run_immediately = (id == 307);
                st->accepted = true;
                st->running = false;
            } else if (id == IDCANCEL) {
                st->running = false;
            }
            return 0;
        }
        case WM_CLOSE:
            if (st) st->running = false;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace

std::optional<TaskEditorOutcome> show_task_editor_dialog(
    HWND owner,
    HFONT font,
    const std::optional<TaskConfig>& existing,
    std::vector<RepositoryConfig>& repos,
    const std::function<std::optional<RepositoryConfig>(HWND)>& on_create_repo_inline) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = task_dlg_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"AoniTaskDlg";
        RegisterClassW(&wc);
        reg = true;
    }

    TaskDlgState st;
    st.existing = existing;
    if (existing) {
        st.pre_hooks = existing->pre_hooks;
        st.post_hooks = existing->post_hooks;
    }
    st.repos = &repos;
    st.on_create_repo = &on_create_repo_inline;
    st.font = font;

    std::wstring title = existing ? (L"Editar tarea: " + utf8_to_wide(existing->name)) : L"Nueva tarea de backup";
    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, L"AoniTaskDlg", title.c_str(),
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
        0, 0, 620, 624, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowLongPtrW(dlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&st));

    int y = 12;
    CreateWindowW(L"STATIC", L"Nombre:", WS_CHILD | WS_VISIBLE, 16, y + 3, 60, 18, dlg, nullptr, nullptr, nullptr);
    st.edit_name = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", existing ? utf8_to_wide(existing->name).c_str() : L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP, 80, y, 420, 24, dlg, nullptr, nullptr, nullptr);
    st.chk_paused = CreateWindowW(L"BUTTON", L"Pausada", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP, 512, y + 2, 90, 20, dlg, nullptr, nullptr, nullptr);
    SendMessageW(st.chk_paused, BM_SETCHECK, (existing && !existing->enabled) ? BST_CHECKED : BST_UNCHECKED, 0);
    y += 34;

    CreateWindowW(L"STATIC", L"Qué respaldar (carpetas locales o rutas \\\\servidor\\carpeta):", WS_CHILD | WS_VISIBLE, 16, y, 570, 18, dlg, nullptr, nullptr, nullptr);
    y += 20;
    st.edit_new_src = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP, 16, y, 320, 24, dlg, nullptr, nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"Agregar", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 344, y, 74, 24, dlg, reinterpret_cast<HMENU>(301), nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"Elegir...", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 424, y, 80, 24, dlg, reinterpret_cast<HMENU>(302), nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"Quitar", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 510, y, 76, 24, dlg, reinterpret_cast<HMENU>(303), nullptr, nullptr);
    y += 28;
    st.list_sources = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOINTEGRALHEIGHT, 16, y, 570, 74, dlg, nullptr, nullptr, nullptr);
    if (existing) {
        for (const auto& s : existing->sources) {
            SendMessageW(st.list_sources, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(utf8_to_wide(s).c_str()));
        }
    }
    y += 82;

    CreateWindowW(L"STATIC", L"Dónde guardar (uno o varios destinos simultáneos):", WS_CHILD | WS_VISIBLE, 16, y + 3, 420, 18, dlg, nullptr, nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"+ Nuevo destino", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 456, y, 130, 24, dlg, reinterpret_cast<HMENU>(304), nullptr, nullptr);
    y += 28;
    st.list_dests = CreateWindowExW(
        WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_NOCOLUMNHEADER | LVS_SINGLESEL,
        16, y, 570, 88, dlg, nullptr, nullptr, nullptr);
    ListView_SetExtendedListViewStyle(st.list_dests, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT);
    LVCOLUMNW col{};
    col.mask = LVCF_WIDTH;
    col.cx = 540;
    ListView_InsertColumn(st.list_dests, 0, &col);
    std::vector<std::string> init_dests;
    if (existing) init_dests = existing->repository_ids;
    else for (const auto& r : repos) init_dests.push_back(r.id);
    refresh_dest_checklist(&st, init_dests);
    y += 96;

    CreateWindowW(L"STATIC", L"Programación:", WS_CHILD | WS_VISIBLE, 16, y + 3, 95, 18, dlg, nullptr, nullptr, nullptr);
    st.combo_sched = CreateWindowW(L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_TABSTOP, 114, y, 130, 110, dlg, nullptr, nullptr, nullptr);
    SendMessageW(st.combo_sched, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Diario"));
    SendMessageW(st.combo_sched, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Semanal (Lu-Vi)"));
    SendMessageW(st.combo_sched, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Intervalo (min)"));
    SendMessageW(st.combo_sched, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Manual"));
    int sk = 0;
    if (existing) {
        if (existing->schedule.kind == ScheduleKind::Weekly) sk = 1;
        else if (existing->schedule.kind == ScheduleKind::Interval) sk = 2;
        else if (existing->schedule.kind == ScheduleKind::Manual) sk = 3;
    }
    SendMessageW(st.combo_sched, CB_SETCURSEL, sk, 0);

    CreateWindowW(L"STATIC", L"Hora:", WS_CHILD | WS_VISIBLE, 258, y + 3, 38, 18, dlg, nullptr, nullptr, nullptr);
    st.edit_hour = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", std::to_wstring(existing ? existing->schedule.hour : 18).c_str(), WS_CHILD | WS_VISIBLE | ES_NUMBER, 298, y, 42, 24, dlg, nullptr, nullptr, nullptr);
    CreateWindowW(L"STATIC", L":", WS_CHILD | WS_VISIBLE, 344, y + 3, 8, 18, dlg, nullptr, nullptr, nullptr);
    st.edit_min = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", std::to_wstring(existing ? existing->schedule.minute : 0).c_str(), WS_CHILD | WS_VISIBLE | ES_NUMBER, 354, y, 42, 24, dlg, nullptr, nullptr, nullptr);
    CreateWindowW(L"STATIC", L"Cada (min):", WS_CHILD | WS_VISIBLE, 412, y + 3, 74, 18, dlg, nullptr, nullptr, nullptr);
    st.edit_interval = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", std::to_wstring(existing ? existing->schedule.interval_minutes : 60).c_str(), WS_CHILD | WS_VISIBLE | ES_NUMBER, 490, y, 96, 24, dlg, nullptr, nullptr, nullptr);
    y += 28;

    st.chk_catchup = CreateWindowW(
        L"BUTTON",
        L"Ejecutar si se perdió una ejecución programada (catch-up)",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
        16, y, 570, 20, dlg, nullptr, nullptr, nullptr);
    SendMessageW(st.chk_catchup, BM_SETCHECK, (!existing || existing->schedule.run_if_missed) ? BST_CHECKED : BST_UNCHECKED, 0);
    y += 28;

    CreateWindowW(L"STATIC", L"Retención diaria mín (días):", WS_CHILD | WS_VISIBLE, 16, y + 3, 175, 18, dlg, nullptr, nullptr, nullptr);
    st.edit_daily = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", std::to_wstring(existing ? existing->retention.daily_min_days : 35).c_str(), WS_CHILD | WS_VISIBLE | ES_NUMBER, 194, y, 60, 24, dlg, nullptr, nullptr, nullptr);
    CreateWindowW(L"STATIC", L"Mensuales distintas:", WS_CHILD | WS_VISIBLE, 266, y + 3, 134, 18, dlg, nullptr, nullptr, nullptr);
    st.edit_monthly = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", std::to_wstring(existing ? existing->retention.monthly_distinct_keep : 6).c_str(), WS_CHILD | WS_VISIBLE | ES_NUMBER, 404, y, 56, 24, dlg, nullptr, nullptr, nullptr);
    std::wstring hooks_lbl = L"Hooks (" + std::to_wstring(st.pre_hooks.size() + st.post_hooks.size()) + L")...";
    st.btn_hooks = CreateWindowW(L"BUTTON", hooks_lbl.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP, 474, y, 112, 24, dlg, reinterpret_cast<HMENU>(305), nullptr, nullptr);
    y += 30;

    st.chk_vss = CreateWindowW(
        L"BUTTON",
        L"Usar VSS (respaldar archivos abiertos / en uso — automático en modo Servicio)",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
        16, y, 570, 22, dlg, nullptr, nullptr, nullptr);
    SendMessageW(st.chk_vss, BM_SETCHECK, (existing && existing->use_vss) ? BST_CHECKED : BST_UNCHECKED, 0);
    y += 28;

    CreateWindowW(L"STATIC", L"Exclusiones (una por línea · también soporta .aoniignore por carpeta):", WS_CHILD | WS_VISIBLE, 16, y + 3, 424, 18, dlg, nullptr, nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"+ Preset Windows", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 456, y, 130, 22, dlg, reinterpret_cast<HMENU>(306), nullptr, nullptr);
    y += 26;
    std::string exc_join;
    if (existing) {
        for (size_t i = 0; i < existing->excludes.size(); ++i) {
            if (i > 0) exc_join += "\r\n";
            exc_join += existing->excludes[i];
        }
    }
    st.edit_excludes = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", utf8_to_wide(exc_join).c_str(), WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL, 16, y, 570, 62, dlg, nullptr, nullptr, nullptr);
    y += 72;

    CreateWindowW(L"BUTTON", L"Cancelar", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 232, y, 96, 28, dlg, reinterpret_cast<HMENU>(IDCANCEL), nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"Guardar y ejecutar", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 336, y, 138, 28, dlg, reinterpret_cast<HMENU>(307), nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"Guardar tarea", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | WS_TABSTOP, 482, y, 104, 28, dlg, reinterpret_cast<HMENU>(IDOK), nullptr, nullptr);

    set_font_all(dlg, font);
    center_window(dlg, owner);
    run_modal_loop(dlg, owner, st.running);

    if (st.accepted) return TaskEditorOutcome{st.result, st.run_immediately};
    return std::nullopt;
}

// ---- Import Tasks Preview & Assignment Dialog ----

namespace {

std::string lower_ascii_copy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string describe_schedule_short(const ScheduleConfig& s) {
    auto pad2 = [](int v) {
        std::ostringstream os;
        if (v < 10) os << '0';
        os << v;
        return os.str();
    };
    switch (s.kind) {
        case ScheduleKind::Daily:
            return "Diario " + pad2(s.hour) + ":" + pad2(s.minute);
        case ScheduleKind::Weekly:
            return "Semanal " + pad2(s.hour) + ":" + pad2(s.minute);
        case ScheduleKind::Interval:
            return "Cada " + std::to_string(s.interval_minutes) + " min";
        default:
            return "Manual";
    }
}

struct ImportDlgState {
    bool running = true;
    bool accepted = false;
    const ImportResult* imported = nullptr;
    std::vector<RepositoryConfig>* repos = nullptr;
    const std::function<std::optional<RepositoryConfig>(HWND)>* on_create_repo = nullptr;
    HFONT font = nullptr;
    std::vector<TaskConfig> result;

    HWND lv_tasks = nullptr;
    HWND edit_detail = nullptr;
    HWND lv_dests = nullptr;
    int current_task = -1;
    std::vector<std::vector<std::string>> assignments;
};

void refresh_import_dest_checklist(ImportDlgState* st, const std::vector<std::string>& selected_ids) {
    ListView_DeleteAllItems(st->lv_dests);
    for (size_t i = 0; i < st->repos->size(); ++i) {
        const auto& r = (*st->repos)[i];
        std::wstring label = utf8_to_wide(r.name + "  (" + r.path + ")");
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = static_cast<int>(i);
        item.pszText = label.data();
        ListView_InsertItem(st->lv_dests, &item);
        bool checked = std::find(selected_ids.begin(), selected_ids.end(), r.id) != selected_ids.end();
        ListView_SetCheckState(st->lv_dests, static_cast<int>(i), checked ? TRUE : FALSE);
    }
}

std::vector<std::string> get_checked_import_dest_ids(ImportDlgState* st) {
    std::vector<std::string> ids;
    for (size_t i = 0; i < st->repos->size(); ++i) {
        if (ListView_GetCheckState(st->lv_dests, static_cast<int>(i))) {
            ids.push_back((*st->repos)[i].id);
        }
    }
    return ids;
}

void update_import_detail(ImportDlgState* st, int idx) {
    if (idx < 0 || static_cast<size_t>(idx) >= st->imported->tasks.size()) {
        SetWindowTextW(st->edit_detail, L"");
        return;
    }
    const auto& it = st->imported->tasks[static_cast<size_t>(idx)];
    std::ostringstream os;
    os << "Tarea: " << it.task.name << (it.task.enabled ? " [Activa]" : " [Pausada]")
       << (it.task.use_vss ? " [VSS]" : "") << "\r\n";
    os << "Programación: " << describe_schedule_short(it.task.schedule) << "\r\n";
    os << "Orígenes (" << it.task.sources.size() << "):\r\n";
    if (it.task.sources.empty()) {
        os << "  (ninguno)\r\n";
    } else {
        for (const auto& s : it.task.sources) os << "  - " << s << "\r\n";
    }
    os << "Destinos originales (" << it.original_destinations.size() << "):\r\n";
    if (it.original_destinations.empty()) {
        os << "  (ninguno)\r\n";
    } else {
        for (const auto& d : it.original_destinations) os << "  - " << d << "\r\n";
    }
    if (!it.task.excludes.empty()) {
        os << "Exclusiones: ";
        for (size_t i = 0; i < it.task.excludes.size(); ++i) {
            if (i > 0) os << ", ";
            os << it.task.excludes[i];
        }
        os << "\r\n";
    }
    if (!it.task.pre_hooks.empty() || !it.task.post_hooks.empty()) {
        os << "Hooks: " << it.task.pre_hooks.size() << " pre / " << it.task.post_hooks.size() << " post\r\n";
    }
    if (!it.warnings.empty()) {
        os << "Notas:\r\n";
        for (const auto& w : it.warnings) os << "  ! " << w << "\r\n";
    }
    SetWindowTextW(st->edit_detail, utf8_to_wide(os.str()).c_str());
}

LRESULT CALLBACK import_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<ImportDlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_NOTIFY: {
            if (!st) break;
            auto* hdr = reinterpret_cast<NMHDR*>(lp);
            if (hdr->hwndFrom == st->lv_tasks && hdr->code == LVN_ITEMCHANGED) {
                auto* nm = reinterpret_cast<NMLISTVIEW*>(lp);
                if ((nm->uNewState & LVIS_SELECTED) && nm->iItem >= 0) {
                    if (st->current_task >= 0) {
                        st->assignments[st->current_task] = get_checked_import_dest_ids(st);
                    }
                    st->current_task = nm->iItem;
                    refresh_import_dest_checklist(st, st->assignments[st->current_task]);
                    update_import_detail(st, nm->iItem);
                }
            }
            return 0;
        }
        case WM_COMMAND: {
            if (!st) break;
            int id = LOWORD(wp);
            if (id == 401) { // + Nuevo destino
                if (st->on_create_repo && *st->on_create_repo) {
                    auto checked = get_checked_import_dest_ids(st);
                    if (auto new_repo = (*st->on_create_repo)(hwnd)) {
                        checked.push_back(new_repo->id);
                        refresh_import_dest_checklist(st, checked);
                    }
                }
            } else if (id == IDOK) {
                std::vector<TaskConfig> selected;
                if (st->current_task >= 0) {
                    st->assignments[st->current_task] = get_checked_import_dest_ids(st);
                }
                for (size_t i = 0; i < st->imported->tasks.size(); ++i) {
                    if (ListView_GetCheckState(st->lv_tasks, static_cast<int>(i))) {
                        auto task = st->imported->tasks[i].task;
                        task.repository_ids = st->assignments[i];
                        if (task.repository_ids.empty()) {
                            ListView_SetItemState(st->lv_tasks, static_cast<int>(i), LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
                            MessageBoxW(hwnd, L"Asigná los destinos de la tarea seleccionada.", L"AoniBackup", MB_ICONWARNING);
                            return 0;
                        }
                        selected.push_back(std::move(task));
                    }
                }
                if (selected.empty()) {
                    MessageBoxW(hwnd, L"Marcá al menos una tarea para importar.", L"AoniBackup", MB_ICONWARNING);
                    return 0;
                }
                st->result = std::move(selected);
                st->accepted = true;
                st->running = false;
                return 0;
            } else if (id == IDCANCEL) {
                st->running = false;
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            if (st) st->running = false;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

std::optional<std::vector<TaskConfig>> show_import_tasks_dialog(
    HWND owner,
    HFONT font,
    const ImportResult& imported,
    std::vector<RepositoryConfig>& repos,
    const std::function<std::optional<RepositoryConfig>(HWND)>& on_create_repo_inline) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = import_dlg_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"AoniImportDlg";
        RegisterClassW(&wc);
        reg = true;
    }

    ImportDlgState st;
    st.imported = &imported;
    st.repos = &repos;
    st.on_create_repo = &on_create_repo_inline;
    st.font = font;

    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, L"AoniImportDlg", L"Importar tareas de backup",
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
        0, 0, 720, 580, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowLongPtrW(dlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&st));

    int y = 12;
    std::ostringstream hdr_ss;
    hdr_ss << "Origen detectado: " << imported.provider_name
           << " · " << imported.tasks.size() << " tarea(s)";
    if (!imported.warnings.empty()) {
        hdr_ss << " · " << imported.warnings.size() << " aviso(s)";
    }
    CreateWindowW(L"STATIC", utf8_to_wide(hdr_ss.str()).c_str(), WS_CHILD | WS_VISIBLE, 16, y, 672, 20, dlg, nullptr, nullptr, nullptr);
    y += 24;

    st.lv_tasks = CreateWindowExW(
        WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
        16, y, 672, 190, dlg, nullptr, nullptr, nullptr);
    ListView_SetExtendedListViewStyle(st.lv_tasks, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);

    auto add_col = [&](HWND lv, int idx, const wchar_t* title, int w) {
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT | LVCF_WIDTH;
        col.pszText = const_cast<wchar_t*>(title);
        col.cx = w;
        ListView_InsertColumn(lv, idx, &col);
    };
    add_col(st.lv_tasks, 0, L"Tarea", 175);
    add_col(st.lv_tasks, 1, L"Orígenes", 66);
    add_col(st.lv_tasks, 2, L"Destinos originales", 220);
    add_col(st.lv_tasks, 3, L"Programación", 112);
    add_col(st.lv_tasks, 4, L"Notas", 76);

    for (size_t i = 0; i < imported.tasks.size(); ++i) {
        const auto& it = imported.tasks[i];
        std::wstring c_name = utf8_to_wide(it.task.name);
        std::wstring c_src = std::to_wstring(it.task.sources.size());
        std::string orig_d;
        for (size_t d = 0; d < it.original_destinations.size(); ++d) {
            if (d > 0) orig_d += "; ";
            orig_d += it.original_destinations[d];
        }
        std::wstring c_dst = utf8_to_wide(orig_d);
        std::wstring c_sch = utf8_to_wide(describe_schedule_short(it.task.schedule));
        std::wstring c_warn = it.warnings.empty() ? L"OK" : (std::to_wstring(it.warnings.size()) + L" aviso(s)");

        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = static_cast<int>(i);
        item.pszText = c_name.data();
        ListView_InsertItem(st.lv_tasks, &item);
        ListView_SetItemText(st.lv_tasks, static_cast<int>(i), 1, c_src.data());
        ListView_SetItemText(st.lv_tasks, static_cast<int>(i), 2, c_dst.data());
        ListView_SetItemText(st.lv_tasks, static_cast<int>(i), 3, c_sch.data());
        ListView_SetItemText(st.lv_tasks, static_cast<int>(i), 4, c_warn.data());
        ListView_SetCheckState(st.lv_tasks, static_cast<int>(i), TRUE);
    }
    y += 198;

    CreateWindowW(L"STATIC", L"Detalle de la tarea seleccionada:", WS_CHILD | WS_VISIBLE, 16, y, 672, 18, dlg, nullptr, nullptr, nullptr);
    y += 20;
    st.edit_detail = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL,
        16, y, 672, 118, dlg, nullptr, nullptr, nullptr);
    y += 126;

    CreateWindowW(L"STATIC", L"Destinos cifrados de la tarea seleccionada:", WS_CHILD | WS_VISIBLE, 16, y + 3, 520, 18, dlg, nullptr, nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"+ Nuevo destino", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 558, y, 130, 24, dlg, reinterpret_cast<HMENU>(401), nullptr, nullptr);
    y += 28;

    st.lv_dests = CreateWindowExW(
        WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_NOCOLUMNHEADER | LVS_SINGLESEL,
        16, y, 672, 86, dlg, nullptr, nullptr, nullptr);
    ListView_SetExtendedListViewStyle(st.lv_dests, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT);
    LVCOLUMNW dcol{};
    dcol.mask = LVCF_WIDTH;
    dcol.cx = 640;
    ListView_InsertColumn(st.lv_dests, 0, &dcol);

    st.assignments.resize(imported.tasks.size());
    for (size_t i = 0; i < imported.tasks.size(); ++i) {
        for (const auto& path : imported.tasks[i].original_destinations) {
            const auto original = std::filesystem::path(utf8_to_wide(path)).lexically_normal();
            for (const auto& repo : repos) {
                const auto candidate = std::filesystem::path(utf8_to_wide(repo.path)).lexically_normal();
                if (_wcsicmp(original.c_str(), candidate.c_str()) == 0 ||
                    (_wcsicmp(candidate.filename().c_str(), L"AoniBackup") == 0 &&
                     _wcsicmp(original.c_str(), candidate.parent_path().c_str()) == 0)) {
                    st.assignments[i].push_back(repo.id);
                }
            }
        }
    }
    y += 96;

    CreateWindowW(L"BUTTON", L"Cancelar", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 424, y, 100, 28, dlg, reinterpret_cast<HMENU>(IDCANCEL), nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"Importar seleccionadas", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | WS_TABSTOP, 532, y, 156, 28, dlg, reinterpret_cast<HMENU>(IDOK), nullptr, nullptr);

    set_font_all(dlg, font);
    if (!imported.tasks.empty()) {
        ListView_SetItemState(st.lv_tasks, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        update_import_detail(&st, 0);
    }
    center_window(dlg, owner);
    run_modal_loop(dlg, owner, st.running);

    if (st.accepted) return st.result;
    return std::nullopt;
}

// ---- Notifications Configuration Dialog ----

namespace {

struct NotifyDlgState {
    bool running = true;
    bool accepted = false;
    NotificationConfig result;

    HWND chk_toast = nullptr;
    HWND cb_level = nullptr;
    HWND chk_webhook = nullptr;
    HWND edit_url = nullptr;
    HWND edit_auth = nullptr;
    HWND btn_test = nullptr;
};

LRESULT CALLBACK notify_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<NotifyDlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_COMMAND: {
            if (!st) break;
            int id = LOWORD(wp);
            if (id == 501) { // Probar webhook
                std::string url = get_win_text(st->edit_url);
                std::string auth = get_win_text(st->edit_auth);
                if (url.empty()) {
                    MessageBoxW(hwnd, L"Ingresá una URL http:// o https:// para probar el webhook.", L"Notificaciones", MB_ICONWARNING);
                    return 0;
                }
                EnableWindow(st->btn_test, FALSE);
                nlohmann::json test_payload = {
                    {"event", "test"},
                    {"app", "AoniBackup"},
                    {"status", "test"},
                    {"text", "Prueba de notificación desde AoniBackup"},
                };
                auto res = send_webhook_json(url, test_payload, auth, 8000);
                EnableWindow(st->btn_test, TRUE);
                if (res.ok) {
                    std::wstring ok_msg = L"Webhook enviado correctamente (HTTP " + std::to_wstring(res.http_status) + L").";
                    MessageBoxW(hwnd, ok_msg.c_str(), L"Notificaciones", MB_ICONINFORMATION);
                } else {
                    std::wstring err_msg = L"Error al enviar webhook:\n" + utf8_to_wide(res.error);
                    MessageBoxW(hwnd, err_msg.c_str(), L"Notificaciones", MB_ICONERROR);
                }
                return 0;
            } else if (id == IDOK) {
                bool want_wh = (SendMessageW(st->chk_webhook, BM_GETCHECK, 0, 0) == BST_CHECKED);
                std::string url = get_win_text(st->edit_url);
                if (want_wh && url.empty()) {
                    MessageBoxW(hwnd, L"Ingresá la URL del webhook o desactivá la opción.", L"Notificaciones", MB_ICONWARNING);
                    return 0;
                }
                st->result.desktop_toast = (SendMessageW(st->chk_toast, BM_GETCHECK, 0, 0) == BST_CHECKED);
                int sel = static_cast<int>(SendMessageW(st->cb_level, CB_GETCURSEL, 0, 0));
                switch (sel) {
                    case 0: st->result.level = NotifyLevel::ErrorsAndPartial; break;
                    case 1: st->result.level = NotifyLevel::ErrorsOnly; break;
                    case 2: st->result.level = NotifyLevel::Always; break;
                    default: st->result.level = NotifyLevel::Never; break;
                }
                st->result.webhook_enabled = want_wh;
                st->result.webhook_url = std::move(url);
                st->result.webhook_auth_header = get_win_text(st->edit_auth);
                st->accepted = true;
                st->running = false;
                return 0;
            } else if (id == IDCANCEL) {
                st->running = false;
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            if (st) st->running = false;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

std::optional<NotificationConfig> show_notifications_dialog(
    HWND owner,
    HFONT font,
    const NotificationConfig& current) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = notify_dlg_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"AoniNotifyDlg";
        RegisterClassW(&wc);
        reg = true;
    }

    NotifyDlgState st;
    st.result = current;

    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, L"AoniNotifyDlg", L"Configuración de notificaciones",
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
        0, 0, 540, 344, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowLongPtrW(dlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&st));

    int y = 16;
    st.chk_toast = CreateWindowW(
        L"BUTTON", L"Mostrar notificaciones de escritorio (Windows)",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
        18, y, 480, 22, dlg, nullptr, nullptr, nullptr);
    SendMessageW(st.chk_toast, BM_SETCHECK, current.desktop_toast ? BST_CHECKED : BST_UNCHECKED, 0);
    y += 34;

    CreateWindowW(L"STATIC", L"Cuándo notificar:", WS_CHILD | WS_VISIBLE, 18, y + 3, 120, 18, dlg, nullptr, nullptr, nullptr);
    st.cb_level = CreateWindowW(L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_TABSTOP, 144, y, 360, 140, dlg, nullptr, nullptr, nullptr);
    SendMessageW(st.cb_level, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Errores y respaldos parciales (recomendado)"));
    SendMessageW(st.cb_level, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Solo ante errores"));
    SendMessageW(st.cb_level, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Siempre (incluye exitosos)"));
    SendMessageW(st.cb_level, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Desactivadas"));
    int cur_sel = 0;
    if (current.level == NotifyLevel::ErrorsOnly) cur_sel = 1;
    else if (current.level == NotifyLevel::Always) cur_sel = 2;
    else if (current.level == NotifyLevel::Never) cur_sel = 3;
    SendMessageW(st.cb_level, CB_SETCURSEL, cur_sel, 0);
    y += 38;

    st.chk_webhook = CreateWindowW(
        L"BUTTON", L"Enviar alerta por Webhook HTTP/JSON",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
        18, y, 480, 22, dlg, nullptr, nullptr, nullptr);
    SendMessageW(st.chk_webhook, BM_SETCHECK, current.webhook_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    y += 30;

    CreateWindowW(L"STATIC", L"URL del Webhook (http:// o https://):", WS_CHILD | WS_VISIBLE, 18, y, 480, 18, dlg, nullptr, nullptr, nullptr);
    y += 20;
    st.edit_url = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", utf8_to_wide(current.webhook_url).c_str(),
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP,
        18, y, 486, 24, dlg, nullptr, nullptr, nullptr);
    y += 34;

    CreateWindowW(L"STATIC", L"Cabecera Authorization (opcional, ej: Bearer ...):", WS_CHILD | WS_VISIBLE, 18, y, 480, 18, dlg, nullptr, nullptr, nullptr);
    y += 20;
    st.edit_auth = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", utf8_to_wide(current.webhook_auth_header).c_str(),
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP,
        18, y, 486, 24, dlg, nullptr, nullptr, nullptr);
    y += 40;

    st.btn_test = CreateWindowW(L"BUTTON", L"Probar webhook", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 18, y, 130, 28, dlg, reinterpret_cast<HMENU>(501), nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"Cancelar", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 294, y, 100, 28, dlg, reinterpret_cast<HMENU>(IDCANCEL), nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"Guardar", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | WS_TABSTOP, 404, y, 100, 28, dlg, reinterpret_cast<HMENU>(IDOK), nullptr, nullptr);

    set_font_all(dlg, font);
    center_window(dlg, owner);
    run_modal_loop(dlg, owner, st.running);

    if (st.accepted) return st.result;
    return std::nullopt;
}

// ---- Snapshot Diff Dialog ----

namespace {

std::wstring fmt_diff_bytes(uint64_t b) {
    if (b == 0) return L"—";
    static constexpr const wchar_t* U[] = {L"B", L"KiB", L"MiB", L"GiB"};
    double v = static_cast<double>(b);
    int i = 0;
    while (v >= 1024.0 && i < 3) { v /= 1024.0; ++i; }
    std::wostringstream os;
    os.precision(i == 0 ? 0 : 1);
    os << std::fixed << v << L" " << U[i];
    return os.str();
}

struct DiffDlgState {
    bool running = true;
    const SnapshotDiffReport* report = nullptr;
};

LRESULT CALLBACK diff_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<DiffDlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_NOTIFY: {
            if (!st || !st->report) break;
            auto* hdr = reinterpret_cast<NMHDR*>(lp);
            if (hdr->code == NM_CUSTOMDRAW) {
                auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(lp);
                if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
                if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) return CDRF_NOTIFYSUBITEMDRAW;
                if (cd->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM)) {
                    size_t row = static_cast<size_t>(cd->nmcd.dwItemSpec);
                    if (cd->iSubItem == 0 && row < st->report->entries.size()) {
                        auto k = st->report->entries[row].kind;
                        if (k == DiffKind::Added) cd->clrText = RGB(22, 130, 58);
                        else if (k == DiffKind::Modified) cd->clrText = RGB(194, 110, 0);
                        else cd->clrText = RGB(198, 40, 40);
                        return CDRF_NEWFONT;
                    }
                    return CDRF_DODEFAULT;
                }
            }
            return 0;
        }
        case WM_COMMAND:
            if (st && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)) {
                st->running = false;
                return 0;
            }
            break;
        case WM_CLOSE:
            if (st) st->running = false;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

void show_snapshot_diff_dialog(
    HWND owner,
    HFONT font,
    HFONT /*font_mono*/,
    const SnapshotDiffReport& report) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = diff_dlg_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"AoniDiffDlg";
        RegisterClassW(&wc);
        reg = true;
    }

    DiffDlgState st;
    st.report = &report;

    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, L"AoniDiffDlg", L"Comparación entre snapshots",
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
        0, 0, 740, 520, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowLongPtrW(dlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&st));

    std::wstring summary =
        L"Comparando " + utf8_to_wide(report.base_snapshot_id.substr(0, 8)) + L" → " +
        utf8_to_wide(report.target_snapshot_id.substr(0, 8)) + L"   ·   +" +
        std::to_wstring(report.added) + L" agregados   ·   ~" +
        std::to_wstring(report.modified) + L" modificados   ·   -" +
        std::to_wstring(report.removed) + L" eliminados   (" +
        std::to_wstring(report.duration_ms) + L" ms)";
    CreateWindowW(L"STATIC", summary.c_str(), WS_CHILD | WS_VISIBLE, 16, 14, 692, 20, dlg, nullptr, nullptr, nullptr);

    HWND lv = CreateWindowExW(
        WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
        16, 42, 692, 392, dlg, nullptr, nullptr, nullptr);
    ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_GRIDLINES);

    auto add_col = [&](int idx, const wchar_t* title, int w) {
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT | LVCF_WIDTH;
        col.pszText = const_cast<wchar_t*>(title);
        col.cx = w;
        ListView_InsertColumn(lv, idx, &col);
    };
    add_col(0, L"Cambio", 104);
    add_col(1, L"Ruta", 396);
    add_col(2, L"Anterior", 88);
    add_col(3, L"Nuevo", 88);

    for (size_t i = 0; i < report.entries.size(); ++i) {
        const auto& e = report.entries[i];
        std::wstring k = (e.kind == DiffKind::Added) ? L"+ Agregado"
                       : (e.kind == DiffKind::Modified) ? L"~ Modificado"
                       : L"- Eliminado";
        std::wstring p = utf8_to_wide(e.path);
        std::wstring os = fmt_diff_bytes(e.old_size);
        std::wstring ns = fmt_diff_bytes(e.new_size);
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = static_cast<int>(i);
        item.pszText = k.data();
        ListView_InsertItem(lv, &item);
        ListView_SetItemText(lv, static_cast<int>(i), 1, p.data());
        ListView_SetItemText(lv, static_cast<int>(i), 2, os.data());
        ListView_SetItemText(lv, static_cast<int>(i), 3, ns.data());
    }

    CreateWindowW(L"BUTTON", L"Cerrar", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | WS_TABSTOP, 608, 444, 100, 28, dlg, reinterpret_cast<HMENU>(IDOK), nullptr, nullptr);

    set_font_all(dlg, font);
    center_window(dlg, owner);
    run_modal_loop(dlg, owner, st.running);
}

namespace {

struct RestoreDlgState {
    HWND edit_dest = nullptr;
    HWND rb_never = nullptr;
    HWND rb_changed = nullptr;
    HWND rb_always = nullptr;
    RestoreDialogResult result;
    bool accepted = false;
    bool running = true;
};

LRESULT CALLBACK restore_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<RestoreDlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_COMMAND: {
            if (!st) break;
            int id = LOWORD(wp);
            if (id == 501) {
                if (auto dir = pick_folder_dialog(hwnd, L"Elegir carpeta destino para restaurar")) {
                    SetWindowTextW(st->edit_dest, utf8_to_wide(*dir).c_str());
                }
                return 0;
            }
            if (id == IDOK) {
                std::string dest = get_win_text(st->edit_dest);
                size_t a = 0;
                while (a < dest.size() && static_cast<unsigned char>(dest[a]) <= ' ') ++a;
                size_t b = dest.size();
                while (b > a && static_cast<unsigned char>(dest[b - 1]) <= ' ') --b;
                dest = dest.substr(a, b - a);
                if (dest.empty()) {
                    MessageBoxW(hwnd, L"Elegí una carpeta destino para restaurar.", L"AoniBackup", MB_ICONWARNING);
                    SetFocus(st->edit_dest);
                    return 0;
                }
                st->result.destination = std::move(dest);
                if (SendMessageW(st->rb_always, BM_GETCHECK, 0, 0) == BST_CHECKED) {
                    st->result.overwrite = RestoreOverwrite::Always;
                } else if (SendMessageW(st->rb_changed, BM_GETCHECK, 0, 0) == BST_CHECKED) {
                    st->result.overwrite = RestoreOverwrite::IfChanged;
                } else {
                    st->result.overwrite = RestoreOverwrite::Never;
                }
                st->accepted = true;
                st->running = false;
                return 0;
            }
            if (id == IDCANCEL) {
                st->running = false;
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            if (st) st->running = false;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

std::optional<RestoreDialogResult> show_restore_options_dialog(
    HWND owner,
    HFONT font,
    const std::string& snapshot_id,
    const std::string& subpath) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = restore_dlg_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"AoniRestoreDlg";
        RegisterClassW(&wc);
        reg = true;
    }

    RestoreDlgState st;
    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, L"AoniRestoreDlg", L"Restaurar archivos",
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
        0, 0, 560, 285, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowLongPtrW(dlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&st));

    std::wstring what = subpath.empty()
        ? (L"Qué se restaura: Snapshot completo (" + utf8_to_wide(snapshot_id.substr(0, 8)) + L")")
        : (L"Qué se restaura: " + utf8_to_wide(subpath));
    CreateWindowW(L"STATIC", what.c_str(), WS_CHILD | WS_VISIBLE | SS_PATHELLIPSIS, 16, 16, 512, 20, dlg, nullptr, nullptr, nullptr);

    CreateWindowW(L"STATIC", L"Carpeta destino:", WS_CHILD | WS_VISIBLE, 16, 46, 200, 18, dlg, nullptr, nullptr, nullptr);
    st.edit_dest = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | WS_TABSTOP, 16, 68, 404, 24, dlg, nullptr, nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"Examinar...", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 428, 67, 100, 26, dlg, reinterpret_cast<HMENU>(501), nullptr, nullptr);

    CreateWindowW(L"STATIC", L"Si ya existen archivos en la carpeta destino:", WS_CHILD | WS_VISIBLE, 16, 108, 420, 18, dlg, nullptr, nullptr, nullptr);
    st.rb_never = CreateWindowW(
        L"BUTTON", L"No sobrescribir archivos existentes (más seguro)",
        WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP,
        24, 132, 490, 22, dlg, reinterpret_cast<HMENU>(511), nullptr, nullptr);
    st.rb_changed = CreateWindowW(
        L"BUTTON", L"Actualizar solo si cambió tamaño o fecha",
        WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | WS_TABSTOP,
        24, 158, 490, 22, dlg, reinterpret_cast<HMENU>(512), nullptr, nullptr);
    st.rb_always = CreateWindowW(
        L"BUTTON", L"Sobrescribir todo siempre",
        WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | WS_TABSTOP,
        24, 184, 490, 22, dlg, reinterpret_cast<HMENU>(513), nullptr, nullptr);
    SendMessageW(st.rb_never, BM_SETCHECK, BST_CHECKED, 0);

    CreateWindowW(L"BUTTON", L"Cancelar", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 320, 218, 98, 28, dlg, reinterpret_cast<HMENU>(IDCANCEL), nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"Restaurar", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | WS_TABSTOP, 428, 218, 100, 28, dlg, reinterpret_cast<HMENU>(IDOK), nullptr, nullptr);

    set_font_all(dlg, font);
    center_window(dlg, owner);
    SetFocus(st.edit_dest);
    run_modal_loop(dlg, owner, st.running);

    if (!st.accepted) return std::nullopt;
    return st.result;
}

namespace {

struct OptionsDlgState {
    HWND rb_light = nullptr;
    HWND rb_dark = nullptr;
    HWND chk_autostart = nullptr;
    HWND chk_reset_panes = nullptr;
    OptionsDialogResult result;
    bool dark = false;
    bool accepted = false;
    bool running = true;
};

LRESULT CALLBACK options_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<OptionsDlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == IDOK && st) {
                st->result.dark_mode = (SendMessageW(st->rb_dark, BM_GETCHECK, 0, 0) == BST_CHECKED);
                st->result.autostart = (SendMessageW(st->chk_autostart, BM_GETCHECK, 0, 0) == BST_CHECKED);
                st->result.reset_explorer_panes = (SendMessageW(st->chk_reset_panes, BM_GETCHECK, 0, 0) == BST_CHECKED);
                st->accepted = true;
                st->running = false;
                return 0;
            }
            if (id == 605 && st) {
                show_about_dialog(hwnd, st->dark);
                SetFocus(GetDlgItem(hwnd, 605));
                return 0;
            }
            if (id == IDCANCEL && st) {
                st->running = false;
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            if (st) st->running = false;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

std::optional<OptionsDialogResult> show_options_dialog(
    HWND owner,
    HFONT font,
    bool current_dark_mode,
    bool current_autostart,
    bool service_mode) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = options_dlg_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"AoniOptionsDlg";
        RegisterClassW(&wc);
        reg = true;
    }

    OptionsDlgState st;
    st.dark = current_dark_mode;
    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, L"AoniOptionsDlg", L"Opciones — AoniBackup",
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
        0, 0, 490, 326, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowLongPtrW(dlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&st));

    CreateWindowW(L"STATIC", L"Apariencia", WS_CHILD | WS_VISIBLE, 18, 16, 440, 18, dlg, nullptr, nullptr, nullptr);
    st.rb_light = CreateWindowW(
        L"BUTTON", L"Tema claro",
        WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP,
        28, 38, 320, 22, dlg, reinterpret_cast<HMENU>(601), nullptr, nullptr);
    st.rb_dark = CreateWindowW(
        L"BUTTON", L"Tema oscuro (atajo rápido: Ctrl+D)",
        WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | WS_TABSTOP,
        28, 62, 380, 22, dlg, reinterpret_cast<HMENU>(602), nullptr, nullptr);
    SendMessageW(current_dark_mode ? st.rb_dark : st.rb_light, BM_SETCHECK, BST_CHECKED, 0);

    CreateWindowW(L"STATIC", L"Inicio con Windows", WS_CHILD | WS_VISIBLE, 18, 98, 440, 18, dlg, nullptr, nullptr, nullptr);
    st.chk_autostart = CreateWindowW(
        L"BUTTON", L"Iniciar automáticamente con Windows",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
        28, 120, 410, 22, dlg, reinterpret_cast<HMENU>(603), nullptr, nullptr);
    SendMessageW(st.chk_autostart, BM_SETCHECK, current_autostart ? BST_CHECKED : BST_UNCHECKED, 0);

    const wchar_t* autostart_desc = service_mode
        ? L"En modo Servicio, los respaldos ya corren siempre con Windows. Esta opción inicia el monitor en la bandeja al abrir sesión para ver el estado y recibir notificaciones."
        : L"En modo Aplicación, inicia AoniBackup minimizado en la bandeja al abrir sesión para ejecutar los respaldos programados.";
    CreateWindowW(L"STATIC", autostart_desc, WS_CHILD | WS_VISIBLE, 46, 146, 410, 44, dlg, nullptr, nullptr, nullptr);

    CreateWindowW(L"STATIC", L"Interfaz", WS_CHILD | WS_VISIBLE, 18, 200, 440, 18, dlg, nullptr, nullptr, nullptr);
    st.chk_reset_panes = CreateWindowW(
        L"BUTTON", L"Restablecer anchos de paneles del Explorador",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_TABSTOP,
        28, 222, 410, 22, dlg, reinterpret_cast<HMENU>(604), nullptr, nullptr);

    CreateWindowW(L"BUTTON", L"Acerca de...", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 18, 256, 110, 28, dlg, reinterpret_cast<HMENU>(605), nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"Cancelar", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 258, 256, 98, 28, dlg, reinterpret_cast<HMENU>(IDCANCEL), nullptr, nullptr);
    CreateWindowW(L"BUTTON", L"Guardar", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | WS_TABSTOP, 366, 256, 98, 28, dlg, reinterpret_cast<HMENU>(IDOK), nullptr, nullptr);

    set_font_all(dlg, font);
    center_window(dlg, owner);
    run_modal_loop(dlg, owner, st.running);

    if (!st.accepted) return std::nullopt;
    return st.result;
}

// ============================================================================
// Modal: Acerca de
// ============================================================================

namespace {

constexpr wchar_t ABOUT_URL[] = L"https://ideaworks.com.ar/software/aonibackup/";
constexpr int ID_ABOUT_LINK = 701;
constexpr int ID_ABOUT_NOTICES = 702;

struct AboutState {
    UiPalette pal{};
    HBRUSH br_bg = nullptr;
    HBRUSH br_surface = nullptr;
    HWND muted = nullptr;
    bool running = true;
};

/// Text of an embedded RCDATA resource, with the CRLF line breaks an EDIT control needs.
std::wstring resource_text(int id) {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    HRSRC res = FindResourceW(inst, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!res) return {};
    HGLOBAL mem = LoadResource(inst, res);
    const char* data = mem ? static_cast<const char*>(LockResource(mem)) : nullptr;
    if (!data) return {};
    std::string out;
    for (DWORD i = 0, n = SizeofResource(inst, res); i < n; ++i) {
        if (data[i] == '\r') continue;
        if (data[i] == '\n') out += '\r';
        out += data[i];
    }
    return utf8_to_wide(out);
}

/// A multiline EDIT keeps Tab, Enter and Esc for itself; the read-only notices must let them reach the dialog.
LRESULT CALLBACK about_notices_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    const LRESULT r = DefSubclassProc(hwnd, msg, wp, lp);
    return msg == WM_GETDLGCODE ? r & ~(DLGC_WANTALLKEYS | DLGC_WANTTAB | DLGC_HASSETSEL) : r;
}

LRESULT CALLBACK about_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<AboutState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!st) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
        case WM_COMMAND:
            if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL) {
                st->running = false;
                return 0;
            }
            break;
        case WM_NOTIFY: {
            const auto* hdr = reinterpret_cast<const NMHDR*>(lp);
            if (hdr->idFrom == ID_ABOUT_LINK && (hdr->code == NM_CLICK || hdr->code == NM_RETURN)) {
                ShellExecuteW(hwnd, L"open", ABOUT_URL, nullptr, nullptr, SW_SHOWNORMAL);
                return 0;
            }
            break;
        }
        case WM_ERASEBKGND: {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            FillRect(reinterpret_cast<HDC>(wp), &rc, st->br_bg);
            return 1;
        }
        case WM_CTLCOLORSTATIC: {
            // Read-only edits also arrive here
            HDC dc = reinterpret_cast<HDC>(wp);
            HWND ctrl = reinterpret_cast<HWND>(lp);
            const bool notices = GetDlgCtrlID(ctrl) == ID_ABOUT_NOTICES;
            SetTextColor(dc, ctrl == st->muted ? st->pal.muted : st->pal.ink);
            SetBkColor(dc, notices ? st->pal.surface : st->pal.bg);
            return reinterpret_cast<LRESULT>(notices ? st->br_surface : st->br_bg);
        }
        case WM_CLOSE:
            st->running = false;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

void show_about_dialog(HWND owner, bool dark) {
    static bool reg = false;
    if (!reg) {
        INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LINK_CLASS};
        InitCommonControlsEx(&icc);
        WNDCLASSW wc{};
        wc.lpfnWndProc = about_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"AoniAboutDlg";
        RegisterClassW(&wc);
        reg = true;
    }

    const UINT dpi = owner ? GetDpiForWindow(owner) : GetDpiForSystem();
    auto px = [dpi](int v) { return MulDiv(v, static_cast<int>(dpi), 96); };

    AboutState st;
    st.pal = make_palette(dark);
    st.br_bg = CreateSolidBrush(st.pal.bg);
    st.br_surface = CreateSolidBrush(st.pal.surface);

    const wchar_t* face = pick_font_face(L"Segoe UI Variable Text", L"Segoe UI");
    HFONT font = CreateFontW(-px(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face);
    HFONT title = CreateFontW(-px(20), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face);

    constexpr DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    RECT frame{0, 0, px(540), px(432)};
    AdjustWindowRectExForDpi(&frame, style, FALSE, WS_EX_DLGMODALFRAME, dpi);
    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, L"AoniAboutDlg", L"Acerca de AoniBackup", style,
        0, 0, frame.right - frame.left, frame.bottom - frame.top,
        owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowLongPtrW(dlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&st));

    auto make = [&](const wchar_t* cls, const wchar_t* text, DWORD child_style, int x, int y, int w, int h, int id) {
        HWND c = CreateWindowExW(
            0, cls, text, WS_CHILD | WS_VISIBLE | child_style, px(x), px(y), px(w), px(h),
            dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        return c;
    };

    HWND icon = make(L"STATIC", L"", SS_ICON | SS_REALSIZEIMAGE, 20, 20, 48, 48, -1);
    HICON app_icon = static_cast<HICON>(LoadImageW(
        GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_AONI_APP), IMAGE_ICON, px(48), px(48), LR_DEFAULTCOLOR));
    SendMessageW(icon, STM_SETICON, reinterpret_cast<WPARAM>(app_icon), 0);

    HWND name = make(L"STATIC", L"AoniBackup", 0, 84, 18, 430, 28, -1);
    SendMessageW(name, WM_SETFONT, reinterpret_cast<WPARAM>(title), TRUE);
    st.muted = make(L"STATIC", L"Versión " AONI_VERSION, 0, 84, 48, 430, 20, -1);

    make(L"STATIC", L"Jorge Andrés Brugger · ideaworks", 0, 20, 84, 500, 20, -1);
    HWND link = make(L"SysLink", L"<a>https://ideaworks.com.ar/software/aonibackup/</a>", WS_TABSTOP, 20, 108, 500, 20, ID_ABOUT_LINK);
    // Follow the palette: the system link blue is unreadable on the dark background
    LITEM item{};
    item.mask = LIF_ITEMINDEX | LIF_STATE;
    item.state = item.stateMask = LIS_DEFAULTCOLORS;
    SendMessageW(link, LM_SETITEM, 0, reinterpret_cast<LPARAM>(&item));

    make(L"STATIC", L"Licencia MIT. Incluye componentes de terceros:", 0, 20, 142, 500, 20, -1);
    const std::wstring notices = resource_text(IDR_AONI_LICENSE) + L"\r\n\r\n" + resource_text(IDR_AONI_THIRD_PARTY);
    HWND edit = make(L"EDIT", L"", WS_TABSTOP | WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY, 20, 166, 500, 206, ID_ABOUT_NOTICES);
    SetWindowTextW(edit, notices.c_str());
    SetWindowSubclass(edit, about_notices_proc, 1, 0);

    HWND close = make(L"BUTTON", L"Cerrar", BS_DEFPUSHBUTTON | WS_TABSTOP, 420, 388, 100, 28, IDOK);

    if (dark) {
        SetWindowTheme(edit, L"DarkMode_Explorer", nullptr);
        SetWindowTheme(close, L"DarkMode_Explorer", nullptr);
    }
    apply_dwm_window_theme(dlg, dark, st.pal);
    center_window(dlg, owner);
    SetFocus(close);
    run_modal_loop(dlg, owner, st.running);

    if (app_icon) DestroyIcon(app_icon);
    DeleteObject(font);
    DeleteObject(title);
    DeleteObject(st.br_bg);
    DeleteObject(st.br_surface);
}

} // namespace aoni::gui
