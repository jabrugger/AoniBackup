#pragma once

#include "core/dashboard.hpp"
#include "gui/theme.hpp"

#include <windows.h>
#include <objidl.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace Gdiplus {
using std::max;
using std::min;
} // namespace Gdiplus
#include <gdiplus.h>

namespace aoni::gui {

using RunSlotState = aoni::RunSlotState;
using DashboardMetrics = aoni::DashboardMetrics;

namespace detail {

inline Gdiplus::Color to_gp(COLORREF c, BYTE alpha = 255) {
    return Gdiplus::Color(alpha, GetRValue(c), GetGValue(c), GetBValue(c));
}

inline std::wstring fmt_bytes_short(uint64_t b) {
    static constexpr const wchar_t* U[] = {L"B", L"KiB", L"MiB", L"GiB", L"TiB"};
    double v = static_cast<double>(b);
    int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; ++i; }
    std::wostringstream os;
    os << std::fixed << std::setprecision(i == 0 ? 0 : 1) << v << L" " << U[i];
    return os.str();
}

struct DonutSlice {
    int count = 0;
    COLORREF color = 0;
    std::wstring label;
};

inline void add_round_rect(Gdiplus::GraphicsPath& path, Gdiplus::REAL x, Gdiplus::REAL y, Gdiplus::REAL w, Gdiplus::REAL h, Gdiplus::REAL r) {
    Gdiplus::REAL d = r * 2.0f;
    path.AddArc(x, y, d, d, 180.0f, 90.0f);
    path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

inline void draw_kpi_card(
    Gdiplus::Graphics& g,
    Gdiplus::REAL x,
    Gdiplus::REAL y,
    Gdiplus::REAL w,
    Gdiplus::REAL h,
    const UiPalette& pal,
    const std::wstring& kpi_num,
    const std::wstring& kpi_title,
    const std::vector<DonutSlice>& slices,
    const std::vector<std::pair<std::wstring, std::wstring>>& extra_lines) {
    // Subtle card drop shadow
    Gdiplus::GraphicsPath shadow_path;
    add_round_rect(shadow_path, x, y + 1.5f, w, h, 5.0f);
    Gdiplus::SolidBrush shadow_br(Gdiplus::Color(16, 0, 0, 0));
    g.FillPath(&shadow_br, &shadow_path);

    // Card surface + 1px border
    Gdiplus::GraphicsPath card_path;
    add_round_rect(card_path, x, y, w, h, 5.0f);
    Gdiplus::SolidBrush bg_br(to_gp(pal.surface));
    Gdiplus::Pen border_pen(to_gp(pal.border), 1.0f);
    g.FillPath(&bg_br, &card_path);
    g.DrawPath(&border_pen, &card_path);

    Gdiplus::FontFamily ff(pick_font_face(L"Segoe UI Variable Text", L"Segoe UI"));
    Gdiplus::Font f_big(&ff, 11.5f, Gdiplus::FontStyleBold, Gdiplus::UnitPoint);
    Gdiplus::Font f_title(&ff, 9.5f, Gdiplus::FontStyleRegular, Gdiplus::UnitPoint);
    Gdiplus::Font f_leg(&ff, 8.2f, Gdiplus::FontStyleRegular, Gdiplus::UnitPoint);
    Gdiplus::Font f_leg_b(&ff, 8.2f, Gdiplus::FontStyleBold, Gdiplus::UnitPoint);

    Gdiplus::SolidBrush ink_br(to_gp(pal.ink));
    Gdiplus::SolidBrush muted_br(to_gp(pal.muted));

    // Title row: bold figure + subtitle
    Gdiplus::RectF measure_rc{};
    Gdiplus::StringFormat sf;
    sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    g.MeasureString(kpi_num.c_str(), -1, &f_big, Gdiplus::PointF(0, 0), &sf, &measure_rc);

    g.DrawString(kpi_num.c_str(), -1, &f_big, Gdiplus::PointF(x + 14.0f, y + 11.0f), &sf, &ink_br);
    g.DrawString(kpi_title.c_str(), -1, &f_title, Gdiplus::PointF(x + 16.0f + measure_rc.Width, y + 13.0f), &sf, &muted_br);

    // Thin segmented progress bar under title
    Gdiplus::REAL bar_x = x + 14.0f;
    Gdiplus::REAL bar_y = y + 36.0f;
    Gdiplus::REAL bar_w = w - 28.0f;
    Gdiplus::REAL bar_h = 4.0f;
    int total = 0;
    for (const auto& s : slices) total += std::max(0, s.count);
    if (total <= 0) {
        Gdiplus::SolidBrush empty_br(to_gp(pal.chart_gray));
        g.FillRectangle(&empty_br, bar_x, bar_y, bar_w, bar_h);
    } else {
        Gdiplus::REAL cur_x = bar_x;
        for (const auto& s : slices) {
            if (s.count <= 0) continue;
            Gdiplus::REAL seg_w = (bar_w * static_cast<Gdiplus::REAL>(s.count)) / static_cast<Gdiplus::REAL>(total);
            Gdiplus::SolidBrush seg_br(to_gp(s.color));
            g.FillRectangle(&seg_br, cur_x, bar_y, seg_w, bar_h);
            cur_x += seg_w;
        }
    }

    // Donut chart on left side
    Gdiplus::REAL diam = std::min(92.0f, std::max(64.0f, h - 62.0f));
    Gdiplus::REAL cx = x + 16.0f;
    Gdiplus::REAL cy = y + 48.0f + ((h - 60.0f) - diam) * 0.5f;
    if (total <= 0) {
        Gdiplus::SolidBrush ring_br(to_gp(pal.chart_gray));
        g.FillEllipse(&ring_br, cx, cy, diam, diam);
    } else {
        Gdiplus::REAL angle = -90.0f;
        for (const auto& s : slices) {
            if (s.count <= 0) continue;
            Gdiplus::REAL sweep = (360.0f * static_cast<Gdiplus::REAL>(s.count)) / static_cast<Gdiplus::REAL>(total);
            Gdiplus::SolidBrush pie_br(to_gp(s.color));
            g.FillPie(&pie_br, cx, cy, diam, diam, angle, sweep);
            angle += sweep;
        }
        // Subtle slice separators only when > 1 slice
        int nonzero = 0;
        for (const auto& s : slices) if (s.count > 0) ++nonzero;
        if (nonzero > 1) {
            Gdiplus::Pen sep_pen(to_gp(pal.surface), 1.5f);
            angle = -90.0f;
            for (const auto& s : slices) {
                if (s.count <= 0) continue;
                Gdiplus::REAL sweep = (360.0f * static_cast<Gdiplus::REAL>(s.count)) / static_cast<Gdiplus::REAL>(total);
                g.DrawPie(&sep_pen, cx, cy, diam, diam, angle, sweep);
                angle += sweep;
            }
        }
    }
    // Inner donut cutout
    Gdiplus::REAL hole = diam * 0.56f;
    Gdiplus::REAL offset = (diam - hole) * 0.5f;
    g.FillEllipse(&bg_br, cx + offset, cy + offset, hole, hole);

    // Legend on right side
    Gdiplus::REAL lx = cx + diam + 16.0f;
    Gdiplus::REAL ly = y + 50.0f;
    Gdiplus::REAL row_h = 16.0f;
    Gdiplus::StringFormat sf_right;
    sf_right.SetAlignment(Gdiplus::StringAlignmentFar);
    sf_right.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);

    for (const auto& s : slices) {
        std::wstring cnt = std::to_wstring(s.count);
        Gdiplus::RectF num_rc(lx - 4.0f, ly, 26.0f, row_h);
        g.DrawString(cnt.c_str(), -1, &f_leg_b, num_rc, &sf_right, &ink_br);

        Gdiplus::SolidBrush sq_br(to_gp(s.color));
        g.FillRectangle(&sq_br, lx + 27.0f, ly + 4.0f, 8.0f, 8.0f);

        Gdiplus::RectF lbl_rc(lx + 40.0f, ly, std::max(20.0f, (x + w - 10.0f) - (lx + 40.0f)), row_h);
        g.DrawString(s.label.c_str(), -1, &f_leg, lbl_rc, &sf, &muted_br);
        ly += row_h;
    }

    if (!extra_lines.empty()) {
        ly += 4.0f;
        for (const auto& [val, lbl] : extra_lines) {
            Gdiplus::RectF vrc(lx - 4.0f, ly, 58.0f, row_h);
            g.DrawString(val.c_str(), -1, &f_leg_b, vrc, &sf_right, &ink_br);
            Gdiplus::RectF lrc(lx + 58.0f, ly, std::max(20.0f, (x + w - 10.0f) - (lx + 58.0f)), row_h);
            g.DrawString(lbl.c_str(), -1, &f_leg, lrc, &sf, &muted_br);
            ly += row_h;
        }
    }
}

} // namespace detail

