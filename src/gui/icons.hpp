#pragma once

#include "gui/theme.hpp"

#include <windows.h>
#include <objidl.h>

#include <algorithm>
#include <cmath>
#include <cwchar>

namespace Gdiplus {
using std::max;
using std::min;
} // namespace Gdiplus
#include <gdiplus.h>

namespace aoni::gui {

enum class UiIcon {
    // Dashboard toolbar
    PlusCircle,
    Play,
    StopCircle,
    Edit,
    Copy,
    Trash,
    FilterClear,
    Save,
    // Explorer toolbar
    Refresh,
    FolderPlus,
    Diff,
    HardDrive,
    ExternalLink,
    RestoreItem,
    RestoreAll,
    // Destinations toolbar
    ShieldCheck,
    SampleCheck,
    Compact,
    Key,
    NetworkUser,
    // Sidebar
    Dashboard,
    Explorer,
    Destinations,
    Import,
    Export,
    Bell,
    Settings,
};

enum class ToolbarTone {
    Normal,
    Primary,
    Danger,
};

inline COLORREF blend_color(COLORREF a, COLORREF b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    auto ch = [t](int ca, int cb) -> BYTE {
        return static_cast<BYTE>(std::clamp(static_cast<int>(std::lround(ca + (cb - ca) * t)), 0, 255));
    };
    return RGB(
        ch(GetRValue(a), GetRValue(b)),
        ch(GetGValue(a), GetGValue(b)),
        ch(GetBValue(a), GetBValue(b)));
}

inline Gdiplus::Color to_gp_col(COLORREF c, BYTE alpha = 255) {
    return Gdiplus::Color(alpha, GetRValue(c), GetGValue(c), GetBValue(c));
}

inline void add_rrect(
    Gdiplus::GraphicsPath& path,
    Gdiplus::REAL x,
    Gdiplus::REAL y,
    Gdiplus::REAL w,
    Gdiplus::REAL h,
    Gdiplus::REAL r) {
    const Gdiplus::REAL d = r * 2.0f;
    path.AddArc(x, y, d, d, 180.0f, 90.0f);
    path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

inline void draw_ui_icon(
    Gdiplus::Graphics& g,
    UiIcon icon,
    float cx,
    float cy,
    float size,
    Gdiplus::Color color,
    float stroke_w = 1.65f) {
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);

    Gdiplus::Pen pen(color, stroke_w);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    Gdiplus::SolidBrush br(color);

    const float s = size;
    const float u = s / 20.0f; // normalized 20x20 coordinate unit
    auto px = [cx, u](float v) { return cx + (v - 10.0f) * u; };
    auto py = [cy, u](float v) { return cy + (v - 10.0f) * u; };

    switch (icon) {
        case UiIcon::PlusCircle: {
            g.DrawEllipse(&pen, px(2.5f), py(2.5f), 15.0f * u, 15.0f * u);
            g.DrawLine(&pen, px(10.0f), py(6.6f), px(10.0f), py(13.4f));
            g.DrawLine(&pen, px(6.6f), py(10.0f), px(13.4f), py(10.0f));
            break;
        }
        case UiIcon::Play: {
            Gdiplus::PointF pts[3] = {
                {px(6.8f), py(4.5f)},
                {px(15.6f), py(10.0f)},
                {px(6.8f), py(15.5f)},
            };
            g.DrawPolygon(&pen, pts, 3);
            break;
        }
        case UiIcon::StopCircle: {
            g.DrawEllipse(&pen, px(2.5f), py(2.5f), 15.0f * u, 15.0f * u);
            Gdiplus::GraphicsPath sq;
            add_rrect(sq, px(7.4f), py(7.4f), 5.2f * u, 5.2f * u, 1.0f * u);
            g.DrawPath(&pen, &sq);
            break;
        }
        case UiIcon::Edit: {
            // Pencil body diagonal
            Gdiplus::PointF body[5] = {
                {px(13.2f), py(3.6f)},
                {px(16.4f), py(6.8f)},
                {px(7.2f), py(16.0f)},
                {px(3.5f), py(16.5f)},
                {px(4.0f), py(12.8f)},
            };
            g.DrawPolygon(&pen, body, 5);
            g.DrawLine(&pen, px(11.4f), py(5.4f), px(14.6f), py(8.6f));
            break;
        }
        case UiIcon::Copy: {
            // Back rectangle (top-left L outline)
            Gdiplus::PointF back[3] = {
                {px(4.2f), py(12.5f)},
                {px(4.2f), py(3.8f)},
                {px(12.5f), py(3.8f)},
            };
            g.DrawLines(&pen, back, 3);
            // Front rounded rectangle
            Gdiplus::GraphicsPath front;
            add_rrect(front, px(7.4f), py(7.4f), 9.0f * u, 9.2f * u, 1.6f * u);
            g.DrawPath(&pen, &front);
            break;
        }
        case UiIcon::Trash: {
            g.DrawLine(&pen, px(3.8f), py(5.8f), px(16.2f), py(5.8f));
            g.DrawLine(&pen, px(7.8f), py(3.4f), px(12.2f), py(3.4f));
            g.DrawLine(&pen, px(7.4f), py(5.8f), px(7.8f), py(3.4f));
            g.DrawLine(&pen, px(12.6f), py(5.8f), px(12.2f), py(3.4f));
            Gdiplus::PointF bin[4] = {
                {px(5.4f), py(5.8f)},
                {px(6.2f), py(16.5f)},
                {px(13.8f), py(16.5f)},
                {px(14.6f), py(5.8f)},
            };
            g.DrawLines(&pen, bin, 4);
            g.DrawLine(&pen, px(8.7f), py(9.0f), px(8.9f), py(13.7f));
            g.DrawLine(&pen, px(11.3f), py(9.0f), px(11.1f), py(13.7f));
            break;
        }
        case UiIcon::FilterClear: {
            // Minimal circle with X
            g.DrawEllipse(&pen, px(2.8f), py(2.8f), 14.4f * u, 14.4f * u);
            g.DrawLine(&pen, px(7.3f), py(7.3f), px(12.7f), py(12.7f));
            g.DrawLine(&pen, px(12.7f), py(7.3f), px(7.3f), py(12.7f));
            break;
        }
        case UiIcon::Save: {
            // Tray + downward arrow
            Gdiplus::PointF tray[4] = {
                {px(3.5f), py(12.4f)},
                {px(3.5f), py(16.2f)},
                {px(16.5f), py(16.2f)},
                {px(16.5f), py(12.4f)},
            };
            g.DrawLines(&pen, tray, 4);
            g.DrawLine(&pen, px(10.0f), py(3.5f), px(10.0f), py(12.2f));
            g.DrawLine(&pen, px(6.7f), py(9.1f), px(10.0f), py(12.4f));
            g.DrawLine(&pen, px(13.3f), py(9.1f), px(10.0f), py(12.4f));
            break;
        }
        case UiIcon::Refresh: {
            g.DrawArc(&pen, px(3.0f), py(3.0f), 14.0f * u, 14.0f * u, -40.0f, 290.0f);
            // Arrow head near top-right
            g.DrawLine(&pen, px(12.6f), py(4.6f), px(16.2f), py(5.3f));
            g.DrawLine(&pen, px(16.2f), py(1.7f), px(16.2f), py(5.3f));
            break;
        }
        case UiIcon::FolderPlus: {
            Gdiplus::PointF fld[6] = {
                {px(2.8f), py(5.8f)},
                {px(2.8f), py(15.6f)},
                {px(17.2f), py(15.6f)},
                {px(17.2f), py(6.8f)},
                {px(9.8f), py(6.8f)},
                {px(8.0f), py(4.6f)},
            };
            g.DrawPolygon(&pen, fld, 6);
            g.DrawLine(&pen, px(10.0f), py(9.0f), px(10.0f), py(13.4f));
            g.DrawLine(&pen, px(7.8f), py(11.2f), px(12.2f), py(11.2f));
            break;
        }
        case UiIcon::Diff: {
            // Opposing horizontal arrows (compare)
            g.DrawLine(&pen, px(4.2f), py(7.2f), px(15.8f), py(7.2f));
            g.DrawLine(&pen, px(12.8f), py(4.4f), px(15.8f), py(7.2f));
            g.DrawLine(&pen, px(12.8f), py(10.0f), px(15.8f), py(7.2f));

            g.DrawLine(&pen, px(15.8f), py(13.0f), px(4.2f), py(13.0f));
            g.DrawLine(&pen, px(7.2f), py(10.2f), px(4.2f), py(13.0f));
            g.DrawLine(&pen, px(7.2f), py(15.8f), px(4.2f), py(13.0f));
            break;
        }
        case UiIcon::HardDrive: {
            Gdiplus::GraphicsPath drv;
            add_rrect(drv, px(2.8f), py(4.8f), 14.4f * u, 10.4f * u, 2.0f * u);
            g.DrawPath(&pen, &drv);
            g.DrawLine(&pen, px(2.8f), py(11.2f), px(17.2f), py(11.2f));
            g.FillEllipse(&br, px(13.3f), py(12.6f), 1.6f * u, 1.6f * u);
            g.DrawLine(&pen, px(5.6f), py(13.3f), px(9.2f), py(13.3f));
            break;
        }
        case UiIcon::ExternalLink: {
            Gdiplus::PointF box[5] = {
                {px(10.5f), py(4.0f)},
                {px(3.8f), py(4.0f)},
                {px(3.8f), py(16.2f)},
                {px(16.0f), py(16.2f)},
                {px(16.0f), py(9.5f)},
            };
            g.DrawLines(&pen, box, 5);
            g.DrawLine(&pen, px(9.6f), py(10.4f), px(16.3f), py(3.7f));
            g.DrawLine(&pen, px(12.2f), py(3.7f), px(16.3f), py(3.7f));
            g.DrawLine(&pen, px(16.3f), py(3.7f), px(16.3f), py(7.8f));
            break;
        }
        case UiIcon::RestoreItem: {
            // Tray + upward arrow
            Gdiplus::PointF tray[4] = {
                {px(3.5f), py(12.6f)},
                {px(3.5f), py(16.2f)},
                {px(16.5f), py(16.2f)},
                {px(16.5f), py(12.6f)},
            };
            g.DrawLines(&pen, tray, 4);
            g.DrawLine(&pen, px(10.0f), py(12.4f), px(10.0f), py(3.8f));
            g.DrawLine(&pen, px(6.7f), py(7.0f), px(10.0f), py(3.7f));
            g.DrawLine(&pen, px(13.3f), py(7.0f), px(10.0f), py(3.7f));
            break;
        }
        case UiIcon::RestoreAll: {
            // History counter-clockwise arc + arrow
            g.DrawArc(&pen, px(3.0f), py(3.0f), 14.0f * u, 14.0f * u, 195.0f, 295.0f);
            g.DrawLine(&pen, px(3.3f), py(4.0f), px(3.3f), py(8.0f));
            g.DrawLine(&pen, px(3.3f), py(8.0f), px(7.3f), py(8.0f));
            g.DrawLine(&pen, px(10.0f), py(6.6f), px(10.0f), py(10.4f));
            g.DrawLine(&pen, px(10.0f), py(10.4f), px(12.8f), py(12.0f));
            break;
        }
        case UiIcon::ShieldCheck: {
            Gdiplus::PointF sh[6] = {
                {px(10.0f), py(2.8f)},
                {px(16.2f), py(5.2f)},
                {px(15.6f), py(11.4f)},
                {px(10.0f), py(17.0f)},
                {px(4.4f), py(11.4f)},
                {px(3.8f), py(5.2f)},
            };
            g.DrawPolygon(&pen, sh, 6);
            Gdiplus::PointF ck[3] = {
                {px(7.2f), py(10.2f)},
                {px(9.2f), py(12.2f)},
                {px(13.0f), py(8.0f)},
            };
            g.DrawLines(&pen, ck, 3);
            break;
        }
        case UiIcon::SampleCheck: {
            // Magnifying glass + checkmark
            g.DrawEllipse(&pen, px(2.8f), py(2.8f), 11.4f * u, 11.4f * u);
            g.DrawLine(&pen, px(12.8f), py(12.8f), px(17.0f), py(17.0f));
            Gdiplus::PointF ck[3] = {
                {px(6.0f), py(8.6f)},
                {px(7.8f), py(10.4f)},
                {px(11.2f), py(6.8f)},
            };
            g.DrawLines(&pen, ck, 3);
            break;
        }
        case UiIcon::Compact: {
            // Two vertical arrows converging onto center horizontal rule
            g.DrawLine(&pen, px(3.8f), py(10.0f), px(16.2f), py(10.0f));
            g.DrawLine(&pen, px(10.0f), py(2.6f), px(10.0f), py(7.4f));
            g.DrawLine(&pen, px(7.4f), py(5.0f), px(10.0f), py(7.6f));
            g.DrawLine(&pen, px(12.6f), py(5.0f), px(10.0f), py(7.6f));

            g.DrawLine(&pen, px(10.0f), py(17.4f), px(10.0f), py(12.6f));
            g.DrawLine(&pen, px(7.4f), py(15.0f), px(10.0f), py(12.4f));
            g.DrawLine(&pen, px(12.6f), py(15.0f), px(10.0f), py(12.4f));
            break;
        }
        case UiIcon::Key: {
            g.DrawEllipse(&pen, px(2.8f), py(6.8f), 6.6f * u, 6.6f * u);
            g.DrawLine(&pen, px(9.4f), py(10.0f), px(17.2f), py(10.0f));
            g.DrawLine(&pen, px(14.2f), py(10.0f), px(14.2f), py(13.2f));
            g.DrawLine(&pen, px(16.8f), py(10.0f), px(16.8f), py(12.6f));
            break;
        }
        case UiIcon::NetworkUser: {
            g.DrawEllipse(&pen, px(6.7f), py(3.4f), 6.6f * u, 6.6f * u);
            g.DrawArc(&pen, px(3.4f), py(11.4f), 13.2f * u, 10.6f * u, 195.0f, 150.0f);
            break;
        }
        case UiIcon::Dashboard: {
            Gdiplus::GraphicsPath r1, r2, r3, r4;
            add_rrect(r1, px(3.0f), py(3.0f), 6.0f * u, 6.0f * u, 1.3f * u);
            add_rrect(r2, px(11.0f), py(3.0f), 6.0f * u, 6.0f * u, 1.3f * u);
            add_rrect(r3, px(3.0f), py(11.0f), 6.0f * u, 6.0f * u, 1.3f * u);
            add_rrect(r4, px(11.0f), py(11.0f), 6.0f * u, 6.0f * u, 1.3f * u);
            g.DrawPath(&pen, &r1);
            g.DrawPath(&pen, &r2);
            g.DrawPath(&pen, &r3);
            g.DrawPath(&pen, &r4);
            break;
        }
        case UiIcon::Explorer: {
            Gdiplus::PointF fld[6] = {
                {px(2.8f), py(5.8f)},
                {px(2.8f), py(15.6f)},
                {px(17.2f), py(15.6f)},
                {px(17.2f), py(6.8f)},
                {px(9.8f), py(6.8f)},
                {px(8.0f), py(4.6f)},
            };
            g.DrawPolygon(&pen, fld, 6);
            break;
        }
        case UiIcon::Destinations: {
            // Database cylinder (2 stacked layers)
            g.DrawEllipse(&pen, px(3.6f), py(3.2f), 12.8f * u, 4.4f * u);
            g.DrawLine(&pen, px(3.6f), py(5.4f), px(3.6f), py(14.8f));
            g.DrawLine(&pen, px(16.4f), py(5.4f), px(16.4f), py(14.8f));
            g.DrawArc(&pen, px(3.6f), py(7.8f), 12.8f * u, 4.4f * u, 0.0f, 180.0f);
            g.DrawArc(&pen, px(3.6f), py(12.6f), 12.8f * u, 4.4f * u, 0.0f, 180.0f);
            break;
        }
        case UiIcon::Import: {
            Gdiplus::PointF tray[4] = {
                {px(3.5f), py(12.4f)},
                {px(3.5f), py(16.2f)},
                {px(16.5f), py(16.2f)},
                {px(16.5f), py(12.4f)},
            };
            g.DrawLines(&pen, tray, 4);
            g.DrawLine(&pen, px(10.0f), py(3.5f), px(10.0f), py(12.2f));
            g.DrawLine(&pen, px(6.7f), py(9.1f), px(10.0f), py(12.4f));
            g.DrawLine(&pen, px(13.3f), py(9.1f), px(10.0f), py(12.4f));
            break;
        }
        case UiIcon::Export: {
            Gdiplus::PointF tray[4] = {
                {px(3.5f), py(12.6f)},
                {px(3.5f), py(16.2f)},
                {px(16.5f), py(16.2f)},
                {px(16.5f), py(12.6f)},
            };
            g.DrawLines(&pen, tray, 4);
            g.DrawLine(&pen, px(10.0f), py(12.4f), px(10.0f), py(3.8f));
            g.DrawLine(&pen, px(6.7f), py(7.0f), px(10.0f), py(3.7f));
            g.DrawLine(&pen, px(13.3f), py(7.0f), px(10.0f), py(3.7f));
            break;
        }
        case UiIcon::Bell: {
            Gdiplus::GraphicsPath dome;
            dome.AddArc(px(5.0f), py(3.0f), 10.0f * u, 10.0f * u, 180.0f, 180.0f);
            dome.AddLine(px(15.0f), py(8.0f), px(15.6f), py(12.4f));
            dome.AddLine(px(15.6f), py(12.4f), px(17.0f), py(13.8f));
            dome.AddLine(px(17.0f), py(13.8f), px(3.0f), py(13.8f));
            dome.AddLine(px(3.0f), py(13.8f), px(4.4f), py(12.4f));
            dome.AddLine(px(4.4f), py(12.4f), px(5.0f), py(8.0f));
            g.DrawPath(&pen, &dome);
            g.DrawArc(&pen, px(8.2f), py(13.6f), 3.6f * u, 3.4f * u, 0.0f, 180.0f);
            break;
        }
        case UiIcon::Settings: {
            // Minimalist gear: center hole + outer ring + 8 rounded radial teeth
            g.DrawEllipse(&pen, px(7.4f), py(7.4f), 5.2f * u, 5.2f * u);
            g.DrawEllipse(&pen, px(4.4f), py(4.4f), 11.2f * u, 11.2f * u);
            constexpr float kPi = 3.14159265f;
            for (int i = 0; i < 8; ++i) {
                const float a = static_cast<float>(i) * (kPi * 0.25f);
                const float ca = std::cosf(a);
                const float sa = std::sinf(a);
                g.DrawLine(
                    &pen,
                    cx + ca * 5.6f * u,
                    cy + sa * 5.6f * u,
                    cx + ca * 7.6f * u,
                    cy + sa * 7.6f * u);
            }
            break;
        }
    }
}

inline void paint_toolbar_strip(
    HDC dc,
    const RECT& rc,
    const UiPalette& pal,
    const int* dividers,
    int div_count) {
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;

    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

    const Gdiplus::REAL x = static_cast<Gdiplus::REAL>(rc.left);
    const Gdiplus::REAL y = static_cast<Gdiplus::REAL>(rc.top);
    const Gdiplus::REAL w = static_cast<Gdiplus::REAL>(rc.right - rc.left - 1);
    const Gdiplus::REAL h = static_cast<Gdiplus::REAL>(rc.bottom - rc.top - 1);

    Gdiplus::GraphicsPath p;
    add_rrect(p, x, y, w, h, 6.0f);
    Gdiplus::SolidBrush fill(to_gp_col(pal.surface));
    Gdiplus::Pen border(to_gp_col(pal.border), 1.0f);
    g.FillPath(&fill, &p);
    g.DrawPath(&border, &p);

    if (dividers && div_count > 0) {
        Gdiplus::Pen div_pen(to_gp_col(pal.border), 1.0f);
        for (int i = 0; i < div_count; ++i) {
            const int dx = dividers[i];
            if (dx > rc.left + 4 && dx < rc.right - 4) {
                g.DrawLine(&div_pen,
                           static_cast<Gdiplus::REAL>(dx),
                           static_cast<Gdiplus::REAL>(rc.top + 10),
                           static_cast<Gdiplus::REAL>(dx),
                           static_cast<Gdiplus::REAL>(rc.bottom - 10));
            }
        }
    }
}

inline void paint_toolbar_icon_button(
    const DRAWITEMSTRUCT& dis,
    const UiPalette& pal,
    UiIcon icon,
    ToolbarTone tone,
    HFONT font_label,
    HFONT font_label_bold) {
    const RECT rc = dis.rcItem;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    const bool disabled = (dis.itemState & ODS_DISABLED) != 0;
    const bool pressed = (dis.itemState & ODS_SELECTED) != 0;
    const bool hovered = !disabled && is_flat_btn_hovered(dis.hwndItem);

    HDC mem_dc = CreateCompatibleDC(dis.hDC);
    HBITMAP bmp = CreateCompatibleBitmap(dis.hDC, w, h);
    HGDIOBJ old_bmp = SelectObject(mem_dc, bmp);

    RECT local{0, 0, w, h};
    SetDCBrushColor(mem_dc, pal.surface);
    FillRect(mem_dc, &local, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

    COLORREF pill_bg = pal.surface;
    bool draw_pill = false;
    COLORREF fg = pal.muted;
    bool use_bold = false;

    if (disabled) {
        fg = blend_color(pal.muted, pal.surface, 0.55f);
    } else if (tone == ToolbarTone::Primary) {
        fg = pal.accent;
        use_bold = true;
        if (hovered || pressed) {
            draw_pill = true;
            pill_bg = blend_color(pal.surface, pal.accent, pressed ? 0.16f : 0.10f);
        }
    } else if (tone == ToolbarTone::Danger) {
        fg = pal.danger;
        use_bold = hovered || pressed;
        if (hovered || pressed) {
            draw_pill = true;
            pill_bg = pal.danger_bg;
        }
    } else {
        fg = hovered ? pal.ink : blend_color(pal.ink, pal.muted, 0.45f);
        if (hovered || pressed) {
            draw_pill = true;
            pill_bg = pressed ? blend_color(pal.surface_hover, pal.border, 0.35f) : pal.surface_hover;
        }
    }

    const int y_off = (pressed && !disabled) ? 1 : 0;

    {
        Gdiplus::Graphics g(mem_dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        if (draw_pill) {
            Gdiplus::GraphicsPath pill;
            add_rrect(pill, 1.0f, 1.0f, static_cast<Gdiplus::REAL>(w - 2), static_cast<Gdiplus::REAL>(h - 2), 6.0f);
            Gdiplus::SolidBrush pbr(to_gp_col(pill_bg));
            g.FillPath(&pbr, &pill);
        }
        const float ic_cy = (h >= 46) ? (17.5f + y_off) : (15.5f + y_off);
        draw_ui_icon(g, icon, static_cast<float>(w) * 0.5f, ic_cy, 18.0f, to_gp_col(fg), 1.6f);
    }

    wchar_t text[128]{};
    GetWindowTextW(dis.hwndItem, text, 128);
    SetBkMode(mem_dc, TRANSPARENT);
    SetTextColor(mem_dc, fg);
    HGDIOBJ old_f = SelectObject(mem_dc, use_bold ? font_label_bold : font_label);
    const int txt_top = (h >= 46) ? 29 : 25;
    RECT txt_rc{2, txt_top + y_off, w - 2, h - 2 + y_off};
    DrawTextW(mem_dc, text, -1, &txt_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(mem_dc, old_f);

    BitBlt(dis.hDC, rc.left, rc.top, w, h, mem_dc, 0, 0, SRCCOPY);
    SelectObject(mem_dc, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem_dc);
}

inline void paint_inline_icon_button(
    const DRAWITEMSTRUCT& dis,
    const UiPalette& pal,
    UiIcon icon,
    HFONT font_ui) {
    const RECT rc = dis.rcItem;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    const bool disabled = (dis.itemState & ODS_DISABLED) != 0;
    const bool pressed = (dis.itemState & ODS_SELECTED) != 0;
    const bool hovered = !disabled && is_flat_btn_hovered(dis.hwndItem);

    HDC mem_dc = CreateCompatibleDC(dis.hDC);
    HBITMAP bmp = CreateCompatibleBitmap(dis.hDC, w, h);
    HGDIOBJ old_bmp = SelectObject(mem_dc, bmp);

    RECT local{0, 0, w, h};
    SetDCBrushColor(mem_dc, pal.bg);
    FillRect(mem_dc, &local, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

    COLORREF fg = disabled
        ? blend_color(pal.muted, pal.bg, 0.50f)
        : (hovered ? pal.ink : pal.muted);
    const int y_off = (pressed && !disabled) ? 1 : 0;

    wchar_t text[128]{};
    GetWindowTextW(dis.hwndItem, text, 128);
    const int len = static_cast<int>(wcslen(text));
    HGDIOBJ old_f = SelectObject(mem_dc, font_ui);
    SIZE sz{};
    GetTextExtentPoint32W(mem_dc, text, len, &sz);

    const int icon_sz = 13;
    const int gap = 5;
    const int content_w = icon_sz + gap + sz.cx;
    const int start_x = std::max(4, (w - content_w) / 2);

    {
        Gdiplus::Graphics g(mem_dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        if (hovered || pressed) {
            Gdiplus::GraphicsPath pill;
            add_rrect(pill, 0.5f, 0.5f, static_cast<Gdiplus::REAL>(w - 1), static_cast<Gdiplus::REAL>(h - 1), 5.0f);
            Gdiplus::SolidBrush pbr(to_gp_col(pal.surface_hover));
            g.FillPath(&pbr, &pill);
        }
        draw_ui_icon(
            g, icon,
            static_cast<float>(start_x) + static_cast<float>(icon_sz) * 0.5f,
            static_cast<float>(h) * 0.5f + y_off,
            static_cast<float>(icon_sz),
            to_gp_col(fg),
            1.45f);
    }

    SetBkMode(mem_dc, TRANSPARENT);
    SetTextColor(mem_dc, fg);
    RECT txt_rc{start_x + icon_sz + gap, y_off, w - 2, h + y_off};
    DrawTextW(mem_dc, text, len, &txt_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SelectObject(mem_dc, old_f);

    BitBlt(dis.hDC, rc.left, rc.top, w, h, mem_dc, 0, 0, SRCCOPY);
    SelectObject(mem_dc, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem_dc);
}

inline void paint_sidebar_icon_item(
    const DRAWITEMSTRUCT& dis,
    const UiPalette& pal,
    UiIcon icon,
    bool active_tab,
    HFONT font_ui,
    HFONT font_bold) {
    HDC dc = dis.hDC;
    RECT rc = dis.rcItem;
    const bool disabled = (dis.itemState & ODS_DISABLED) != 0;
    const bool hovered = !disabled && is_flat_btn_hovered(dis.hwndItem);

    COLORREF fill = active_tab ? pal.sidebar_active : (hovered ? pal.sidebar_hover : pal.sidebar_bg);
    SetDCBrushColor(dc, fill);
    FillRect(dc, &rc, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

    if (active_tab) {
        RECT bar{rc.left, rc.top + 3, rc.left + 3, rc.bottom - 3};
        SetDCBrushColor(dc, pal.sidebar_accent);
        FillRect(dc, &bar, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }

    COLORREF fg = active_tab ? pal.sidebar_accent : (hovered ? pal.sidebar_ink : pal.sidebar_ink);
    COLORREF ic_col = active_tab ? pal.sidebar_accent : (hovered ? pal.sidebar_ink : pal.sidebar_muted);

    {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        const float ic_cy = static_cast<float>(rc.top + rc.bottom) * 0.5f;
        draw_ui_icon(g, icon, static_cast<float>(rc.left) + 22.0f, ic_cy, 15.0f, to_gp_col(ic_col), 1.5f);
    }

    wchar_t text[128]{};
    GetWindowTextW(dis.hwndItem, text, 128);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, fg);
    HGDIOBJ old_f = SelectObject(dc, active_tab ? font_bold : font_ui);
    RECT txt_rc = rc;
    txt_rc.left += 38;
    txt_rc.right -= 8;
    DrawTextW(dc, text, -1, &txt_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(dc, old_f);
}

inline void paint_topbar_icon_button(
    const DRAWITEMSTRUCT& dis,
    const UiPalette& pal,
    UiIcon icon) {
    const RECT rc = dis.rcItem;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    const bool disabled = (dis.itemState & ODS_DISABLED) != 0;
    const bool pressed = (dis.itemState & ODS_SELECTED) != 0;
    const bool hovered = !disabled && is_flat_btn_hovered(dis.hwndItem);

    HDC mem_dc = CreateCompatibleDC(dis.hDC);
    HBITMAP bmp = CreateCompatibleBitmap(dis.hDC, w, h);
    HGDIOBJ old_bmp = SelectObject(mem_dc, bmp);

    RECT local{0, 0, w, h};
    SetDCBrushColor(mem_dc, pal.topbar_bg);
    FillRect(mem_dc, &local, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

    const COLORREF fg = (hovered || pressed) ? pal.topbar_ink : pal.sidebar_muted;
    const int y_off = (pressed && !disabled) ? 1 : 0;

    {
        Gdiplus::Graphics g(mem_dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        if (hovered || pressed) {
            Gdiplus::GraphicsPath pill;
            add_rrect(pill, 1.0f, 1.0f, static_cast<Gdiplus::REAL>(w - 2), static_cast<Gdiplus::REAL>(h - 2), 6.0f);
            Gdiplus::SolidBrush pbr(to_gp_col(pal.sidebar_hover));
            g.FillPath(&pbr, &pill);
        }
        draw_ui_icon(
            g, icon,
            static_cast<float>(w) * 0.5f,
            static_cast<float>(h) * 0.5f + static_cast<float>(y_off),
            16.0f,
            to_gp_col(fg),
            1.6f);
    }

    BitBlt(dis.hDC, rc.left, rc.top, w, h, mem_dc, 0, 0, SRCCOPY);
    SelectObject(mem_dc, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem_dc);
}

} // namespace aoni::gui
