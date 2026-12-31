#pragma once

#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <uxtheme.h>

#include <algorithm>
#include <cwchar>
#include <string>

namespace aoni::gui {

struct UiPalette {
    // Main canvas & surfaces
    COLORREF bg;            // Main dashboard background
    COLORREF bar;           // Bottom status bar & secondary bars
    COLORREF surface;       // Cards, listviews & edits background
    COLORREF surface_hover; // Subtle button / row hover background
    COLORREF border;        // 1px subtle separator / card border
    COLORREF ink;           // Primary text
    COLORREF muted;         // Secondary / muted text

    // Primary UI accent color
    COLORREF accent;
    COLORREF accent_hover;
    COLORREF accent_text;

    // Semantic status colors
    COLORREF danger;
    COLORREF danger_bg;
    COLORREF ok_text;
    COLORREF warn_text;
    COLORREF err_text;

    // Dark enterprise shell (sidebar + top header bar)
    COLORREF topbar_bg;
    COLORREF topbar_border;
    COLORREF topbar_ink;
    COLORREF sidebar_bg;
    COLORREF sidebar_hover;
    COLORREF sidebar_active;
    COLORREF sidebar_ink;
    COLORREF sidebar_muted;
    COLORREF sidebar_accent; // Warm amber brand/active indicator