inline void paint_dashboard_cards(
    HDC dc,
    const RECT& area,
    const UiPalette& pal,
    const DashboardMetrics& m) {
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);

    const Gdiplus::REAL gutter = 12.0f;
    const Gdiplus::REAL total_w = static_cast<Gdiplus::REAL>(area.right - area.left);
    const Gdiplus::REAL card_w = std::max(180.0f, (total_w - gutter * 2.0f) / 3.0f);
    const Gdiplus::REAL card_h = static_cast<Gdiplus::REAL>(area.bottom - area.top);
    const Gdiplus::REAL y = static_cast<Gdiplus::REAL>(area.top);
    const Gdiplus::REAL x0 = static_cast<Gdiplus::REAL>(area.left);

    // Card 1: Active Tasks & Storage
    detail::draw_kpi_card(
        g, x0, y, card_w, card_h, pal,
        std::to_wstring(m.enabled_tasks),
        L"Tareas activas",
        {
            {m.enabled_tasks, pal.chart_blue, L"Activas"},
            {m.paused_tasks, pal.chart_cyan, L"Pausadas"},
        },
        {
            {detail::fmt_bytes_short(m.selected_bytes), L"Respaldado"},
            {detail::fmt_bytes_short(m.stored_bytes), L"Escrito (dedup)"},
        });

    // Card 2: Execution Status
    int ok_pct = m.total_tasks > 0 ? (m.count_ok * 100) / m.total_tasks : 0;
    detail::draw_kpi_card(
        g, x0 + card_w + gutter, y, card_w, card_h, pal,
        std::to_wstring(ok_pct) + L"%",
        L"Completado",
        {
            {m.count_none, pal.chart_gray, L"Sin ejecutar"},
            {m.count_ok, pal.chart_green, L"Completado"},
            {m.count_partial, pal.chart_amber, L"Con avisos"},
            {m.count_running, pal.chart_yellow, L"En proceso"},
            {m.count_failed, pal.chart_red, L"Fallido"},
        },
        {});

    // Card 3: Backup Freshness (> 48h)
    int stale_count = m.fresh_none + m.fresh_stale;
    int stale_pct = m.total_tasks > 0 ? (stale_count * 100) / m.total_tasks : 0;
    detail::draw_kpi_card(
        g, x0 + (card_w + gutter) * 2.0f, y, card_w, card_h, pal,
        std::to_wstring(stale_pct) + L"%",
        L"Sin backup > 48h",
        {
            {m.fresh_none, pal.chart_gray, L"Sin respaldo OK"},
            {m.fresh_24h, pal.chart_green, L"Menos de 24 h"},
            {m.fresh_48h, pal.chart_amber, L"Entre 24 y 48 h"},
            {m.fresh_stale, pal.chart_red, L"Más de 48 h"},
        },
        {});
}

