#include "gui/monitor.hpp"
#include "gui/resource.h"

#include "core/models.hpp"
#include "core/monitor.hpp"
#include "core/service.hpp"

#include <shellapi.h>

namespace aoni::gui {

namespace {

constexpr UINT WM_MONITOR_TRAY = WM_APP + 1;
constexpr UINT ID_MONITOR_OPEN = 1;
constexpr UINT ID_MONITOR_QUIT = 2;
constexpr UINT_PTR MONITOR_TIMER = 1;

struct Monitor {
    NOTIFYICONDATAW nid{};
    MonitorTracker tracker;
    UINT taskbar_created = 0;
};

void add_icon(Monitor& m) {
    m.nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    Shell_NotifyIconW(NIM_ADD, &m.nid);
}

void poll(Monitor& m) {
    auto status = read_monitor_status();
    if (!status && !is_service_installed()) { // switched to app mode
        DestroyWindow(m.nid.hWnd);
        return;
    }
    auto alert = m.tracker.update(status);
    m.nid.uFlags = NIF_TIP;
    wcsncpy_s(m.nid.szTip, utf8_to_wide(m.tracker.tooltip()).c_str(), _TRUNCATE);
    if (alert) {
        m.nid.uFlags |= NIF_INFO;
        wcsncpy_s(m.nid.szInfoTitle, utf8_to_wide(alert->title).c_str(), _TRUNCATE);
        wcsncpy_s(m.nid.szInfo, utf8_to_wide(alert->body).c_str(), _TRUNCATE);
        m.nid.dwInfoFlags = alert->is_error ? NIIF_ERROR : NIIF_WARNING;
    }
    Shell_NotifyIconW(NIM_MODIFY, &m.nid);
}

void open_app(HWND hwnd) {
    wchar_t self[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, self, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return;
    ShellExecuteW(hwnd, L"runas", self, nullptr, nullptr, SW_SHOWNORMAL);
}

LRESULT CALLBACK monitor_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* m = reinterpret_cast<Monitor*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!m) return DefWindowProcW(hwnd, msg, wp, lp);

    if (msg == m->taskbar_created) { // Explorer restarted
        add_icon(*m);
        return 0;
    }
    if (msg == WM_TIMER) {
        poll(*m);
        return 0;
    }
    if (msg == WM_MONITOR_TRAY) {
        const UINT ev = LOWORD(lp);
        if (ev == WM_LBUTTONDBLCLK || ev == NIN_BALLOONUSERCLICK) {
            open_app(hwnd);
        } else if (ev == WM_RBUTTONUP) {
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, utf8_to_wide(m->tracker.tooltip()).c_str());
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, ID_MONITOR_OPEN, L"Abrir AoniBackup (Administrador)...");
            AppendMenuW(menu, MF_STRING, ID_MONITOR_QUIT, L"Cerrar el monitor");
            POINT pt{};
            GetCursorPos(&pt);
            SetForegroundWindow(hwnd);
            const int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
            DestroyMenu(menu);
            if (cmd == static_cast<int>(ID_MONITOR_OPEN)) open_app(hwnd);
            if (cmd == static_cast<int>(ID_MONITOR_QUIT)) DestroyWindow(hwnd);
        }
        return 0;
    }
    if (msg == WM_DESTROY) {
        Shell_NotifyIconW(NIM_DELETE, &m->nid);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int run_tray_monitor(HINSTANCE hinst) {
    CreateMutexW(nullptr, TRUE, L"Local\\AoniBackupMonitorMutex");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    WNDCLASSW wc{};
    wc.lpfnWndProc = monitor_proc;
    wc.hInstance = hinst;
    wc.lpszClassName = L"AoniBackupMonitorWin";
    RegisterClassW(&wc);

    // A hidden top-level window (not message-only) so it receives "TaskbarCreated".
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"AoniBackup Monitor", WS_OVERLAPPED,
                                0, 0, 0, 0, nullptr, nullptr, hinst, nullptr);
    if (!hwnd) return 1;

    Monitor m;
    m.taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    m.nid.cbSize = sizeof(m.nid);
    m.nid.hWnd = hwnd;
    m.nid.uID = 1;
    m.nid.uCallbackMessage = WM_MONITOR_TRAY;
    m.nid.hIcon = static_cast<HICON>(
        LoadImageW(hinst, MAKEINTRESOURCEW(IDI_AONI_APP), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));
    if (!m.nid.hIcon) m.nid.hIcon = LoadIconW(nullptr, IDI_SHIELD);
    wcscpy_s(m.nid.szTip, L"AoniBackup");
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&m));
    add_icon(m);
    poll(m);
    SetTimer(hwnd, MONITOR_TIMER, 3000, nullptr);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

} // namespace aoni::gui