    // Chart / donut / sparkline palette
    COLORREF chart_blue;
    COLORREF chart_cyan;
    COLORREF chart_green;
    COLORREF chart_amber;
    COLORREF chart_yellow;
    COLORREF chart_red;
    COLORREF chart_gray;
};

inline const wchar_t* pick_font_face(const wchar_t* preferred, const wchar_t* fallback) {
    if (!preferred || !*preferred) return fallback;
    HDC dc = GetDC(nullptr);
    if (!dc) return fallback;
    LOGFONTW lf{};
    lf.lfCharSet = DEFAULT_CHARSET;
    wcsncpy_s(lf.lfFaceName, preferred, _TRUNCATE);
    bool found = false;
    EnumFontFamiliesExW(
        dc, &lf,
        [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM lp) -> int {
            *reinterpret_cast<bool*>(lp) = true;
            return 0;
        },
        reinterpret_cast<LPARAM>(&found), 0);
    ReleaseDC(nullptr, dc);
    return found ? preferred : fallback;
}

inline UiPalette make_palette(bool dark) {
    if (dark) {
        return UiPalette{
            RGB(29, 33, 41),    // bg (#1D2129)
            RGB(24, 28, 35),    // bar (#181C23)
            RGB(37, 42, 52),    // surface (#252A34)
            RGB(48, 55, 68),    // surface_hover (#303744)
            RGB(55, 62, 76),    // border (#373E4C)
            RGB(238, 242, 246), // ink (#EEF2F6)
            RGB(148, 163, 184), // muted (#94A3B8)

            RGB(14, 165, 233),  // accent (#0EA5E9)
            RGB(2, 132, 199),   // accent_hover (#0284C7)
            RGB(255, 255, 255), // accent_text

            RGB(248, 113, 113), // danger (#F87171)
            RGB(69, 26, 30),    // danger_bg
            RGB(74, 222, 128),  // ok_text (#4ADE80)
            RGB(251, 191, 36),  // warn_text (#FBBF24)
            RGB(248, 113, 113), // err_text (#F87171)

            RGB(22, 25, 31),    // topbar_bg (#16191F)
            RGB(40, 46, 56),    // topbar_border
            RGB(241, 245, 249), // topbar_ink
            RGB(22, 25, 31),    // sidebar_bg (#16191F)
            RGB(34, 39, 48),    // sidebar_hover
            RGB(40, 46, 56),    // sidebar_active
            RGB(226, 232, 240), // sidebar_ink
            RGB(148, 163, 184), // sidebar_muted
            RGB(245, 158, 11),  // sidebar_accent (#F59E0B)

            RGB(56, 189, 248),  // chart_blue
            RGB(34, 211, 238),  // chart_cyan
            RGB(74, 222, 128),  // chart_green
            RGB(251, 191, 36),  // chart_amber
            RGB(250, 204, 21),  // chart_yellow
            RGB(248, 113, 113), // chart_red
            RGB(75, 85, 99),    // chart_gray
        };
    }

    // Light mode: dark shell + soft gray canvas + crisp white cards
    return UiPalette{
        RGB(242, 244, 247), // bg (#F2F4F7)
        RGB(255, 255, 255), // bar (#FFFFFF)
        RGB(255, 255, 255), // surface (#FFFFFF)
        RGB(238, 242, 246), // surface_hover (#EEF2F6)
        RGB(222, 226, 232), // border (#DEE2E8)
        RGB(31, 41, 55),    // ink (#1F2937)
        RGB(100, 116, 139), // muted (#64748B)

        RGB(11, 117, 201),  // accent (#0B75C9)
        RGB(9, 95, 165),    // accent_hover (#095FA5)
        RGB(255, 255, 255), // accent_text

        RGB(229, 83, 75),   // danger (#E5534B)
        RGB(254, 242, 242), // danger_bg
        RGB(52, 138, 36),   // ok_text
        RGB(209, 122, 0),   // warn_text
        RGB(208, 56, 48),   // err_text

        RGB(38, 41, 46),    // topbar_bg (#26292E)
        RGB(54, 58, 65),    // topbar_border
        RGB(248, 250, 252), // topbar_ink
        RGB(38, 41, 46),    // sidebar_bg (#26292E)
        RGB(50, 54, 61),    // sidebar_hover
        RGB(56, 61, 69),    // sidebar_active
        RGB(232, 235, 240), // sidebar_ink
        RGB(162, 170, 182), // sidebar_muted
        RGB(245, 158, 11),  // sidebar_accent (#F59E0B)

        RGB(11, 117, 201),  // chart_blue (#0B75C9)
        RGB(34, 184, 207),  // chart_cyan (#22B8CF)
        RGB(101, 183, 65),  // chart_green (#65B741)
        RGB(245, 166, 35),  // chart_amber (#F5A623)
        RGB(250, 204, 21),  // chart_yellow (#FACC15)
        RGB(229, 83, 75),   // chart_red (#E5534B)
        RGB(197, 203, 211), // chart_gray (#C5CBD3)
    };
}

inline void apply_dwm_window_theme(HWND hwnd, bool /*dark*/, const UiPalette& pal) {
    if (!hwnd) return;
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    // Keep the Windows 11 title bar merged seamlessly with the dark topbar in both Light and Dark mode.
    BOOL use_dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20, &use_dark, sizeof(use_dark)); // DWMWA_USE_IMMERSIVE_DARK_MODE
    DwmSetWindowAttribute(hwnd, 19, &use_dark, sizeof(use_dark)); // Win10 fallback
    DWORD caption = pal.topbar_bg;
    DWORD caption_text = pal.topbar_ink;
    DWORD border = pal.topbar_border;
    DwmSetWindowAttribute(hwnd, 35, &caption, sizeof(caption));           // DWMWA_CAPTION_COLOR
    DwmSetWindowAttribute(hwnd, 36, &caption_text, sizeof(caption_text)); // DWMWA_TEXT_COLOR
    DwmSetWindowAttribute(hwnd, 34, &border, sizeof(border));             // DWMWA_BORDER_COLOR
}

enum class FlatBtnVariant {
    Primary,
    Secondary,
    Danger,
    NavTab,
    Ghost,
    SidebarItem,
    SidebarSub,
    TopBarGhost,
    TopBarPrimary,
};

inline bool is_flat_btn_hovered(HWND btn) {
    return GetPropW(btn, L"AoniHover") != nullptr;
}