inline void paint_status_strip_cell(HDC dc, const RECT& rc, COLORREF strip_col) {
    RECT bar{rc.left + 1, rc.top + 3, rc.left + 4, rc.bottom - 4};
    SetDCBrushColor(dc, strip_col);
    FillRect(dc, &bar, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

inline void paint_sparkline_cell(
    HDC dc,
    const RECT& rc,
    const UiPalette& pal,
    const std::vector<RunSlotState>& slots,
    COLORREF row_bg) {
    SetDCBrushColor(dc, row_bg);
    FillRect(dc, &rc, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

    const int box_w = 8;
    const int box_h = 10;
    const int gap = 2;
    const int top = rc.top + ((rc.bottom - rc.top) - box_h) / 2;
    int x = rc.left + 8;

    for (RunSlotState st : slots) {
        if (x + box_w > rc.right - 4) break;
        COLORREF c = pal.chart_gray;
        switch (st) {
            case RunSlotState::Success: c = pal.chart_green; break;
            case RunSlotState::Partial: c = pal.chart_amber; break;
            case RunSlotState::Failed: c = pal.chart_red; break;
            case RunSlotState::Running: c = pal.chart_yellow; break;
            default: c = pal.chart_gray; break;
        }
        RECT sq{x, top, x + box_w, top + box_h};
        SetDCBrushColor(dc, c);
        FillRect(dc, &sq, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        x += box_w + gap;
    }
}

inline void paint_theme_toggle_button(
    const DRAWITEMSTRUCT& dis,
    const UiPalette& pal,
    bool dark_mode,
    HFONT font_ui) {
    HDC dc = dis.hDC;
    RECT rc = dis.rcItem;
    bool disabled = (dis.itemState & ODS_DISABLED) != 0;
    bool pressed = (dis.itemState & ODS_SELECTED) != 0;
    bool hovered = !disabled && is_flat_btn_hovered(dis.hwndItem);

    SetDCBrushColor(dc, pal.topbar_bg);
    FillRect(dc, &rc, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

    COLORREF fill = hovered ? pal.sidebar_hover : pal.topbar_bg;
    COLORREF stroke = pal.topbar_border;
    COLORREF text_col = hovered ? RGB(255, 255, 255) : pal.sidebar_ink;

    RECT box = rc;
    box.left += 1; box.right -= 1; box.top += 1; box.bottom -= 1;
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, hovered ? stroke : fill);
    HGDIOBJ old_br = SelectObject(dc, br);
    HGDIOBJ old_pen = SelectObject(dc, pen);
    RoundRect(dc, box.left, box.top, box.right, box.bottom, 5, 5);
    SelectObject(dc, old_br);
    SelectObject(dc, old_pen);
    DeleteObject(br);
    DeleteObject(pen);

    const wchar_t* label = dark_mode ? L"Claro" : L"Oscuro";
    const int label_len = static_cast<int>(wcslen(label));

    HGDIOBJ old_f = SelectObject(dc, font_ui);
    SIZE sz{};
    GetTextExtentPoint32W(dc, label, label_len, &sz);

    const int icon_sz = 14;
    const int gap = 6;
    const int content_w = icon_sz + gap + sz.cx;
    const int btn_w = rc.right - rc.left;
    const int btn_h = rc.bottom - rc.top;
    const int y_off = (pressed && !disabled) ? 1 : 0;
    const int start_x = rc.left + std::max(4, (btn_w - content_w) / 2);
    const Gdiplus::REAL ic_x = static_cast<Gdiplus::REAL>(start_x) + 7.0f;
    const Gdiplus::REAL ic_y = static_cast<Gdiplus::REAL>(rc.top + btn_h / 2 + y_off);

    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        Gdiplus::SolidBrush fg_br(detail::to_gp(text_col));
        if (!dark_mode) {
            // Crescent moon: outer disc minus offset background disc
            const Gdiplus::REAL d = 11.0f;
            const Gdiplus::REAL d2 = 9.6f;
            Gdiplus::SolidBrush bg_cut(detail::to_gp(fill));
            g.FillEllipse(&fg_br, ic_x - d * 0.5f, ic_y - d * 0.5f, d, d);
            g.FillEllipse(&bg_cut, ic_x - d2 * 0.5f + 3.6f, ic_y - d2 * 0.5f - 1.8f, d2, d2);
        } else {
            // Sun: center disc + 8 rounded radial rays
            const Gdiplus::REAL cd = 5.4f;
            g.FillEllipse(&fg_br, ic_x - cd * 0.5f, ic_y - cd * 0.5f, cd, cd);
            Gdiplus::Pen ray_pen(detail::to_gp(text_col), 1.3f);
            ray_pen.SetStartCap(Gdiplus::LineCapRound);
            ray_pen.SetEndCap(Gdiplus::LineCapRound);
            constexpr float kPi = 3.14159265f;
            for (int i = 0; i < 8; ++i) {
                float a = static_cast<float>(i) * (kPi * 0.25f);
                float ca = std::cosf(a);
                float sa = std::sinf(a);
                g.DrawLine(&ray_pen, ic_x + ca * 4.3f, ic_y + sa * 4.3f, ic_x + ca * 6.4f, ic_y + sa * 6.4f);
            }
        }
    }

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, text_col);
    RECT txt_rc{start_x + icon_sz + gap, rc.top + y_off, rc.right - 2, rc.bottom + y_off};
    DrawTextW(dc, label, label_len, &txt_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, old_f);
}

} // namespace aoni::gui
