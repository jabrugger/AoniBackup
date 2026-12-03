#pragma once

#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <uxtheme.h>

#include <algorithm>
#include <string>

namespace aoni::gui {

struct UiPalette {
    COLORREF bg;            // Main content background
    COLORREF bar;           // Top header & bottom status bar background
    COLORREF surface;       // Controls / listviews / edits background
    COLORREF surface_hover; // Subtle button / tab hover background
    COLORREF border;        // 1px subtle separator / control border
    COLORREF ink;           // Primary text
    COLORREF muted;         // Secondary / muted text
    COLORREF accent;        // Patagonian teal primary accent
    COLORREF accent_hover;  // Hover state for primary accent
    COLORREF accent_text;   // Text on primary accent (white)
    COLORREF danger;        // Red for cancel / delete
    COLORREF danger_bg;     // Subtle red hover tint
    COLORREF ok_text;       // Emerald green for success status
    COLORREF warn_text;     // Amber for partial status
    COLORREF err_text;      // Crimson for failed status
};

inline UiPalette make_palette(bool dark) {
    if (dark) {
        return UiPalette{
            RGB(20, 24, 32),    // bg (#141820)
            RGB(25, 31, 41),    // bar (#191F29)
            RGB(29, 36, 48),    // surface (#1D2430)
            RGB(40, 49, 64),    // surface_hover (#283140)
            RGB(46, 56, 72),    // border (#2E3848)
            RGB(241, 245, 249), // ink (#F1F5F9)
            RGB(148, 163, 184), // muted (#94A3B8)
            RGB(20, 184, 166),  // accent (#14B8A6)
            RGB(13, 148, 136),  // accent_hover (#0D9488)
            RGB(255, 255, 255), // accent_text
            RGB(248, 113, 113), // danger (#F87171)
            RGB(69, 26, 30),    // danger_bg
            RGB(52, 211, 153),  // ok_text (#34D399)
            RGB(251, 191, 36),  // warn_text (#FBBF24)
            RGB(248, 113, 113), // err_text (#F87171)
        };
    }
    // Light mode: crisp Chucao-inspired clean flat white/slate aesthetic
    return UiPalette{
        RGB(248, 250, 252), // bg (#F8FAFC)
        RGB(255, 255, 255), // bar (#FFFFFF)
        RGB(255, 255, 255), // surface (#FFFFFF)
        RGB(241, 245, 249), // surface_hover (#F1F5F9)
        RGB(226, 232, 240), // border (#E2E8F0)
        RGB(15, 23, 42),    // ink (#0F172A)
        RGB(100, 116, 139), // muted (#64748B)
        RGB(15, 118, 110),  // accent (#0F766E)
        RGB(17, 94, 89),    // accent_hover (#115E59)
        RGB(255, 255, 255), // accent_text
        RGB(220, 38, 38),   // danger (#DC2626)
        RGB(254, 242, 242), // danger_bg (#FEF2F2)
        RGB(5, 150, 105),   // ok_text (#059669)
        RGB(217, 119, 6),   // warn_text (#D97706)
        RGB(220, 38, 38),   // err_text (#DC2626)
    };
}

inline void apply_dwm_window_theme(HWND hwnd, bool dark, const UiPalette& pal) {
    if (!hwnd) return;
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    BOOL val = dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, 20, &val, sizeof(val)); // DWMWA_USE_IMMERSIVE_DARK_MODE
    DwmSetWindowAttribute(hwnd, 19, &val, sizeof(val)); // older Win10 fallback
    DWORD caption = dark ? pal.bar : 0xFFFFFFFF;
    DWORD caption_text = dark ? pal.ink : 0xFFFFFFFF;
    DWORD border = dark ? pal.border : 0xFFFFFFFF;
    DwmSetWindowAttribute(hwnd, 35, &caption, sizeof(caption));       // DWMWA_CAPTION_COLOR
    DwmSetWindowAttribute(hwnd, 36, &caption_text, sizeof(caption_text)); // DWMWA_TEXT_COLOR
    DwmSetWindowAttribute(hwnd, 34, &border, sizeof(border));         // DWMWA_BORDER_COLOR
}

enum class FlatBtnVariant {
    Primary,
    Secondary,
    Danger,
    NavTab,
    Ghost,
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

    // Paint parent background behind rounded corners
    COLORREF parent_bg = (variant == FlatBtnVariant::NavTab || variant == FlatBtnVariant::Ghost) ? pal.bar : pal.bg;
    SetDCBrushColor(dc, parent_bg);
    FillRect(dc, &rc, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

    COLORREF fill = parent_bg;
    COLORREF stroke = parent_bg;
    COLORREF text_col = pal.ink;
    bool draw_border = false;
    int radius = 6;

    switch (variant) {
        case FlatBtnVariant::Primary:
            fill = disabled ? pal.border : ((hovered || pressed) ? pal.accent_hover : pal.accent);
            stroke = fill;
            text_col = disabled ? pal.muted : pal.accent_text;
            break;
        case FlatBtnVariant::Danger:
            fill = disabled ? parent_bg : (hovered || pressed ? pal.danger_bg : parent_bg);
            stroke = disabled ? parent_bg : (hovered ? pal.danger : pal.border);
            text_col = disabled ? pal.muted : pal.danger;
            draw_border = !disabled && hovered;
            break;
        case FlatBtnVariant::NavTab:
            fill = hovered ? pal.surface_hover : pal.bar;
            stroke = fill;
            text_col = active_tab ? pal.accent : (hovered ? pal.ink : pal.muted);
            radius = 6;
            break;
        case FlatBtnVariant::Ghost:
            fill = hovered ? pal.surface_hover : pal.bar;
            stroke = hovered ? pal.border : pal.bar;
            text_col = hovered ? pal.ink : pal.muted;
            draw_border = hovered;
            radius = 6;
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
    if (variant == FlatBtnVariant::NavTab) {
        box.top += 6;
        box.bottom -= 6;
    } else {
        box.top += 1;
        box.bottom -= 1;
        box.left += 1;
        box.right -= 1;
    }

    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, draw_border ? stroke : fill);
    HGDIOBJ old_br = SelectObject(dc, br);
    HGDIOBJ old_pen = SelectObject(dc, pen);
    RoundRect(dc, box.left, box.top, box.right, box.bottom, radius, radius);
    SelectObject(dc, old_br);
    SelectObject(dc, old_pen);
    DeleteObject(br);
    DeleteObject(pen);

    // Active indicator bar under NavTab
    if (variant == FlatBtnVariant::NavTab && active_tab) {
        RECT bar_rc{rc.left + 10, rc.bottom - 3, rc.right - 10, rc.bottom};
        SetDCBrushColor(dc, pal.accent);
        FillRect(dc, &bar_rc, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }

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