inline LRESULT CALLBACK flat_btn_subclass_proc(
    HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_MOUSEMOVE: {
            if (!GetPropW(hwnd, L"AoniHover")) {
                SetPropW(hwnd, L"AoniHover", reinterpret_cast<HANDLE>(1));
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }
        case WM_MOUSELEAVE:
            RemovePropW(hwnd, L"AoniHover");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case WM_THEMECHANGED:
            if (GetWindowTheme(hwnd) != nullptr) {
                SetWindowTheme(hwnd, L"", L"");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_NCDESTROY:
            RemovePropW(hwnd, L"AoniHover");
            RemoveWindowSubclass(hwnd, flat_btn_subclass_proc, uid);
            break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

inline void make_flat_button(HWND btn) {
    if (!btn) return;
    SetWindowTheme(btn, L"", L"");
    SetWindowSubclass(btn, flat_btn_subclass_proc, 101, 0);
}

inline void paint_flat_button(
    const DRAWITEMSTRUCT& dis,
    const UiPalette& pal,
    FlatBtnVariant variant,
    bool active_tab,
    HFONT font_ui,
    HFONT font_bold) {
    HDC dc = dis.hDC;
    RECT rc = dis.rcItem;
    bool disabled = (dis.itemState & ODS_DISABLED) != 0;
    bool pressed = (dis.itemState & ODS_SELECTED) != 0;
    bool hovered = !disabled && is_flat_btn_hovered(dis.hwndItem);

    // ---- Dark Sidebar Navigation Items ----
    if (variant == FlatBtnVariant::SidebarItem || variant == FlatBtnVariant::SidebarSub) {
        COLORREF fill = active_tab ? pal.sidebar_active : (hovered ? pal.sidebar_hover : pal.sidebar_bg);
        SetDCBrushColor(dc, fill);
        FillRect(dc, &rc, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

        if (active_tab && variant == FlatBtnVariant::SidebarItem) {
            RECT bar{rc.left, rc.top + 3, rc.left + 3, rc.bottom - 3};
            SetDCBrushColor(dc, pal.sidebar_accent);
            FillRect(dc, &bar, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        }

        COLORREF text_col = pal.sidebar_muted;
        if (active_tab) {
            text_col = pal.sidebar_accent;
        } else if (hovered) {
            text_col = pal.sidebar_ink;
        } else if (variant == FlatBtnVariant::SidebarItem) {
            text_col = pal.sidebar_ink;
        }

        wchar_t text[128]{};
        GetWindowTextW(dis.hwndItem, text, 128);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, text_col);
        HGDIOBJ old_f = SelectObject(dc, (active_tab && variant == FlatBtnVariant::SidebarItem) ? font_bold : font_ui);
        RECT txt_rc = rc;
        txt_rc.left += (variant == FlatBtnVariant::SidebarSub) ? 28 : 16;
        txt_rc.right -= 8;
        DrawTextW(dc, text, -1, &txt_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(dc, old_f);
        return;
    }

    // ---- Top Dark Bar Buttons ----
    if (variant == FlatBtnVariant::TopBarGhost || variant == FlatBtnVariant::TopBarPrimary) {
        SetDCBrushColor(dc, pal.topbar_bg);
        FillRect(dc, &rc, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

        COLORREF fill = pal.topbar_bg;
        COLORREF stroke = pal.topbar_border;
        COLORREF text_col = pal.topbar_ink;
        bool draw_border = false;

        if (variant == FlatBtnVariant::TopBarPrimary) {
            fill = hovered ? RGB(45, 160, 88) : RGB(36, 138, 72);
            stroke = fill;
            text_col = RGB(255, 255, 255);
        } else {
            fill = hovered ? pal.sidebar_hover : pal.topbar_bg;
            draw_border = hovered;
            text_col = hovered ? RGB(255, 255, 255) : pal.sidebar_ink;
        }

        RECT box = rc;
        box.left += 1; box.right -= 1; box.top += 1; box.bottom -= 1;
        HBRUSH br = CreateSolidBrush(fill);
        HPEN pen = CreatePen(PS_SOLID, 1, draw_border ? stroke : fill);
        HGDIOBJ old_br = SelectObject(dc, br);
        HGDIOBJ old_pen = SelectObject(dc, pen);
        RoundRect(dc, box.left, box.top, box.right, box.bottom, 5, 5);
        SelectObject(dc, old_br);
        SelectObject(dc, old_pen);
        DeleteObject(br);
        DeleteObject(pen);

        wchar_t text[128]{};
        GetWindowTextW(dis.hwndItem, text, 128);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, text_col);
        HGDIOBJ old_f = SelectObject(dc, variant == FlatBtnVariant::TopBarPrimary ? font_bold : font_ui);
        RECT txt_rc = rc;
        if (pressed && !disabled) OffsetRect(&txt_rc, 0, 1);
        DrawTextW(dc, text, -1, &txt_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, old_f);
        return;
    }

    // ---- Main Light/Dark Canvas Controls ----
    COLORREF parent_bg = pal.bg;
    SetDCBrushColor(dc, parent_bg);
    FillRect(dc, &rc, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

    COLORREF fill = parent_bg;
    COLORREF stroke = parent_bg;
    COLORREF text_col = pal.ink;
    bool draw_border = false;
    int radius = 4;

    switch (variant) {
        case FlatBtnVariant::Primary:
            fill = disabled ? pal.border : ((hovered || pressed) ? pal.accent_hover : pal.accent);
            stroke = fill;
            text_col = disabled ? pal.muted : pal.accent_text;
            break;
        case FlatBtnVariant::Danger:
            fill = disabled ? pal.surface : (hovered || pressed ? pal.danger_bg : pal.surface);
            stroke = disabled ? pal.border : (hovered ? pal.danger : pal.border);
            text_col = disabled ? pal.muted : pal.danger;
            draw_border = true;
            break;
        case FlatBtnVariant::NavTab:
            fill = hovered ? pal.surface_hover : pal.surface;
            stroke = active_tab ? pal.accent : pal.border;
            text_col = active_tab ? pal.accent : (hovered ? pal.ink : pal.muted);
            draw_border = true;
            break;
        case FlatBtnVariant::Ghost:
            fill = hovered ? pal.surface_hover : parent_bg;
            stroke = hovered ? pal.border : parent_bg;
            text_col = hovered ? pal.ink : pal.muted;
            draw_border = hovered;
            break;
        case FlatBtnVariant::Secondary:
        default:
            fill = disabled ? pal.bg : (hovered || pressed ? pal.surface_hover : pal.surface);
            stroke = pal.border;
            text_col = disabled ? pal.muted : pal.ink;
            draw_border = true;
            break;
    }

    RECT box = rc;
    box.top += 1;
    box.bottom -= 1;
    box.left += 1;
    box.right -= 1;

    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, draw_border ? stroke : fill);
    HGDIOBJ old_br = SelectObject(dc, br);
    HGDIOBJ old_pen = SelectObject(dc, pen);
    RoundRect(dc, box.left, box.top, box.right, box.bottom, radius, radius);
    SelectObject(dc, old_br);
    SelectObject(dc, old_pen);
    DeleteObject(br);
    DeleteObject(pen);

    wchar_t text[128]{};
    GetWindowTextW(dis.hwndItem, text, 128);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, text_col);
    HFONT use_font = (variant == FlatBtnVariant::Primary || (variant == FlatBtnVariant::NavTab && active_tab))
        ? font_bold
        : font_ui;
    HGDIOBJ old_f = SelectObject(dc, use_font);
    RECT txt_rc = rc;
    if (pressed && !disabled) OffsetRect(&txt_rc, 0, 1);
    DrawTextW(dc, text, -1, &txt_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, old_f);
}

} // namespace aoni::gui
